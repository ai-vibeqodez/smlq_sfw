"""Configuration process cases: file resolution, validation refusals and live reload."""

from __future__ import annotations

import json
import pathlib
import socket
import subprocess
import time

from e2e_harness import support
from e2e_harness.process.common import metric, reply_attempts, wait_log
from e2e_harness.registry import case


def _idle(sandbox: support.Sandbox, overrides: dict | None = None, messages: list[dict] | None = None) -> None:
    support.MOCK.start()
    support.MOCK.clear()
    config = {"metrics_bind": "127.0.0.1:9090", "telegram.husband_user_id": 1000}
    config.update(overrides or {})
    sandbox.write_config(config)
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [],
                            "messages": messages or []})
    sandbox.start("app")
    sandbox.wait_running()


def _exit(sandbox: support.Sandbox, overrides: dict | None = None) -> subprocess.CompletedProcess:
    sandbox.write_config(overrides or {})
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    return sandbox.run_args(["--config", str(sandbox.config_path)])


def _health_on(port: int, timeout: float = 10.0) -> str:
    return support.wait_until(lambda: _try_health(port), timeout, f"GET /health on {port}")


def _try_health(port: int) -> str | None:
    try:
        return support.http_get(f"http://127.0.0.1:{port}/health")
    except (OSError, support.urllib.error.URLError, ConnectionError):
        return None


@case("E2E-CONFIG-01")
def config_01_path_precedence(sandbox: support.Sandbox) -> None:
    sandbox.write_config({"metrics_bind": "127.0.0.1:9091", "telegram.husband_user_id": 1000})
    a = sandbox.dir / "a.json"
    a.write_text(sandbox.config_path.read_text(encoding="utf-8"), encoding="utf-8")
    document = json.loads(a.read_text(encoding="utf-8"))
    for port, name in ((9092, "b.json"), (9093, "c.json")):
        document["metrics_bind"] = f"127.0.0.1:{port}"
        (sandbox.dir / name).write_text(json.dumps(document), encoding="utf-8")
    run_dir = sandbox.dir / "run"
    run_dir.mkdir()
    (run_dir / "config.json").write_text(json.dumps(document), encoding="utf-8")
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})

    sandbox.start_args(["--config", str(a)], cwd=run_dir)
    _health_on(9091)
    sandbox.stop()
    sandbox.start_args([], cwd=run_dir)
    _health_on(9093)
    sandbox.stop()
    empty = sandbox.dir / "empty"
    empty.mkdir()
    result = sandbox.run_args([], cwd=empty)
    assert result.returncode == 1
    assert "critical" in ((result.stderr or "") + (result.stdout or "")).lower()


@case("E2E-CONFIG-02")
def config_02_file_ceiling(sandbox: support.Sandbox) -> None:
    sandbox.write_config({"telegram.husband_user_id": 1000})
    big = sandbox.dir / "big.json"
    payload = sandbox.config_path.read_text(encoding="utf-8") + " " * (1024 * 1024)
    big.write_text(payload, encoding="utf-8")
    sandbox.write_scenario({"self": 900, "husband": 1000})
    result = sandbox.run_args(["--config", str(big)])
    assert result.returncode == 1
    assert "config_read_fail" in result.stderr or "config_read_fail" in result.stdout
    assert not (sandbox.dir / "state.sqlite3").exists()


