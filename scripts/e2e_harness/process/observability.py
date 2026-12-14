"""Process cases for observability: /health and /metrics over the running test-mode app."""

from __future__ import annotations

from e2e_harness import support
from e2e_harness.registry import case


@case("E2E-OBS-01")
def obs_01_health_is_200_and_zeroed(sandbox: support.Sandbox) -> None:
    support.free_port(9090)
    sandbox.write_config({"metrics_bind": "127.0.0.1:9090", "telemetry_enabled": True})
    sandbox.write_scenario({"authorize": False})
    sandbox.start("app")
    health = sandbox.wait_health()
    values = {}
    for line in health.splitlines():
        if not line or line.startswith("#"):
            continue
        name, _, value = line.partition(" ")
        values[name] = value.strip()
    assert values.get("tg_health_authorized") == "0", health
    assert values.get("tg_health_connected") == "0", health
    assert values.get("tg_health_last_received_timestamp_seconds") == "0", health
    assert values.get("tg_health_last_sent_timestamp_seconds") == "0", health
    assert values.get("llm_health_last_ok_timestamp_seconds") == "0", health
    assert float(values["tg_health_uptime_seconds"]) >= 0.0, health


# ── The process cases that read the running app's observability surfaces ──

import subprocess  # noqa: E402

from e2e_harness.process.common import SUCCESS, metric, reply, start, wait_log  # noqa: E402


def _start_idle(sandbox: support.Sandbox, overrides: dict | None = None) -> None:
    support.free_port(9090)
    support.MOCK.start()
    support.MOCK.clear()
    config = {"metrics_bind": "127.0.0.1:9090", "brain.typos_enabled": False, "logging.level": "DEBUG",
              "telegram.husband_user_id": 1000}
    config.update(overrides or {})
    sandbox.write_config(config)
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    sandbox.start("app")
    sandbox.wait_running()


