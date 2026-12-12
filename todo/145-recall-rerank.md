# 145 — brain,infra: recall reranks its candidates

**Status: decided, not implemented.**

## Why

The cosine search of [MEMORY § Recall](../docs/MEMORY.md#recall) takes the best 8 of the newest 32 embeddings. It is
cheap, but a vector compares the query and a message separately: loosely related turns crowd the excerpt section and
the local model reads noise as context. A cross-encoder sees the query and a candidate together and reorders the same
candidates; it changes selection, not the budget, so the prompt-budget table does not move.

## Acceptance Criteria

1. Two settings arrive by [CONFIGURATION § Adding a setting](../docs/CONFIGURATION.md#adding-a-setting):
   `llm.rerank_endpoint` and `llm.rerank_model`. An empty endpoint is the documented off switch (the
   `media.transcription.endpoint` precedent); URLs use the existing rules; a reload does not apply them (restart-only).
2. `core::llm::ILLMClient` gains `rerank(query, texts) -> std::vector<float>`; the adapter calls the pinned llama.cpp
   server's `POST /rerank` (Jina/TEI shape), validates exactly one finite score per text, and maps transport failures
   to the existing error codes — no new code.
3. The call runs on its own small pool (2 threads), 2 s connect / 10 s total, zero retries — the same `embed` shape and
   the same reason: a stalled reranker never takes a reply thread.
4. `TurnPipeline`: after `similar_messages` returns its candidates and before task 124's window expansion, the top
   `kRerankCandidates = 16` are reranked against the rewritten query; they are ordered by rerank score, ties by cosine
   then message id, and the window anchors are the reranked ones. Disabled, a failure or fewer than two candidates
   leaves the cosine order unchanged; one `Warn` and `rerank_requests_total{status="ok|disabled|error"}` record it.
   `memory_search_latency_seconds` stays cosine-only and `memory_search_top_score` stays a cosine histogram.
5. The reranker is a third llama.cpp instance: `llama-rerank-cpu`/`llama-rerank-gpu` profile fragments with
   `--reranking` and a `bge-reranker-v2-m3` gguf, following [DOCKER § Compose services](../docs/DOCKER.md#compose-services)
   and one-server-one-model. The pinned server image is checked for `/rerank`; if it lacks it, the image is bumped and
   [DEPENDENCIES](../docs/DEPENDENCIES.md) records the pin.
6. `rerank_latency_seconds` is served on `/metrics`; the query, the candidates and the scores never reach a log or a
   label.
7. `lib/infra/llm/tests/` pins the request shape, the score validation, the deadline and the no-retry rule against a
   scripted transport; `lib/domains/brain/tests/test_llm.cpp` pins the reorder, the fail-open, the disabled path, the
   fewer-than-two path and that the window expands the reranked anchors.
8. `RULE-MEMORY-05` in `scripts/gen_domain_rules.py` states the reorder and the cosine fallback; its pinned cases stay
   green, one new case is tagged, and `docs/DOMAIN_RULES.md` is regenerated.
9. `docs/LLM.md`, `docs/CONFIGURATION.md`, `docs/MEMORY.md` § Recall/§ Observability, `docs/DOCKER.md` § Profiles and
   `docs/ROADMAP.md` name the reranker; no migration and no storage change.
10. `make test PRESET=gcc-15-debug` passes; `make asan && make tsan` passes (the pool).
11. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
12. One commit: `feat(brain,infra): recall reranks its candidates`, deleting this task file.

## Files

1. `lib/core/include/core/llm/llm_client.hpp` (the method), `lib/infra/llm/` (the adapter, its pool and deadlines,
   tests).
2. `lib/domains/brain/src/turn/turn_pipeline.cpp`, `lib/domains/brain/tests/test_llm.cpp`.
3. `lib/core/include/core/telemetry/itelemetry.hpp`, `lib/infra/telemetry/src/metrics.cpp`.
4. `lib/core/include/core/config/` (the two keys), `app/config.base.json`, `lib/core/tests/config_test.cpp`.
5. `docker/compose*.yml`, `docs/DOCKER.md`, `docs/LLM.md`, `docs/CONFIGURATION.md`, `docs/MEMORY.md`,
   `docs/ROADMAP.md`, `docs/DEPENDENCIES.md`.
6. `scripts/gen_domain_rules.py`, `docs/DOMAIN_RULES.md`.

## Dependencies

- After 123 (the gate), 124 (the window) and 125 (the rewritten query); it reorders the candidates those tasks deliver.

## Out of scope

- Reranking web chunks, notes or the tool index: follow-ups if their data asks.
- A generative reranker on the reply client: a second round trip on the reply path.
- The score floor: task 123's histogram calibrates it first.
- pgvector or any storage change.
