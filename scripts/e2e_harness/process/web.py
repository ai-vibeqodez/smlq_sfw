"""Web process cases: the `web` section as the binary reads it, and the web family served before the first fetch."""

from __future__ import annotations

import subprocess

from e2e_harness import support
from e2e_harness.registry import case

_SECTION = {"enabled": True, "feeds": ["https://example.com/feed"]}


def _idle(sandbox: support.Sandbox, overrides: dict | None = None) -> None:
    support.free_port(9090)
    support.MOCK.start()
    support.MOCK.clear()
    config = {"metrics_bind": "127.0.0.1:9090", "telegram.husband_user_id": 1000, "web": _SECTION}
    config.update(overrides or {})
    sandbox.write_config(config)
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    sandbox.start("app")
    sandbox.wait_running()


def _exit(sandbox: support.Sandbox, section: dict) -> subprocess.CompletedProcess:
    sandbox.write_config({"telegram.husband_user_id": 1000, "web": section})
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    return sandbox.run_args(["--config", str(sandbox.config_path)])


@case("E2E-WEB-11")
def web_11_section_is_read_and_refused_by_name(sandbox: support.Sandbox) -> None:
    _idle(sandbox)
    sandbox.wait_running()
    assert "app: running" in sandbox.log_text()
    assert "config_invalid" not in sandbox.log_text()
    sandbox.stop()
    bad_feed = {"enabled": True, "feeds": ["http://example.com/feed"]}
    for change, key in ((bad_feed, "web.feeds[0]"),
                        ({"enabled": True, "feeds": [], "fetch_timeout_sec": 0}, "web.fetch_timeout_sec"),
                        ({"enabled": True, "feeds": [], "max_body_bytes": 0}, "web.max_body_bytes")):
        result = _exit(sandbox, change)
        console = (result.stdout or "") + (result.stderr or "")
        assert result.returncode == 1, key
        assert key in console and "config_invalid" in console, console


@case("E2E-WEB-12")
def web_12_family_exists_at_zero(sandbox: support.Sandbox) -> None:
    _idle(sandbox)
    text = sandbox.wait_metrics()
    for status in ("ok", "rejected", "error", "timeout"):
        assert f'web_fetch_total{{status="{status}"}} 0' in text, status
    assert "web_fetch_latency_seconds_count 0" in text
    assert 'web_fetch_latency_seconds_bucket{le="10"}' in text
    assert "web_bytes 0\n" in text
    for status in ("stored", "duplicate", "error"):
        assert f'web_items_total{{status="{status}"}} 0' in text, status
    assert "web_search_latency_seconds_count 0" in text
    assert "web_search_hits_count 0" in text