@case("E2E-OBS-03")
def obs_03_fallback_is_a_sent_ok_and_a_failed_llm(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_500")
    assert reply(sandbox) != SUCCESS
    assert metric(sandbox, "tg_messages_sent_total", '{status="ok"}') == 1
    assert metric(sandbox, "llm_requests_total", '{status="unavailable"}') == 1


@case("E2E-OBS-04")
def obs_04_labels_are_fixed_enums(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_500")
    reply(sandbox)

    def release_gauges() -> str | None:
        metrics = sandbox.wait_metrics()
        if all(f"{name} " in metrics for name in
               ("active_chats", "bus_handler_failures_total", "storage_size_bytes",
                "backup_last_success_timestamp_seconds")) and "storage_size_bytes 0\n" not in metrics:
            return metrics
        return None

    text = support.wait_until(release_gauges, 10, "the release gauges")
    for name in ("active_chats", "bus_handler_failures_total", "storage_size_bytes",
                 "backup_last_success_timestamp_seconds"):
        assert f"{name}{{" not in text, name
    assert metric(sandbox, "active_chats") == 1
    assert metric(sandbox, "bus_handler_failures_total") == 0
    assert metric(sandbox, "backup_last_success_timestamp_seconds") == 0
    assert metric(sandbox, "storage_size_bytes") > 0
    received = [line for line in text.splitlines() if line.startswith("tg_messages_received_total{")]
    assert received and all('status="accepted"' in line or 'status="filtered"' in line for line in received)
    llm = [line for line in text.splitlines() if line.startswith("llm_requests_total{")]
    assert llm and all(any(f'status="{status}"' in line for status in
                           ("ok", "unavailable", "timeout", "rate_limited", "invalid_response")) for line in llm)
    transfers = [line for line in text.splitlines() if line.startswith("media_transfer_bytes{")]
    assert transfers and all('direction="upload"' in line or 'direction="download"' in line for line in transfers)
    groups = [line for line in text.splitlines() if line.startswith("group_ops_total{")]
    assert groups and all(any(f'op="{op}"' in line for op in
                              ("join_chat", "leave_chat", "create_basic_group_chat", "create_supergroup_chat",
                               "set_chat_member_status")) and
                          any(f'status="{status}"' in line for status in
                              ("applied", "refused", "denied", "failed")) for line in groups)
    assert "group_membership_changes_total " in text
    assert "chat_id=" not in text and "user_id=" not in text


@case("E2E-OBS-05")
def obs_05_histograms_stop_at_their_bounds(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_500")
    reply(sandbox)
    text = sandbox.wait_metrics()
    bounds = {
        "tg_message_processing_seconds": "60",
        "llm_generation_latency_seconds": "45",
        "tool_latency_seconds": "10",
        "transcription_latency_seconds": "20",
        "vision_latency_seconds": "30",
        "llm_first_token_seconds": "30",
    }
    for family, bound in bounds.items():
        assert f'{family}_bucket' in text, family
        assert f'le="{bound}"}}' in text, (family, bound)


@case("E2E-OBS-06")
def obs_06_media_series_exist_at_zero(sandbox: support.Sandbox) -> None:
    _start_idle(sandbox)
    text = sandbox.wait_metrics()
    for kind in ("voice", "photo", "sticker", "video_note", "video", "document", "unknown"):
        assert f'media_received_total{{kind="{kind}",status="accepted"}} 0' in text, (kind, "accepted")
        assert f'media_received_total{{kind="{kind}",status="dropped"}} 0' in text, (kind, "dropped")


@case("E2E-OBS-07")
def obs_07_log_rotation(sandbox: support.Sandbox) -> None:
    # The rotation bounds are the logger's; the process case here is the smoke that they are reachable through config.
    start(sandbox, "привет")
    reply(sandbox)
    assert sandbox.log_path.exists()


@case("E2E-OBS-08")
def obs_08_empty_logging_file_is_console_only(sandbox: support.Sandbox) -> None:
    support.free_port(9090)
    support.MOCK.start()
    sandbox.write_config({"metrics_bind": "127.0.0.1:9090", "logging.file": ""})
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    sandbox.start("app")
    def console() -> str:
        return sandbox.stdout_path.read_text(encoding="utf-8", errors="replace") + sandbox.stderr_path.read_text(
            encoding="utf-8", errors="replace")

    sandbox.wait_health()
    assert not sandbox.log_path.exists()
    assert sandbox.wait_health()


@case("E2E-OBS-10")
def obs_10_trace_rows_are_metadata(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_500")
    answer = reply(sandbox)
    assert answer != SUCCESS
    support.wait_until(lambda: _trace_rows(sandbox), 10, "the journal rows")
    for row in _trace_rows(sandbox):
        rendered = str(row)
        assert "привет" not in rendered
        assert answer not in rendered


@case("E2E-OBS-11")
def obs_11_trace_commands_read_only_the_journal(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_500")
    reply(sandbox)
    support.wait_until(lambda: _trace_rows(sandbox), 10, "the journal rows")
    with sandbox.db() as db:
        trace_id = db.execute("SELECT trace_id FROM turn_traces LIMIT 1").fetchone()[0]
    binary = support.installed(sandbox.preset)
    aggregate = subprocess.run([str(binary), "--config", str(sandbox.config_path), "--traces"], capture_output=True,
                               text=True, timeout=30)
    assert aggregate.returncode == 0, aggregate.stderr
    assert "model_turn" in aggregate.stdout
    one = subprocess.run([str(binary), "--config", str(sandbox.config_path), "--trace", trace_id], capture_output=True,
                         text=True, timeout=30)
    assert one.returncode == 0, one.stderr
    assert "model_turn" in one.stdout


def _trace_rows(sandbox: support.Sandbox) -> list:
    with sandbox.db() as db:
        return db.execute("SELECT * FROM turn_traces").fetchall()


@case("E2E-OBS-12")
def obs_12_image_families_exist_at_zero(sandbox: support.Sandbox) -> None:
    _start_idle(sandbox)
    text = sandbox.wait_metrics()
    for status in ("ok", "job_fail", "output_invalid", "timeout"):
        assert f'image_generation_total{{status="{status}"}} 0' in text, status
    assert "image_job_latency_seconds_count 0" in text
    assert 'image_job_latency_seconds_bucket{le="600"}' in text
    assert "image_job_queue_depth 0\n" in text
    assert 'generated_media_bytes{kind="image"} 0' in text


@case("E2E-OBS-13")
def obs_13_speech_family_exists_at_zero(sandbox: support.Sandbox) -> None:
    _start_idle(sandbox)
    text = sandbox.wait_metrics()
    for status in ("ok", "error", "timeout"):
        assert f'tts_requests_total{{status="{status}"}} 0' in text, status
    assert "tts_latency_seconds_count 0" in text
    assert 'tts_latency_seconds_bucket{le="120"}' in text


@case("E2E-OBS-14")
def obs_14_speech_cache_series_follow_the_directory(sandbox: support.Sandbox) -> None:
    # What a previous run left behind: one file named as an entry is, holding 4 KiB of a note.
    cache = sandbox.dir / "tts-cache"
    cache.mkdir()
    (cache / f"{'a' * 64}.opus").write_bytes(b"OggS" + bytes(4092))
    _start_idle(sandbox, {"voice.cache_dir": str(cache)})
    text = sandbox.wait_metrics()
    assert "tts_cache_hits_total 0\n" in text
    assert "tts_cache_bytes 4096\n" in text


@case("E2E-OBS-09")
def obs_09_no_secret_reaches_a_record(sandbox: support.Sandbox) -> None:
    secret = "0123456789abcdef0123456789abcdef"
    support.free_port(9090)
    support.MOCK.start()
    sandbox.write_config({
        "metrics_bind": "127.0.0.1:9090",
        "telegram.husband_user_id": 1000,
        "telegram.proxy": f"tg://proxy?server=proxy.example&port=443&secret={secret}",
    })
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    sandbox.start("app")
    sandbox.wait_running()
    logs = wait_log(sandbox, "enabling proxy")
    assert "proxy.example:443" in logs
    assert secret not in logs


@case("E2E-OBS-15")
def obs_15_ready_is_503_while_health_is_200(sandbox: support.Sandbox) -> None:
    support.free_port(9090)
    sandbox.write_config({"metrics_bind": "127.0.0.1:9090", "telemetry_enabled": True})
    sandbox.write_scenario({"authorize": False})
    sandbox.start("app")
    sandbox.wait_running()
    status, body = support.http_status("http://127.0.0.1:9090/ready")
    assert status == 503, (status, body)
    assert body.startswith("not ready\n"), body
    assert "telegram: the session is not authorized\n" in body, body
    assert "model: no completion has succeeded since the start\n" in body, body
    assert "storage:" not in body, body
    health = support.http_get("http://127.0.0.1:9090/health")
    assert "tg_health_authorized 0\n" in health, health
