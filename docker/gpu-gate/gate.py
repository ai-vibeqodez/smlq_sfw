"""Dev-only GPU lease gate in front of llama-swap.

The bot talks to this proxy for both the chat provider and the image endpoint. A ComfyUI prompt takes a render lease;
while it is held, inference requests get 409 and never reach llama-swap, so a background mood/facts call or a new chat
cannot unload the renderer. The lease is released when the picture is downloaded, the render fails, it is interrupted,
or its ceiling is reached. Image traffic is forwarded to llama-swap's /comfyui endpoint unchanged.
"""

from __future__ import annotations

import http.client
import json
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

UPSTREAM = os.environ.get("LLAMA_SWAP_URL", "http://llama-swap:6973")
LISTEN_HOST = os.environ.get("LISTEN_HOST", "0.0.0.0")
LISTEN_PORT = int(os.environ.get("LISTEN_PORT", "8080"))
LEASE_SECONDS = int(os.environ.get("LEASE_SECONDS", "600"))
VIEW_GRACE_SECONDS = int(os.environ.get("VIEW_GRACE_SECONDS", "5"))


class Lease:
    def __init__(self, ceiling: int) -> None:
        self._lock = threading.Lock()
        self._active = False
        self._ceiling = ceiling
        self._expiry = 0.0

    def acquire(self) -> None:
        with self._lock:
            self._active = True
            self._expiry = time.monotonic() + self._ceiling

    def release(self) -> None:
        with self._lock:
            self._active = False
            self._expiry = 0.0

    def active(self) -> bool:
        with self._lock:
            if self._active and time.monotonic() >= self._expiry:
                self._active = False
            return self._active


LEASE = Lease(LEASE_SECONDS)
UPSTREAM_URL = urlsplit(UPSTREAM)
if UPSTREAM_URL.scheme not in ("http", "https") or not UPSTREAM_URL.hostname:
    raise SystemExit("LLAMA_SWAP_URL must be an http(s) URL")


def upstream_connection() -> http.client.HTTPConnection:
    port = UPSTREAM_URL.port or (443 if UPSTREAM_URL.scheme == "https" else 80)
    if UPSTREAM_URL.scheme == "https":
        return http.client.HTTPSConnection(UPSTREAM_URL.hostname, port, timeout=300)
    return http.client.HTTPConnection(UPSTREAM_URL.hostname, port, timeout=300)


def history_failed_or_done(body: bytes) -> tuple[bool, bool]:
    """(release, done) for a ComfyUI history answer. A queued job keeps the lease; an error releases it."""
    try:
        doc = json.loads(body)
    except (ValueError, UnicodeDecodeError):
        return True, True
    if not isinstance(doc, dict):
        return True, True
    if not doc:
        return False, False
    for entry in doc.values():
        if not isinstance(entry, dict):
            return True, True
        status = entry.get("status")
        if not isinstance(status, dict):
            return True, True
        state = status.get("status_str")
        if state == "error":
            return True, True
        if state != "success":
            return True, True
        return False, True
    return False, False


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: object) -> None:
        # Request lines and bodies are not logged: the gate carries the husband's text and prompts.
        return

    def _send_json(self, status: int, payload: object) -> None:
        body = json.dumps(payload).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def _read_request_body(self) -> bytes:
        length = self.headers.get("Content-Length")
        if length is not None:
            return self.rfile.read(int(length))
        if (self.headers.get("Transfer-Encoding") or "").lower() != "chunked":
            return b""
        body = bytearray()
        while True:
            line = self.rfile.readline().strip()
            size = int(line.split(b";", 1)[0], 16)
            if size == 0:
                self.rfile.readline()
                break
            body += self.rfile.read(size)
            self.rfile.read(2)
        return bytes(body)

    def _forward(self, method: str, read_body: bool = False, release_after: bool = False,
                 release_on_failure: bool = False) -> None:
        body = self._read_request_body()
        headers = {}
        for name, value in self.headers.items():
            lower = name.lower()
            if lower in ("host", "connection", "content-length", "transfer-encoding", "keep-alive"):
                continue
            headers[name] = value
        headers["Host"] = UPSTREAM_URL.netloc
        if body:
            headers["Content-Length"] = str(len(body))
        connection = None
        try:
            connection = upstream_connection()
            connection.request(method, self.path, body=body, headers=headers)
            response = connection.getresponse()
            if read_body:
                payload = response.read()
                self._send_fixed(response, payload)
            else:
                self._send_streamed(response)
            if release_on_failure and not (200 <= response.status < 300):
                LEASE.release()
        except (OSError, http.client.HTTPException):
            if release_on_failure:
                LEASE.release()
            self._send_json(502, {"error": "llama-swap is not answering"})
        finally:
            if release_after:
                LEASE.release()
            if connection is not None:
                connection.close()

    def _send_headers(self, response: http.client.HTTPResponse) -> None:
        self.send_response(response.status)
        for name, value in response.getheaders():
            if name.lower() in ("content-length", "transfer-encoding", "connection"):
                continue
            self.send_header(name, value)
        self.send_header("Connection", "close")
        self.close_connection = True

    def _send_fixed(self, response: http.client.HTTPResponse, body: bytes) -> None:
        self._send_headers(response)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _send_streamed(self, response: http.client.HTTPResponse) -> None:
        self._send_headers(response)
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        while True:
            chunk = response.read(65536)
            if not chunk:
                break
            self.wfile.write(f"{len(chunk):X}\r\n".encode())
            self.wfile.write(chunk)
            self.wfile.write(b"\r\n")
            self.wfile.flush()
        self.wfile.write(b"0\r\n\r\n")
        self.wfile.flush()

    def _handle(self, method: str) -> None:
        path = urlsplit(self.path).path
        if path == "/health":
            self._send_json(200, {"status": "ok", "render": LEASE.active()})
            return

        is_image = path == "/comfyui" or path.startswith("/comfyui/")
        is_inference = path.startswith("/v1")

        if not is_image:
            if is_inference and LEASE.active():
                self._send_json(409, {"error": "a ComfyUI render is using the GPU"})
                return
            self._forward(method)
            return

        if method == "POST" and path == "/comfyui/prompt":
            LEASE.acquire()
            self._forward(method, read_body=True, release_on_failure=True)
            return
        if method == "POST" and path in ("/comfyui/interrupt", "/comfyui/queue"):
            self._forward(method, release_after=True)
            return
        if method == "GET" and path.startswith("/comfyui/history/"):
            body = self._read_request_body()
            connection = None
            try:
                connection = upstream_connection()
                headers = {"Host": UPSTREAM_URL.netloc}
                connection.request(method, self.path, body=body, headers=headers)
                response = connection.getresponse()
                payload = response.read()
                release, _ = history_failed_or_done(payload)
                if release:
                    LEASE.release()
                self._send_fixed(response, payload)
            except (OSError, http.client.HTTPException):
                LEASE.release()
                self._send_json(502, {"error": "llama-swap is not answering"})
            finally:
                if connection is not None:
                    connection.close()
            return
        if method == "GET" and path == "/comfyui/view":
            self._forward(method, release_after=True, release_on_failure=True)
            return
        self._forward(method)

    def do_GET(self) -> None:
        self._handle("GET")

    def do_POST(self) -> None:
        self._handle("POST")

    def do_PUT(self) -> None:
        self._handle("PUT")

    def do_DELETE(self) -> None:
        self._handle("DELETE")


def main() -> None:
    server = ThreadingHTTPServer((LISTEN_HOST, LISTEN_PORT), Handler)
    server.daemon_threads = True
    server.serve_forever()


if __name__ == "__main__":
    main()
