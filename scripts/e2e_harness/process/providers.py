"""Process cases for the ordered model providers: a failed primary falls through, and the fallback's header is sent."""

from __future__ import annotations

from e2e_harness import support
from e2e_harness.process.common import BUFFERED, SUCCESS, body, metric, reply, reply_attempts, start
from e2e_harness.registry import case


@case("E2E-PROVIDER-01")
def provider_01_fallthrough(sandbox: support.Sandbox) -> None:
    support.MOCK.start()
    endpoint = support.MOCK.endpoint
    start(sandbox, "привет", {
        "llm.use_mock": False,
        "llm.providers": [
            {"name": "down", "endpoint": "http://127.0.0.1:1", "model": "down-model"},
            {"name": "mock", "endpoint": endpoint, "api_key": "provider-secret", "model": "mock-model"},
        ],
        "llm.embedding_providers": [
            {"name": "local-nomic", "endpoint": endpoint, "model": "nomic-embed-text-v1.5", "dimension": 768},
        ],
        "llm.rerank_endpoint": "",
        **BUFFERED,
    })
    assert reply(sandbox) == SUCCESS
    attempts = [request for request in reply_attempts()
                if body(request).get("messages", [{}])[0].get("content", "").startswith("Ты — Саманта")]
    assert len(attempts) == 1, attempts
    request = attempts[0]["request"]
    assert body(attempts[0])["model"] == "mock-model"
    assert request["headers"].get("Authorization") == "Bearer provider-secret"
    assert metric(sandbox, "llm_provider_requests_total", '{provider="down",status="fallthrough"}') >= 1
    assert metric(sandbox, "llm_provider_requests_total", '{provider="mock",status="ok"}') >= 1
    assert metric(sandbox, "llm_requests_total", '{status="ok"}') == 1
    logs = sandbox.log_text()
    assert "llm: provider fallthrough" in logs
    assert "from='down' to='mock'" in logs
    assert "provider='mock'" in logs
    assert "provider-secret" not in logs


@case("E2E-PROVIDER-02")
def provider_02_daily_cap(sandbox: support.Sandbox) -> None:
    support.MOCK.start()
    support.MOCK.clear()
    support.free_port(9090)
    endpoint = support.MOCK.endpoint
    sandbox.write_config({
        "metrics_bind": "127.0.0.1:9090",
        "brain.typos_enabled": False,
        "brain.live_reply": False,
        "facts.enabled": False,
        "logging.level": "DEBUG",
        "telegram.husband_user_id": 1000,
        "llm.use_mock": False,
        "llm.providers": [
            {"name": "primary", "endpoint": endpoint, "model": "cap-primary", "daily_token_cap": 1},
            {"name": "fallback", "endpoint": endpoint, "model": "cap-fallback"},
        ],
        "llm.embedding_providers": [
            {"name": "local-nomic", "endpoint": endpoint, "model": "nomic-embed-text-v1.5", "dimension": 768},
        ],
        "llm.rerank_endpoint": "",
    })
    sandbox.write_scenario({
        "self": 900,
        "husband": 1000,
        "chats": [403],
        "contacts": [],
        "messages": [
            {"chat": 403, "id": 2001, "sender": 1000, "text": "ок", "after_ms": 500},
            {"chat": 403, "id": 2002, "sender": 1000, "text": "да", "after_ms": 6000},
        ],
    })
    sandbox.start("app")
    sandbox.wait_running()
    support.wait_until(lambda: len(sandbox.replies()) >= 2, 30, "two replies")

    def reply_models() -> list[str]:
        attempts = [request for request in reply_attempts()
                    if body(request).get("messages", [{}])[0].get("content", "").startswith("Ты — Саманта")]
        return [body(request).get("model") for request in attempts]

    support.wait_until(lambda: len(reply_models()) >= 2, 20, "two reply completions")
    models = reply_models()
    assert models[:2] == ["cap-primary", "cap-fallback"], models
    with sandbox.db() as db:
        primary = db.execute(
            "SELECT prompt_tokens, completion_tokens FROM provider_usage WHERE provider='primary'").fetchone()
        fallback = db.execute("SELECT prompt_tokens FROM provider_usage WHERE provider='fallback'").fetchone()
    assert primary is not None and primary[0] > 0 and primary[1] > 0, primary
    assert fallback is not None, fallback
    assert metric(sandbox, "llm_provider_tokens_total", '{provider="primary"}') > 0
    assert metric(sandbox, "llm_provider_requests_total", '{provider="primary",status="quota"}') >= 1
    assert metric(sandbox, "llm_provider_skipped_total", '{provider="primary",reason="daily_cap"}') >= 1
    assert metric(sandbox, "llm_provider_requests_total", '{provider="fallback",status="ok"}') >= 1
    logs = sandbox.log_text()
    assert "llm: provider daily cap reached" in logs
    assert "provider='primary'" in logs
