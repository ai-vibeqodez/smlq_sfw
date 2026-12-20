# 180 — llm: build the vision request body with one copy of the base64 image

**Status: decided, not implemented.**

## Why

For an S-byte image `describe()` allocates S + 5 × 4/3·S and copies most of it on the pool thread before the request
leaves: the base64 text is built once into a temporary, copied into `uri`, into the JSON DOM, into the dumped body,
and once more into the `HttpRequest` built inside the retry loop — although `CurlTransport::perform()` takes
`const HttpRequest&` and the interface takes the request by value. At the 20 MiB cap that is about 127 MiB of copying
and a 73 MiB live peak per photo, on the single core and the 2 GiB the bot is limited to. Vision is on by default, so
it binds per photo, worst for large originals; the transcription path pays the same per-attempt copy when a speech
server is configured. The expected effect is one base64 buffer and no per-attempt copy, with the same JSON leaving.

- `lib/infra/llm/src/llama_describer.cpp:47-78` (`base64()`), `:116` (the temporary copied into `uri`), `:119` (into
  the DOM), `:120-125` (`.dump()`), `:184-191` (per attempt, into the request).
- `lib/infra/http/include/http/http_transport.hpp:100` — `post(HttpRequest request)` by value;
  `lib/infra/http/src/http_transport.cpp:193-195` — `perform()` takes `const HttpRequest&`.
- `app/config.base.json` — `media.vision_enabled: true`, `media.max_image_bytes: 20971520`;
  `docker/compose.yml:79-83` — `cpus: "1.0"`, `memory: 2G`.
- `lib/infra/speech/src/speech_transcriber.cpp:151-159` — the multipart body copied per attempt; `:63` — the marker
  says "twice the cap in RAM", and this copy makes it three.

## Acceptance Criteria

1. `make_image_description_body` assembles the body once: `uri` is moved into the DOM (`json::object()` with
   `emplace`, or a `json` built from the moved string) or the base64 is appended in place behind
   `nlohmann::json(prompt).dump()`, and the dumped string is the one buffer. The JSON that leaves is byte-for-byte
   today's.
2. `IHttpTransport::post`, `get` and `post_stream` take `const HttpRequest&`; the describer and the transcriber build
   their `HttpRequest` once before the retry loop; every scripted-transport fake
   (`lib/infra/llm/tests/transport_fake.hpp` and the speech, comfy, web, mcp and http tests' own) is updated.
3. `lib/infra/llm/tests` (describer cases): the request body for a small image is pinned against today's literal
   JSON; a transient first answer still produces two identical requests at the fake transport.
4. A test-local counting `operator new` in the describer test: bytes allocated for a 1 MiB image fall from about
   7.7 MiB to at most about 3.7 MiB (image + one base64 buffer + the dumped body).
5. Measure: peak RSS of the describer case with a 20 MiB image (`/usr/bin/time -v`), before and after.
6. `docs/LLM.md` § Seeing: the describer gains one sentence — the image is encoded once into the request body.
   `docs/e2e/media.md` E2E-MEDIA-01 and E2E-MEDIA-02 keep their Assert lines: the description still arrives behind
   its provenance, inside one frame. If the `speech_transcriber.cpp:63` marker's text is corrected, `docs/DEBT.md` is
   regenerated in the same commit.
7. `lib/infra/http/tests/transport_contract_test.cpp` compiles against the new signature and stays green.
8. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
9. One commit: `perf(llm): build the vision request body with one copy of the base64 image`, deleting this task file.

## Files

1. `lib/infra/llm/src/llama_describer.cpp` — `base64`, `make_image_description_body`, the retry loop.
2. `lib/infra/http/include/http/http_transport.hpp` (the signature) and `lib/infra/speech/src/speech_transcriber.cpp`
   (the request built once).
3. Tests: `lib/infra/llm/tests/` (the describer cases and the counting `operator new`),
   `lib/infra/http/tests/transport_contract_test.cpp`, and the transport fakes of the clients whose calls change.
4. Docs: `docs/LLM.md`; `docs/DEBT.md` only if the marker text changes.

## Dependencies

- 176 changes `CurlTransport::perform()` and this task changes the interface above it — independent; whichever lands
  second rebases in `lib/infra/http/src/http_transport.cpp`. 186 (shared UTF-8 code-point helper) may take
  `truncate_at_code_point`; this task does not need it.
- `docs/DEBT.md`: `speech_transcriber.cpp:63` is corrected in text only, never removed — the `curl_mime` streaming
  stays the marker's upgrade path. Not a #8/#10 matter.

## Out of scope

- Streaming the multipart note with a `curl_mime` file part (the marker's upgrade path) and the connection reuse (176).
- Resizing or recompressing the image before it is sent, and the describer's cache.
- The `HttpRequest` copies of the LLM clients' JSON bodies (kilobytes): they go away with the signature change and
  are not otherwise pursued.
