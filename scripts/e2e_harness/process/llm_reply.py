"""Process cases for the model reply as it is asked whole: every reply here is one message, so each case runs with
`brain.live_reply` off — the call a turn with a tool to call and a turn with nothing to answer are asked with. The
streamed reply is the graph cases of docs/e2e/live-reply.md."""

from __future__ import annotations

from e2e_harness import support
from e2e_harness.process.common import (
    BUFFERED, SUCCESS, admin_requests, body, completions, metric, reply, reply_attempts, start, trace_status, wait_log,
    wait_trace,
)
from e2e_harness.registry import case


@case("E2E-LLM-01")
def llm_01_markerless(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет", BUFFERED)
    assert reply(sandbox) == SUCCESS
    attempts = reply_attempts()
    assert len(attempts) == 1, attempts
    payload = body(attempts[0])
    assert payload["model"] == "gemma-3-12b-it-abliterated.q4_k_m.gguf"
    assert payload["temperature"] == 0.7 and payload["top_p"] == 0.9 and payload["max_tokens"] == 1024
    assert "response_format" not in payload
    assert metric(sandbox, "llm_requests_total", '{status="ok"}') == 1
    assert metric(sandbox, "tg_messages_sent_total", '{status="ok"}') == 1
    assert wait_trace(sandbox, "model_turn") == ["ok"]
    assert wait_trace(sandbox, "query_rewrite") == ["ok"]
    logs = wait_log(sandbox, "brain: llm reply")
    assert "llm: completion ok" in logs


@case("E2E-LLM-02")
def llm_02_unavailable(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_UNAVAILABLE", BUFFERED)
    text = reply(sandbox)
    assert text != SUCCESS
    assert len(reply_attempts()) == 3
    assert metric(sandbox, "llm_requests_total", '{status="unavailable"}') == 1
    assert metric(sandbox, "tg_messages_sent_total", '{status="ok"}') == 1
    assert wait_trace(sandbox, "model_turn") == ["fallback"]
    logs = wait_log(sandbox, "brain: llm failed")
    assert "transport failed" in logs
    assert logs.count("transient failure") >= 2


@case("E2E-LLM-03")
def llm_03_server_500(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_500", BUFFERED)
    first = reply(sandbox)
    assert first != SUCCESS
    assert len(reply_attempts()) == 3
    assert metric(sandbox, "llm_requests_total", '{status="unavailable"}') == 1
    assert wait_trace(sandbox, "model_turn") == ["fallback"]


@case("E2E-LLM-04")
def llm_04_rate_limited(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_429", BUFFERED)
    assert reply(sandbox) != SUCCESS
    assert len(reply_attempts()) == 3
    assert metric(sandbox, "llm_requests_total", '{status="rate_limited"}') == 1
    assert wait_trace(sandbox, "model_turn") == ["fallback"]
    logs = wait_log(sandbox, "brain: llm failed")
    assert "HTTP 429" in logs


@case("E2E-LLM-05")
def llm_05_timeout(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_TIMEOUT", BUFFERED)
    assert reply(sandbox, timeout=90.0) != SUCCESS
    assert len(reply_attempts()) == 1
    assert metric(sandbox, "llm_requests_total", '{status="timeout"}') == 1
    assert wait_trace(sandbox, "model_turn") == ["fallback"]
    assert "transient failure" not in sandbox.log_text()


@case("E2E-LLM-06")
def llm_06_malformed(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_MALFORMED", BUFFERED)
    assert reply(sandbox) != SUCCESS
    assert len(reply_attempts()) == 1
    assert metric(sandbox, "llm_requests_total", '{status="invalid_response"}') == 1
    assert wait_trace(sandbox, "model_turn") == ["fallback"]
    assert "llm: rejecting completion" in wait_log(sandbox, "llm: rejecting completion")


@case("E2E-LLM-07")
def llm_07_empty(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет LLM_TEST_EMPTY", BUFFERED)
    assert reply(sandbox) != SUCCESS
    assert len(reply_attempts()) == 1
    assert metric(sandbox, "llm_requests_total", '{status="invalid_response"}') == 1
    assert wait_trace(sandbox, "model_turn") == ["fallback"]
    logs = wait_log(sandbox, "brain: llm failed")
    assert "llm: rejecting completion" in logs


@case("E2E-LLM-08")
def llm_08_embedding_mismatch(sandbox: support.Sandbox) -> None:
    start(sandbox, "привет", {
        "llm.embedding_providers": [{"name": "local-nomic",
                                     "endpoint": "http://llama-embed-cpu:6969",
                                     "model": "nomic-embed-text-v1.5",
                                     "dimension": 512}],
        **BUFFERED,
    })
    assert reply(sandbox) == SUCCESS
    assert metric(sandbox, "embedding_requests_total", '{status="dimension_mismatch"}') >= 1
    with sandbox.db() as db:
        rows = db.execute("SELECT COUNT(*) FROM embeddings").fetchone()[0]
    assert rows == 0
    assert "app: embedding skipped" in sandbox.log_text()


@case("E2E-LLM-09")
def llm_09_schema_tails(sandbox: support.Sandbox) -> None:
    start(sandbox, "запомни: я люблю зелёный чай", {"metrics_bind": "127.0.0.1:9090", **BUFFERED})
    assert reply(sandbox) == SUCCESS
    wait_trace(sandbox, "facts_extract")
    wait_trace(sandbox, "mood_proposal")
    schema_posts = [request for request in completions() if "response_format" in body(request)]
    names = [body(request).get("response_format", {}).get("json_schema", {}).get("name") for request in schema_posts]
    assert names == ["facts", "mood"], names
    mood = next(request for request in schema_posts if "mood" in str(body(request).get("response_format")))
    assert body(mood).get("max_tokens") == 64
    assert metric(sandbox, "facts_written_total") == 1
    assert metric(sandbox, "mood_proposals_total", '{outcome="applied"}') == 1
    assert metric(sandbox, "llm_requests_total", '{status="ok"}') == 1
    with sandbox.db() as db:
        fact = db.execute("SELECT key, value, confidence FROM facts LIMIT 1").fetchone()
    assert fact is not None and 0.0 <= fact[2] <= 1.0
    assert trace_status(sandbox, "facts_extract") == ["ok"]
    assert trace_status(sandbox, "mood_proposal") == ["ok"]
    logs = wait_log(sandbox, "brain: mood proposal applied")
    assert "brain: fact stored" in logs
