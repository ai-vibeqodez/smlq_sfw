"""The dev render lease: every LLM inference while a ComfyUI job is in flight gets 409, image traffic passes, and a
view, an error, an interrupt or the lease ceiling releases the gate again."""

import http.client
import json
import os
import socket
import subprocess
import sys
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

GATE = Path(__file__).resolve().parents[2] / "docker" / "gpu-gate" / "gate.py"


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class FakeUpstream:
    def __init__(self) -> None:
        self.history_status = "success"
        self.llm_calls = 0
        self.lock = threading.Lock()
        owner = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.0"

            def log_message(self, format: str, *args: object) -> None:
                return

            def _json(self, status: int, payload: object) -> None:
                body = json.dumps(payload).encode()
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self) -> None:
                if self.path.startswith("/comfyui/history/"):
                    if owner.history_status == "empty":
                        self._json(200, {})
                        return
                    status = "error" if owner.history_status == "error" else "success"
                    self._json(200, {"abc": {"status": {"status_str": status}, "outputs": {}}})
                    return
                if self.path == "/comfyui/view":
                    body = b"\x89PNG\r\n\x1a\nfake"
                    self.send_response(200)
                    self.send_header("Content-Type", "image/png")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if self.path == "/v1/models":
                    self._json(200, {"data": []})
                    return
                self._json(404, {"error": "not found"})

            def do_POST(self) -> None:
                length = int(self.headers.get("Content-Length", "0"))
                self.rfile.read(length)
                if self.path == "/comfyui/prompt":
                    self._json(200, {"prompt_id": "abc"})
                    return
                if self.path in ("/comfyui/interrupt", "/comfyui/queue"):
                    self._json(200, {})
                    return
                if self.path.startswith("/v1/"):
                    with owner.lock:
                        owner.llm_calls += 1
                    self._json(200, {"ok": True})
                    return
                self._json(404, {"error": "not found"})

        self.port = free_port()
        self.server = ThreadingHTTPServer(("127.0.0.1", self.port), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()


class GateTests(unittest.TestCase):
    def setUp(self) -> None:
        self.upstream = FakeUpstream()
        self.port = free_port()
        env = os.environ.copy()
        env.update({"LLAMA_SWAP_URL": f"http://127.0.0.1:{self.upstream.port}",
                    "LISTEN_HOST": "127.0.0.1", "LISTEN_PORT": str(self.port), "LEASE_SECONDS": "60"})
        self.process = subprocess.Popen([sys.executable, str(GATE)], env=env)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            try:
                if self.request("GET", "/health")[0] == 200:
                    break
            except OSError:
                time.sleep(0.05)
        else:
            self.process.kill()
            self.fail("the gate did not become healthy")

    def tearDown(self) -> None:
        self.process.terminate()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
        self.upstream.close()

    def request(self, method: str, path: str, body: bytes | None = None) -> tuple[int, bytes]:
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        try:
            connection.request(method, path, body=body)
            response = connection.getresponse()
            return response.status, response.read()
        finally:
            connection.close()

    def llm(self) -> int:
        return self.request("POST", "/v1/chat/completions", b'{"model":"qwen4-35b-a3b"}')[0]

    def start_render(self) -> int:
        return self.request("POST", "/comfyui/prompt", b'{"prompt":{}}')[0]

    def test_an_idle_gate_forwards_inference(self) -> None:
        self.assertEqual(self.llm(), 200)
        self.assertEqual(self.upstream.llm_calls, 1)

    def test_a_render_blocks_inference_until_the_picture_is_downloaded(self) -> None:
        self.assertEqual(self.start_render(), 200)
        self.assertEqual(self.llm(), 409)
        self.assertEqual(self.upstream.llm_calls, 0)
        status, body = self.request("GET", "/comfyui/history/abc")
        self.assertEqual(status, 200)
        self.assertIn(b"success", body)
        self.assertEqual(self.llm(), 409)
        self.assertEqual(self.request("GET", "/comfyui/view")[0], 200)
        self.assertEqual(self.llm(), 200)
        self.assertEqual(self.upstream.llm_calls, 1)

    def test_a_history_error_releases_the_gate(self) -> None:
        self.upstream.history_status = "error"
        self.assertEqual(self.start_render(), 200)
        self.assertEqual(self.llm(), 409)
        status, _ = self.request("GET", "/comfyui/history/abc")
        self.assertEqual(status, 200)
        self.assertEqual(self.llm(), 200)

    def test_an_interrupt_releases_the_gate(self) -> None:
        self.assertEqual(self.start_render(), 200)
        self.assertEqual(self.llm(), 409)
        self.assertEqual(self.request("POST", "/comfyui/interrupt", b'{"prompt_id":"abc"}')[0], 200)
        self.assertEqual(self.llm(), 200)

    def test_a_queued_history_keeps_the_lease(self) -> None:
        self.upstream.history_status = "empty"
        self.assertEqual(self.start_render(), 200)
        self.assertEqual(self.request("GET", "/comfyui/history/abc")[0], 200)
        self.assertEqual(self.llm(), 409)


if __name__ == "__main__":
    unittest.main()
