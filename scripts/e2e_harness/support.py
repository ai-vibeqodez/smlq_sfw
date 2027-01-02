"""The process harness: a sandboxed config and scenario, the test-mode app, the double and the assertions' readers."""

from __future__ import annotations

import http.server
import json
import os
import pathlib
import shutil
import signal
import socket
import sqlite3
import subprocess
import re
import tempfile
import threading
import time
import urllib.error
import urllib.request
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[2]
MOCK_IMAGE = "wiremock/wiremock:3.13.2"
MOCK_NAME = "smlq-e2e-http-mock"


class HarnessError(Exception):
    """The process harness cannot run: a busy port, a binary that is not built or installed."""


def executable_suffix() -> str:
    """The host's executable suffix: `.exe` on Windows, nothing elsewhere."""
    return ".exe" if os.name == "nt" else ""


def binary_path(preset: str, name: str) -> pathlib.Path:
    """A build-tree executable's path, whether or not it has been built yet."""
    return ROOT / "build" / preset / "app" / "tests" / "e2e" / f"{name}{executable_suffix()}"


def binary(preset: str, name: str) -> pathlib.Path:
    path = binary_path(preset, name)
    if not path.exists():
        raise HarnessError(f"{path} is not built; run `make e2e` (or pass --preset)")
    return path


def installed(preset: str) -> pathlib.Path:
    path = ROOT / "dist" / preset / "bin" / f"smlq_sfw{executable_suffix()}"
    if not path.exists():
        raise HarnessError(f"{path} is not installed; run `make build PRESET={preset}`")
    return path


def free_port(port: int) -> None:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        if probe.connect_ex(("127.0.0.1", port)) == 0:
            raise HarnessError(f"127.0.0.1:{port} is already in use; stop it before `make e2e`")


def http_get(url: str, timeout: float = 2.0) -> str:
    with urllib.request.urlopen(url, timeout=timeout) as response:
        return response.read().decode("utf-8")


def http_status(url: str, timeout: float = 2.0) -> tuple[int, str]:
    """A GET's status and body whatever the status: urllib raises on a non-2xx answer, and a 503 is the answer."""
    try:
        with urllib.request.urlopen(url, timeout=timeout) as response:
            return response.status, response.read().decode("utf-8")
    except urllib.error.HTTPError as error:
        return error.code, error.read().decode("utf-8")


def wait_until(predicate, timeout: float, what: str):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.02)
    raise AssertionError(f"timed out waiting for {what}")


def _merge(target: dict[str, Any], key: str, value: Any) -> None:
    parts = key.split(".")
    node = target
    for part in parts[:-1]:
        node = node.setdefault(part, {})
    node[parts[-1]] = value


