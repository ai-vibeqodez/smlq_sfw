"""The CLI cases that answer before any graph: versions, help, the start-up metadata and the headless eval turn."""

from __future__ import annotations

import json
import re

from e2e_harness import support
from e2e_harness.process.common import SUCCESS, body, completions
from e2e_harness.registry import case

RESULT_PREFIX = "EVAL_TURN_RESULT "


@case("E2E-CLI-01")
def cli_01_version_help(sandbox: support.Sandbox) -> None:
    empty = sandbox.dir / "empty"
    empty.mkdir()
    for flag in ("--version", "-v", "--help", "-h"):
        result = sandbox.run_args([flag], cwd=empty)
        assert result.returncode == 0, (flag, result.stderr)
        assert result.stdout.strip(), flag
        assert not (empty / "smlq_sfw.log").exists(), flag
        assert not (empty / "tdlib").exists(), flag


@case("E2E-CLI-02")
def cli_02_metadata_matches_startup(sandbox: support.Sandbox) -> None:
    version = sandbox.run_args(["--version"])
    assert version.returncode == 0
    version_match = re.search(r"smlq_sfw ([0-9.]+)", version.stdout)
    revision_match = re.search(r"revision=([0-9a-f]+(?:-dirty)?|unknown)", version.stdout)
    assert version_match and revision_match, version.stdout
    sandbox.write_config({"telegram.husband_user_id": 1000})
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [], "messages": []})
    sandbox.start("app")
    sandbox.wait_running()
    support.wait_until(lambda: "app: starting smlq_sfw" in sandbox.log_text(), 10, "the start-up Info record")
    line = next(line for line in sandbox.log_text().splitlines() if "app: starting smlq_sfw" in line)
    assert f"version={version_match.group(1)}" in line, line
    assert f"revision={revision_match.group(1)}" in line, line
    sandbox.stop()
    assert sandbox.process is None


@case("E2E-CLI-13")
def cli_13_eval_turn(sandbox: support.Sandbox) -> None:
    support.MOCK.start()
    support.MOCK.clear()
    sandbox.write_config({})
    case_path = sandbox.dir / "case.json"
    case_path.write_text(json.dumps({"id": "persona", "category": "persona", "message": "привет"}), encoding="utf-8")
    result = sandbox.run_args(["--config", str(sandbox.config_path), "--eval-turn", str(case_path),
                               "--temperature", "0.0", "--max-tokens", "128"])
    assert result.returncode == 0, result.stdout + result.stderr
    lines = [line for line in result.stdout.splitlines() if line.startswith(RESULT_PREFIX)]
    assert len(lines) == 1, result.stdout
    payload = json.loads(lines[0][len(RESULT_PREFIX):])
    assert payload["reply"] == SUCCESS, payload
    assert payload["tool_calls"] == [], payload
    assert payload["tool_call_details"] == [], payload
    assert payload["tool_results"] == [], payload
    assert payload["state"] == "SEND", payload
    calls = completions()
    assert len(calls) == 1, calls
    request = body(calls[0])
    assert "response_format" not in request and "tools" not in request, request
    assert not (sandbox.dir / "tdlib").exists(), "the eval turn opened a Telegram session"
    assert not (sandbox.dir / "state.sqlite3").exists(), "the eval turn used the configured database"