@case("E2E-CONFIG-03")
def config_03_extends(sandbox: support.Sandbox) -> None:
    base = json.loads((support.ROOT / "app" / "config.base.json").read_text(encoding="utf-8"))
    base["storage"]["path"] = str(sandbox.dir / "state.sqlite3")
    base["telegram"]["api_id"] = 1
    base["telegram"]["api_hash"] = "0123456789abcdef0123456789abcdef"
    base["telegram"]["husband_user_id"] = 1000
    base["telegram"]["tdlib_db_path"] = str(sandbox.dir / "tdlib")
    base["logging"]["file"] = str(sandbox.dir / "bot.log")
    base["metrics_bind"] = "127.0.0.1:9090"
    (sandbox.dir / "config.base.json").write_text(json.dumps(base), encoding="utf-8")
    child = {"extends": "config.base.json", "storage": {"path": str(sandbox.dir / "state.sqlite3")}}
    (sandbox.dir / "config.local.json").write_text(json.dumps(child), encoding="utf-8")
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    sandbox.start_args(["--config", str(sandbox.dir / "config.local.json")])
    sandbox.wait_running()
    assert (sandbox.dir / "state.sqlite3").exists()
    sandbox.stop()
    two = sandbox.dir / "two-level.json"
    two.write_text(json.dumps({"extends": "config.local.json"}), encoding="utf-8")
    result = sandbox.run_args(["--config", str(two)])
    assert result.returncode == 1


@case("E2E-CONFIG-04")
def config_04_unknown_key(sandbox: support.Sandbox) -> None:
    result = _exit(sandbox, {"telegram.husband_user_id": 1000, "telegram.nmae": "VALUE_XYZ"})
    console = (result.stdout or "") + (result.stderr or "")
    assert result.returncode == 1
    assert "telegram.nmae" in console
    assert "VALUE_XYZ" not in console


@case("E2E-CONFIG-05")
def config_05_numbers(sandbox: support.Sandbox) -> None:
    cases = [
        {"telegram.auth_max_attempts": 1.9},
        {"telegram.auth_max_attempts": 1e100},
        {"telegram.auth_max_attempts": 4294967297},
        {"telegram.message_rate": {"burst": 0, "refill_per_sec": 1.0}},
    ]
    for change in cases:
        result = _exit(sandbox, {"telegram.husband_user_id": 1000, **change})
        console = (result.stdout or "") + (result.stderr or "")
        assert result.returncode == 1, change
        assert "telegram.auth_max_attempts" in console or "burst" in console, change
        assert "1.9" not in console and "1e100" not in console and "4294967297" not in console


@case("E2E-CONFIG-06")
def config_06_endpoints(sandbox: support.Sandbox) -> None:
    forms = [
        "http://u:p@127.0.0.1:8080", "http://127.0.0.1:8080?x=1", "http://127.0.0.1:8080#f",
        "http://127.0.0.1: 8080", "http://127.0.0.1:8080\x01", "http://127.0.0.1:8080/",
    ]
    for form in forms:
        result = _exit(sandbox, {"telegram.husband_user_id": 1000, "llm.use_mock": False,
                                 "http_mock.endpoint": form})
        console = (result.stdout or "") + (result.stderr or "")
        assert result.returncode == 1, form
        assert "http_mock.endpoint" in console, form
        assert "u:p" not in console
    result = _exit(sandbox, {"telegram.husband_user_id": 1000, "llm.use_mock": False,
                             "llm.providers": [{"name": "local-chat",
                                                "endpoint": "http://u:p@127.0.0.1:6969",
                                                "model": "chat-test"}]})
    console = (result.stdout or "") + (result.stderr or "")
    assert result.returncode == 1
    assert "llm.providers[0].endpoint" in console
    assert "u:p" not in console


@case("E2E-CONFIG-07")
def config_07_metrics_bind(sandbox: support.Sandbox) -> None:
    _idle(sandbox, {"telemetry_enabled": False, "metrics_bind": "[::1]:9090"})
    sandbox.stop()
    assert sandbox.process is None
    for form in ("127.0.0.1:0", "127.0.0.1:65536", "127.0.0.1", "::1:9090"):
        result = _exit(sandbox, {"telegram.husband_user_id": 1000, "telemetry_enabled": False,
                                 "metrics_bind": form})
        console = (result.stdout or "") + (result.stderr or "")
        assert result.returncode == 1, form
        assert "metrics_bind" in console, form
    holder = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    holder.bind(("127.0.0.1", 0))
    holder.listen(1)
    port = holder.getsockname()[1]
    try:
        result = _exit(sandbox, {"telegram.husband_user_id": 1000, "metrics_bind": f"127.0.0.1:{port}"})
        assert result.returncode == 1
    finally:
        holder.close()