class Sandbox:
    """One process case's scratch state: a standalone config, a scenario, the trace and the log."""

    def __init__(self, preset: str, keep: bool = False) -> None:
        self.preset = preset
        self.keep = keep
        self.dir = pathlib.Path(tempfile.mkdtemp(prefix="smlq-e2e-"))
        self.config_path = self.dir / "config.json"
        self.scenario_path = self.dir / "scenario.json"
        self.trace_path = self.dir / "trace.jsonl"
        self.log_path = self.dir / "bot.log"
        self.stdout_path = self.dir / "stdout.txt"
        self.stderr_path = self.dir / "stderr.txt"
        self.process: subprocess.Popen[bytes] | None = None
        self._stdout = None
        self._stderr = None

    def __enter__(self) -> "Sandbox":
        return self

    def __exit__(self, *_) -> None:
        self.stop()
        if not self.keep:
            shutil.rmtree(self.dir, ignore_errors=True)
        else:
            print(f"e2e: kept {self.dir}")

    def write_config(self, overrides: dict[str, Any]) -> None:
        """A standalone, tracked-fixture config: `app/config.base.json` plus the fake credentials and the sandbox paths.

        The mode files are local and untracked (only their `.example` is in git), so CI has none; the harness builds
        the same shape from the tracked base and its own values.
        """
        base = json.loads((ROOT / "app" / "config.base.json").read_text(encoding="utf-8"))
        telegram = base.setdefault("telegram", {})
        telegram["api_id"] = 1
        telegram["api_hash"] = "0123456789abcdef0123456789abcdef"
        telegram["husband_user_id"] = 1000
        telegram["proxy"] = ""
        telegram["phone"] = ""
        telegram["tdlib_db_path"] = str(self.dir / "tdlib")
        telegram["tdlib_db_key"] = ""
        base["storage"]["path"] = str(self.dir / "state.sqlite3")
        base["logging"]["file"] = str(self.log_path)
        base.setdefault("llm", {})["use_mock"] = True
        # The double answers its own fixtures, not whatever model the production config currently uses.
        base["llm"]["providers"][0]["model"] = "mock-chat"
        base["llm"]["embedding_providers"] = [
            {"name": "local-embed", "endpoint": "http://llama-embed-cpu:6969",
             "model": "mock-embedding", "dimension": 768},
        ]
        base.setdefault("http_mock", {})["endpoint"] = MOCK.endpoint if MOCK.started else "http://127.0.0.1:8080"
        for key, value in overrides.items():
            _merge(base, key, value)
        self.config_path.write_text(json.dumps(base, indent=2), encoding="utf-8")

    def write_scenario(self, scenario: dict[str, Any]) -> None:
        self.scenario_path.write_text(json.dumps(scenario), encoding="utf-8")

    def start(self, which: str = "app") -> subprocess.Popen[bytes]:
        target = binary(self.preset, "smlq_sfw_e2e_app") if which == "app" else installed(self.preset)
        environment = dict(os.environ)
        environment["SMLQ_E2E_SCENARIO"] = str(self.scenario_path)
        environment["SMLQ_E2E_TRACE"] = str(self.trace_path)
        self._stdout = self.stdout_path.open("wb")
        self._stderr = self.stderr_path.open("wb")
        self.process = subprocess.Popen([str(target), "--config", str(self.config_path)], cwd=ROOT,
                                        env=environment, stdout=self._stdout, stderr=self._stderr)
        return self.process

    def start_args(self, args: list[str], cwd: pathlib.Path | None = None) -> subprocess.Popen[bytes]:
        target = binary(self.preset, "smlq_sfw_e2e_app")
        environment = dict(os.environ)
        environment["SMLQ_E2E_SCENARIO"] = str(self.scenario_path)
        environment["SMLQ_E2E_TRACE"] = str(self.trace_path)
        self._stdout = self.stdout_path.open("wb")
        self._stderr = self.stderr_path.open("wb")
        self.process = subprocess.Popen([str(target), *args], cwd=cwd or ROOT, env=environment,
                                        stdout=self._stdout, stderr=self._stderr)
        return self.process

    def run_args(self, args: list[str], cwd: pathlib.Path | None = None, timeout: float = 30.0):
        target = binary(self.preset, "smlq_sfw_e2e_app")
        environment = dict(os.environ)
        environment["SMLQ_E2E_SCENARIO"] = str(self.scenario_path)
        environment["SMLQ_E2E_TRACE"] = str(self.trace_path)
        return subprocess.run([str(target), *args], cwd=cwd or ROOT, env=environment, capture_output=True, text=True,
                              timeout=timeout)

    def console(self) -> str:
        return (self.stdout_path.read_text(encoding="utf-8", errors="replace") if self.stdout_path.exists() else "") + \
               (self.stderr_path.read_text(encoding="utf-8", errors="replace") if self.stderr_path.exists() else "")

    def stop(self, sig: int = signal.SIGTERM) -> int:
        if self.process is None:
            return 0
        if self.process.poll() is None:
            self.process.send_signal(sig)
            try:
                self.process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=10)
        code = self.process.returncode
        self.process = None
        for handle in (self._stdout, self._stderr):
            if handle is not None:
                handle.close()
        self._stdout = self._stderr = None
        return code

    def wait_running(self, timeout: float = 20.0) -> None:
        await_log = lambda: "app: running" in self.log_text()
        wait_until(await_log, timeout, "the start-up Info record")

    def wait_health(self, timeout: float = 20.0) -> str:
        def probe():
            try:
                return http_get("http://127.0.0.1:9090/health")
            except (urllib.error.URLError, ConnectionError):
                return None

        return wait_until(probe, timeout, "GET /health")

    def wait_metrics(self, timeout: float = 20.0) -> str:
        def probe():
            try:
                return http_get("http://127.0.0.1:9090/metrics")
            except (urllib.error.URLError, ConnectionError):
                return None

        return wait_until(probe, timeout, "GET /metrics")

    def log_text(self) -> str:
        try:
            return self.log_path.read_text(encoding="utf-8", errors="replace")
        except FileNotFoundError:
            return ""

    def trace(self) -> list[dict[str, Any]]:
        try:
            lines = self.trace_path.read_text(encoding="utf-8").splitlines()
        except FileNotFoundError:
            return []
        return [json.loads(line) for line in lines if line.strip()]

    def wait_for_trace(self, name: str, timeout: float = 20.0) -> dict[str, Any]:
        def found():
            for entry in reversed(self.trace()):
                if entry.get("name") == name:
                    return entry
            return None

        return wait_until(found, timeout, f"a {name} request in the trace")

    def replies(self) -> list[str]:
        return [entry.get("text", "") for entry in self.trace() if entry.get("name") == "sendMessage"]

    def db(self) -> sqlite3.Connection:
        # Path.as_uri() spells the path for both hosts: a bare Windows path would put the drive letter where SQLite
        # expects the URI scheme, and a space in the path would end it early.
        return sqlite3.connect(f"{(self.dir / 'state.sqlite3').as_uri()}?mode=ro", uri=True)


