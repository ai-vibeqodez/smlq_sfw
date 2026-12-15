"""The process-case helpers shared by the domain modules: the double, the reply and the readers."""

from __future__ import annotations

import json

from e2e_harness import support

SUCCESS = ("Привет! Я всегда на связи, готова помочь или просто поболтать. А у тебя как настроение?")


# What a reply is when nothing cuts it: the cases that pin the call a turn makes when it is asked whole — its retries,
# its attempt count, its one message — run with `brain.live_reply` off, as their catalog Setup says. A turn with a tool
# to call and a turn with nothing to answer are asked that way whatever the setting says.
BUFFERED = {"brain.live_reply": False}


def start(sandbox: support.Sandbox, text: str, overrides: dict | None = None) -> None:
    support.free_port(9090)
    support.MOCK.start()
    support.MOCK.clear()
    config = {
        "metrics_bind": "127.0.0.1:9090",
        "brain.typos_enabled": False,
        "logging.level": "DEBUG",
        "telegram.husband_user_id": 1000,
    }
    config.update(overrides or {})
    sandbox.write_config(config)
    sandbox.write_scenario({"self": 900, "husband": 1000, "chats": [403], "contacts": [],
                            "messages": [{"chat": 403, "id": 2001, "sender": 1000, "text": text, "after_ms": 200}]})
    sandbox.start("app")
    sandbox.wait_running()


def admin_requests() -> list[dict]:
    document = json.loads(support.http_get(support.MOCK.endpoint + "/__admin/requests"))
    return document.get("requests", [])


def body(request: dict) -> dict:
    raw = request.get("request", {}).get("body")
    try:
        return json.loads(raw) if isinstance(raw, str) else (raw or {})
    except json.JSONDecodeError:
        return {}


def completions() -> list[dict]:
    return [request for request in admin_requests()
            if str(request.get("request", {}).get("url", "")).endswith("/v1/chat/completions")]


def reply_attempts() -> list[dict]:
    """The reply completions alone: a schema tail carries response_format, and recall's query rewrite carries its
    fixed instruction after the static prefix."""
    result = []
    for request in completions():
        if "response_format" in body(request):
            continue
        messages = body(request).get("messages", [])
        if len(messages) > 1 and str(messages[1].get("content", "")).startswith("Перепиши последнюю строку"):
            continue
        result.append(request)
    return result


def reply(sandbox: support.Sandbox, timeout: float = 60.0) -> str:
    return sandbox.wait_for_trace("sendMessage", timeout)["text"]


def wait_log(sandbox: support.Sandbox, needle: str, timeout: float = 10.0) -> str:
    support.wait_until(lambda: needle in sandbox.log_text(), timeout, f"the log line {needle!r}")
    return sandbox.log_text()


def metric(sandbox: support.Sandbox, name: str, labels: str = "") -> float:
    needle = name + labels
    for line in sandbox.wait_metrics().splitlines():
        if line.startswith(needle + " "):
            return float(line[len(needle) + 1:])
    return 0.0


def trace_status(sandbox: support.Sandbox, node: str) -> list[str]:
    with sandbox.db() as db:
        return [row[0] for row in db.execute("SELECT status FROM turn_traces WHERE node_name=?", (node,))]


def wait_trace(sandbox: support.Sandbox, node: str, timeout: float = 10.0) -> list[str]:
    def found():
        statuses = trace_status(sandbox, node)
        return statuses or None

    return support.wait_until(found, timeout, f"the {node} journal row")