@case("E2E-CONFIG-08")
def config_08_refusal_names_setting(sandbox: support.Sandbox) -> None:
    result = _exit(sandbox, {"telegram.husband_user_id": 1000, "telegram.phone": "+05551234567"})
    console = (result.stdout or "") + (result.stderr or "")
    assert result.returncode == 1
    assert "telegram.phone" in console
    assert "05551234567" not in console
    assert "05551234567" not in sandbox.log_text()


def _reload_start(sandbox: support.Sandbox, prompt: str, model: str) -> None:
    support.MOCK.start()
    support.MOCK.clear()
    sandbox.write_config({
        "metrics_bind": "127.0.0.1:9090",
        "telegram.husband_user_id": 1000,
        "llm.system_prompt": prompt,
        "llm.providers": [{"name": "local-chat",
                            "endpoint": "http://llama-server-cpu:6969",
                            "model": model}],
        "logging.level": "INFO",
        "brain.live_reply": False,  # one message per reply: the cases count a turn by its reply
    })
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [],
                            "messages": [{"chat": 403, "id": 2001, "sender": 1000, "text": "первое",
                                          "after_ms": 500},
                                         {"chat": 403, "id": 2002, "sender": 1000, "text": "второе",
                                          "after_ms": 5000},
                                         {"chat": 403, "id": 2003, "sender": 1000, "text": "третье",
                                          "after_ms": 9000}]})
    sandbox.start("app")
    sandbox.wait_running()


def _edit_config(sandbox: support.Sandbox, mutate) -> None:
    document = json.loads(sandbox.config_path.read_text(encoding="utf-8"))
    mutate(document)
    sandbox.config_path.write_text(json.dumps(document), encoding="utf-8")


def _wait_reply_count(sandbox: support.Sandbox, count: int, timeout: float = 20.0) -> None:
    support.wait_until(lambda: len(sandbox.replies()) >= count, timeout, f"{count} replies")


def _wait_result(sandbox: support.Sandbox, expected: str, timeout: float = 15.0, count: int = 1) -> None:
    support.wait_until(
        lambda: metric(sandbox, "config_reload_total", f'{{result="{expected}"}}') >= count, timeout,
        f"config_reload_total{{result=\"{expected}\"}} >= {count}")


def _system_prompts(sandbox: support.Sandbox) -> list[str]:
    prompts = []
    for request in reply_attempts():
        messages = request.get("request", {}).get("body")
        try:
            document = json.loads(messages) if isinstance(messages, str) else messages
        except json.JSONDecodeError:
            continue
        prompts.append(document.get("messages", [{}])[0].get("content", ""))
    return prompts


@case("E2E-CONFIG-12")
def config_12_image_section(sandbox: support.Sandbox) -> None:
    section = {"image": {"endpoint": "http://comfyui:8188", "workflow_dir": "data/comfyui/workflows",
                         "output_dir": "data/user"}}
    _idle(sandbox, {"telegram.husband_user_id": 1000, **section})
    sandbox.wait_running()
    assert "app: running" in sandbox.log_text()
    assert "config_invalid" not in sandbox.log_text()
    sandbox.stop()
    for change, key in (({"image": {**section["image"], "endpoint": "http://u:p@comfyui:8188"}}, "image.endpoint"),
                        ({"image": {**section["image"], "workflow_dir": ""}}, "image.workflow_dir")):
        result = _exit(sandbox, {"telegram.husband_user_id": 1000, **change})
        console = (result.stdout or "") + (result.stderr or "")
        assert result.returncode == 1, key
        assert key in console and "config_invalid" in console, console
        assert "u:p" not in console and "u:p" not in sandbox.log_text()


