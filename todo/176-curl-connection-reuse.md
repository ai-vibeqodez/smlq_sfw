# 176 — http: reuse libcurl connections instead of a new easy handle per request

**Status: decided, not implemented.**

## Why

`CurlTransport::perform()` creates a libcurl easy handle for one call and destroys it when the call returns, and a
handle's connection cache dies with it: no connection outlives one request. Every completion, embed, rerank,
description, transcription, feed fetch and each poll of a ComfyUI render opens a new connection — a TCP handshake on
the Compose bridge, and for an `https://` provider a TLS handshake with certificate verification. A plain exchange
makes 6–9 such calls, so a remote provider pays that handshake on every one of them; a rendered picture pays 60–600
of them in the poll alone. Operators on remote endpoints see it as reply latency, the model servers as accept load.
On the shipped local graph the saving per call is small: this binds against remote providers.

- `lib/infra/http/src/http_transport.cpp:1` ("libcurl easy handle per call") and `:201` — `curl_easy_init()` and
  `curl_easy_cleanup` inside `perform()`; `:260` `curl_easy_perform`. No `curl_easy_reset`, share or multi handle
  exists in `app/` or `lib/`, and neither `CURLOPT_FRESH_CONNECT` nor `FORBID_REUSE` is set.
- `lib/infra/llm/src/llama_client.cpp:188-196` and `:137-145`, `lib/infra/llm/src/llama_rerank.cpp:107-115`,
  `lib/infra/llm/src/llama_describer.cpp:184-192`, `lib/infra/speech/src/speech_transcriber.cpp:151-159` — one
  request each per model call.
- `lib/infra/comfy/src/comfy_client.cpp:36` and `:194-208` — the history poll, once a second for a whole render.
- `lib/infra/http/include/http/http_worker.hpp:138-152` — one call at a time per worker thread, so a per-thread
  handle needs no lock.
- `docs/LLM.md:182-198` — the transport is documented with no connection policy.

## Acceptance Criteria

1. `CurlTransport::perform()` keeps one easy handle per thread: a `thread_local` RAII holder that lazily calls
   `curl_easy_init()` and `curl_easy_reset()`s before every use, so no option leaks between calls. The checked
   `set(...)` sequence, the per-call header list and every deadline stay as they are; the handle is cleaned up when
   its worker thread exits.
2. `lib/infra/http/tests`: a loopback HTTP/1.1 keep-alive listener (through `lib/shared/platform`'s socket helper —
   no POSIX header in the test itself) counts accepted connections; two sequential `post`s through
   `make_curl_transport` on the calling thread produce one accept, and both answers (status, body, headers) are what
   `transport_contract_test.cpp` pins today.
3. A second case: the listener closes the kept-alive connection between the two calls — the second `post` still
   answers (libcurl reconnects) and the transport adds no retry.
4. The attempt counts the WireMock double sees are unchanged: `docs/e2e/llm-reply.md` E2E-LLM-02 (three attempts on
   a reset), E2E-LLM-05 (a timeout is never retried) and E2E-LLM-08 (each embedding made once) hold with connections
   reused — `make e2e`, which the gate does not run. A reset on a reused connection that libcurl re-sends is a finding
   to report, never a count to widen; no Assert line moves.
5. Measure, against a remote `https://` endpoint: `llm_generation_latency_seconds`, `rerank_latency_seconds`,
   `image_job_latency_seconds` and `web_fetch_latency_seconds`, before and after; a `Trace` line may carry
   `CURLINFO_NUM_CONNECTS` (1 for a new connection, 0 for a reused one).
6. `docs/LLM.md` § The transport gains one sentence on connection reuse.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. `make asan && make tsan` (Linux only): thread-local destruction at worker exit, and a handle no thread shares.
9. One commit: `perf(http): reuse libcurl connections instead of a new easy handle per request`, deleting this task
   file.

## Files

1. `lib/infra/http/src/http_transport.cpp` — `CurlTransport::perform()` and the file header at `:1`.
2. Tests: `lib/infra/http/tests/` — the two loopback cases beside `transport_contract_test.cpp`.
3. Docs: `docs/LLM.md`. `docs/e2e/llm-reply.md` is re-run, not edited (criterion 4).

## Dependencies

- Independent of 162 (web: refuse loopback/private addresses in `WebUrl` and at connect), which also edits
  `CurlTransport::perform()` in `lib/infra/http/src/http_transport.cpp` — whichever lands second rebases on the other.
- Land before 190 (app: one transport for the root) so the shared transport inherits the reuse. 180 changes
  `IHttpTransport`'s signature in `lib/infra/http/include/http/http_transport.hpp` — independent, same rule.
- `docs/DEBT.md`: `speech_transcriber.cpp:63` (the multipart copy) is complementary; no marker is paid. Not a #8/#10
  matter.

## Out of scope

- A `CURLSH` connection cache shared across worker threads (one handle per thread is enough for one call at a time
  per thread), multiplexing (`curl_multi`, HTTP/2) and DNS caching.
- Any change to the retry policy (`docs/LLM.md` § Deadlines and retries) or to what a request carries.
- Streaming the multipart note (`speech_transcriber.cpp:63`'s upgrade path) and the vision body copies (180).
