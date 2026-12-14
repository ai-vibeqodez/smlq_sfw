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