@case("E2E-CONFIG-13")
def config_13_voice_section(sandbox: support.Sandbox) -> None:
    _idle(sandbox, {"telegram.husband_user_id": 1000, "voice": {"enabled": False}})
    sandbox.wait_running()
    assert "app: running" in sandbox.log_text()
    assert "config_invalid" not in sandbox.log_text()
    sandbox.stop()
    for change, key in (({"enabled": False, "endpoint": "http://tts:10200"}, "voice.endpoint"),
                        ({"enabled": False, "engine": "rhvoice"}, "voice.engine"),
                        ({"enabled": False, "max_chars": 0}, "voice.max_chars")):
        result = _exit(sandbox, {"telegram.husband_user_id": 1000, "voice": change})
        console = (result.stdout or "") + (result.stderr or "")
        assert result.returncode == 1, key
        assert key in console and "config_invalid" in console, console


@case("E2E-CONFIG-09")
def config_09_reload_applies(sandbox: support.Sandbox) -> None:
    _reload_start(sandbox, "P1", "m1")
    _wait_reply_count(sandbox, 1)
    _edit_config(sandbox, lambda d: (d["llm"].__setitem__("system_prompt", "P2"),
                                     d["logging"].__setitem__("level", "DEBUG")))
    _wait_result(sandbox, "applied")
    _wait_reply_count(sandbox, 2)
    prompts = _system_prompts(sandbox)
    # The persona is the start of the system message; the line that says who is speaking follows it.
    assert prompts[0].startswith("P1\n\n") and prompts[1].startswith("P2\n\n"), prompts
    assert metric(sandbox, "config_watch_ready") == 1
    assert metric(sandbox, "config_watch_changes_total") >= 1
    assert metric(sandbox, "config_watch_last_change_timestamp_seconds") > 0


@case("E2E-CONFIG-10")
def config_10_restart_only(sandbox: support.Sandbox) -> None:
    _reload_start(sandbox, "P1", "m1")
    _wait_reply_count(sandbox, 1)
    _edit_config(sandbox, lambda d: d["llm"]["providers"][0].__setitem__("model", "m2"))
    _wait_result(sandbox, "restart_only")
    _wait_reply_count(sandbox, 2)
    models = [json.loads(request["request"]["body"])["model"] for request in reply_attempts()]
    assert models[0] == "m1" and models[1] == "m1", models
    # A section the diff once omitted: the edit is named as restart-only, where it used to count as no change at all.
    _edit_config(sandbox, lambda d: d["mcp"].__setitem__("enabled", True))
    _wait_result(sandbox, "restart_only", count=2)
    wait_log(sandbox, "'mcp.enabled' is restart-only")
    _edit_config(sandbox, lambda d: None)
    _wait_result(sandbox, "unchanged")
    log = sandbox.log_text()
    assert log.count("'llm.providers' is restart-only") == 1
    assert log.count("'mcp.enabled' is restart-only") == 1
    assert "[error]" not in log
    assert metric(sandbox, "config_reload_total", '{result="restart_only"}') == 2
    assert metric(sandbox, "config_reload_total", '{result="applied"}') == 0


@case("E2E-CONFIG-11")
def config_11_invalid_replacement(sandbox: support.Sandbox) -> None:
    _reload_start(sandbox, "P1", "m1")
    _wait_reply_count(sandbox, 1)
    _edit_config(sandbox, lambda d: d["telegram"].__setitem__("nmae", "VALUE_XYZ"))
    _wait_result(sandbox, "invalid")
    _wait_reply_count(sandbox, 2)
    prompts = _system_prompts(sandbox)
    assert prompts[0].startswith("P1\n\n") and prompts[1].startswith("P1\n\n"), prompts
    assert "VALUE_XYZ" not in sandbox.log_text()
    assert metric(sandbox, "config_watch_changes_total") >= 1
    assert sandbox.wait_health()
