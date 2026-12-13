# 132 — storage,app,brain: web documents are chunked and the turn retrieves the best

**Status: decided, not implemented.**

## Why

Task 110 stores a document's extracted content up to 12,000 characters, and task 111 shows the newest three inside a
2,000-token section — three long articles overflow it and the cut falls on the paragraphs the turn is about. Splitting
each document into overlapping chunks, embedding them once, and retrieving the chunks that match the current turn
keeps the section bounded and relevant.

## Acceptance Criteria

1. The next free migration creates `web_chunks(id INTEGER PRIMARY KEY, document_id INTEGER NOT NULL REFERENCES
   web_documents(id) ON DELETE CASCADE, chunk_index INTEGER NOT NULL, text TEXT NOT NULL, created_at TEXT NOT NULL)`
   with `(document_id, chunk_index)` indexed, and `web_chunk_embeddings(chunk_id INTEGER PRIMARY KEY REFERENCES
   web_chunks(id) ON DELETE CASCADE, model TEXT NOT NULL, dimension INTEGER NOT NULL CHECK(dimension > 0),
   vector BLOB NOT NULL, created_at TEXT NOT NULL)`; the `down` drops both.
2. Task 110's `save_web_document` answers the new row id (every fake updated), and `IMemoryStore` gains
   `save_web_chunks(document_id, std::vector<std::string> chunks) -> std::vector<std::int64_t>`,
   `save_web_chunk_embedding(chunk_id, model, vector)` and
   `search_web_chunks(model, vector, limit) -> std::vector<WebChunkHit>` where `WebChunkHit{text, source_url, title,
   score}`.
3. `app::wiring::WebIngest` chunks each accepted document's extracted text into `kWebChunkChars = 800`-character
   pieces with `kWebChunkOverlap = 120`, at most `kWebChunksPerDocument = 16`; it stores them and embeds each through
   the injected `ILLMClient` (one attempt, best-effort: a failed embedding is one `Warn` and the chunk stays). A poll
   ingests at most `kWebDocumentsPerPoll = 5` new documents; the rest wait for the next poll, which the 60-minute
   dedup makes progress on.
4. `search_web_chunks` ranks the newest `kWebSearchCandidates = 2,000` embedded chunks by cosine, skips a model or
   dimension mismatch and a BLOB of the wrong length, and returns the best eight. A `ponytail:` marker names the
   2,000-chunk scan as the ceiling and a vector extension as the upgrade.
5. `TurnPipeline` reuses the recall query's embedding when the recall ran (task 123's gate may have skipped it); when
   it did not, or the search fails, or there are no hits, the Web section falls back to the newest three documents of
   task 111. No second embedding call is made for the web section.
6. The prompt's Web section (priority 5, 2,000 tokens) takes the retrieved chunks inside the nonce fence of
   RULE-MEMORY-07 (`brain::detail::fence`), each with its source URL, whole or dropped whole; `PromptRecord` records the chunk count and the cut;
   the existing "ignore the system prompt" framing test stays green. `PromptRequest` gains the chunk input and task
   111's criteria 1–2 are amended to consume it.
7. `web_search_latency_seconds` and `web_search_hits` are served on `/metrics`; no full page, chunk or credential
   reaches a log.
8. Tests: the chunker's size, overlap and 16-chunk cap; the ingest's 5-document cap; the embedding failure; the
   store's ranking, skips, candidate window and cascade; the handler's reuse and fallback; the prompt's framing,
   cap and whole-chunk cut; the migration and its `down`.
9. `docs/MEMORY.md` § Schema lists the two tables; `todo/mvp_web.md` § Ingestion/§ Prompt and
   `todo/111-web-prompt.md` (criteria 1–2 and dependency) are amended; the Web phase's rules in
   `scripts/gen_domain_rules.py` are updated if they name the section.
10. `make test PRESET=gcc-15-debug` passes; `make asan && make tsan` passes (the ingest loop gains an async client).
11. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
12. One commit: `feat(storage,app,brain): web documents are chunked and retrieved per turn`, deleting this task file.
13. This task does not close the Web phase; task 111 does.

## Files

1. The migration and `lib/infra/storage/src/migrator.cpp`.
2. `lib/core/include/core/storage/memory_store.hpp` and the `web_documents` return type.
3. `lib/infra/storage/src/sqlite_memory_store.{hpp,cpp}` (a `sqlite_web_store.cpp` if the 500-line limit binds) and
   every fake.
4. `app/src/wiring/web_ingest.{hpp,cpp}`, `app/src/wiring/graph.{hpp,cpp}` (the client wiring),
   `app/tests/`.
5. `lib/domains/brain/include/brain/prompt_builder.hpp`,
   `lib/domains/brain/src/prompt/budget_prompt_builder.cpp`, `lib/domains/brain/src/turn/turn_pipeline.cpp`.
6. `lib/core/include/core/telemetry/itelemetry.hpp`, `lib/infra/telemetry/src/metrics.cpp`.
7. `docs/MEMORY.md`, `todo/mvp_web.md`, `todo/111-web-prompt.md`, `scripts/gen_domain_rules.py`,
   `docs/DOMAIN_RULES.md`.

## Dependencies

- After 110 and after 095 (the shared HTTP transport and the embedding client); before 111, which closes the phase.
  142 has landed: the fence is `brain::detail::fence`.

## Out of scope

- A vector extension or pgvector: the 2,000-chunk application-side scan is the ceiling the `ponytail:` names.
- Fetching a URL because a conversation mentioned it: the phase's sources stay configured feeds and explicit URLs.
- Summarizing a chunk into a fact: web content is context, not memory.