class WireMock:
    """The pinned double, served from the checked-in mappings by a local HTTP server: no Docker, no published port.

    It matches the mappings the catalog names: `response_format` facts/mood first, then a marker in the last user
    message, then the markerless success; it journals every request for `/__admin/requests`, resets the connection for
    the unavailable mapping and sleeps for the timeout one. The real image and the local server read the same files.
    """

    def __init__(self) -> None:
        self.started = False
        self.endpoint = "http://127.0.0.1:8080"
        self.server: http.server.ThreadingHTTPServer | None = None
        self.thread: threading.Thread | None = None

    def start(self) -> None:
        if self.started:
            return
        free_port(8080)
        mappings = []
        for path in sorted((ROOT / "tools" / "wiremock" / "mappings").glob("*.json")):
            mappings.append(json.loads(path.read_text(encoding="utf-8")))
        success = next(m for m in mappings if m.get("priority") == 100)
        file_root = ROOT / "tools" / "wiremock" / "__files"
        self.journal: list[dict] = []
        journal = self.journal

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args) -> None:  # the runner reports; the server stays quiet
                return

            def send_json(self, status: int, document, headers: dict | None = None) -> None:
                body = json.dumps(document).encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                for key, value in (headers or {}).items():
                    self.send_header(key, value)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def respond(self, mapping: dict) -> None:
                response = mapping.get("response", {})
                if response.get("fault"):
                    self.close_connection = True
                    return
                if response.get("fixedDelayMilliseconds"):
                    time.sleep(float(response["fixedDelayMilliseconds"]) / 1000.0)
                if "jsonBody" in response:
                    self.send_json(int(response.get("status", 200)), response["jsonBody"], response.get("headers"))
                    return
                if "body" in response:
                    body = response["body"].encode("utf-8")
                elif "bodyFileName" in response:
                    body = (file_root / response["bodyFileName"]).read_bytes()
                else:
                    body = b""
                self.send_response(int(response.get("status", 200)))
                for key, value in response.get("headers", {}).items():
                    self.send_header(key, value)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def match(self, raw: str) -> dict:
                if '"name":"facts"' in raw:
                    return next(m for m in mappings if "facts" in str(m.get("request", {})))
                if '"name":"mood"' in raw:
                    return next(m for m in mappings if "mood" in str(m.get("request", {})))
                for mapping in mappings:
                    patterns = mapping.get("request", {}).get("bodyPatterns", [])
                    for pattern in patterns:
                        found = re.search(r"LLM_TEST_[A-Z_0-9]+", str(pattern))
                        if found and found.group(0) in raw:
                            return mapping
                return success

            def do_POST(self) -> None:
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length).decode("utf-8", errors="replace")
                journal.append({"request": {"url": self.path, "method": "POST", "body": raw,
                                            "headers": dict(self.headers)}})
                if self.path.endswith("/v1/embeddings"):
                    body = (file_root / "llm" / "embeddings-success.json").read_bytes()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json; charset=utf-8")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if self.path.endswith("/v1/chat/completions"):
                    try:
                        self.respond(self.match(raw))
                    except (BrokenPipeError, ConnectionResetError):
                        pass
                    return
                self.send_error(404)

            def do_GET(self) -> None:
                if self.path == "/__admin/health":
                    self.send_json(200, {"status": "healthy"})
                elif self.path == "/__admin/requests":
                    self.send_json(200, {"requests": journal})
                else:
                    self.send_error(404)

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 8080), Handler)
        server.daemon_threads = True
        self.server = server
        self.thread = threading.Thread(target=server.serve_forever, daemon=True)
        self.thread.start()
        self.started = True

        def healthy() -> bool:
            try:
                http_get(self.endpoint + "/__admin/health", timeout=1.0)
                return True
            except (urllib.error.URLError, ConnectionError):
                return False

        wait_until(healthy, 10, "the double")

    def clear(self) -> None:
        if self.started:
            self.journal.clear()

    def stop(self) -> None:
        if self.server is not None:
            self.server.shutdown()
            self.server.server_close()
            self.server = None
        if self.thread is not None:
            self.thread.join(timeout=2)
            self.thread = None
        self.started = False


MOCK = WireMock()
