# 156 — speech: check cancel after the blocking synthesis, not only between reads

**Status: decided, not implemented.**

## Why

`record_audio` is the one tool whose call waits for its work, on the assumption that a synthesis is seconds, well
inside the call's 10 s deadline. `WyomingTtsClient` reads the cancellation token before the call and again only when
a socket read comes back empty, so a Piper that streams audio chunks steadily for 14 s — a cold start, a long text, a
loaded one-CPU container — never hands it an empty read: at 10 s the executor's deadline fires and the model reads
`tool_timeout`, the synthesis nonetheless completes, and `RecordAudio` publishes the note. The model then says it
could not record or calls the tool again, the cache already holds the note, and the same voice note arrives twice.

Shutdown is the second exposure of the same gap: `HandlerRunner::stop()` cancels and joins the lane, `tools->stop()`
waits for nothing (`RecordAudio` does not override the empty `IToolProvider::stop()`), and the provider coroutine
resumes after `~WyomingTtsClient` joined its worker to touch members of a destroyed client. The decisive evidence:

- `lib/core/include/core/media/imedia.hpp:111-115` — the contract: "Throws OperationCanceledException when `cancel`
  fires before the note is ready — a shutdown must not wait out a synthesis."
- `lib/infra/speech/src/wyoming_tts_client.cpp` — the token is read at `:340` and in `FrameReader::fill` at `:203`,
  only on an empty read; `speak`'s loop (`:402-450`), the encoding and the cache write (`:452-463`) never look
  again; `synthesize` resumes at `:344-360` and returns the note.
- `lib/domains/brain/src/tools/tool_runner.hpp:42` — `kToolTimeout{10'000}` for every call;
  `lib/infra/speech/include/speech/wyoming_tts_client.hpp:52` — the synthesizer's own deadline is 120 s.
- `lib/domains/tools/src/executor/tool_executor.cpp:197-207` — at the deadline the executor answers `tool_timeout`
  and leaves the provider running; `lib/domains/tools/src/providers/record_audio.cpp:83-87` publishes on any
  successful note with no token check.
- `lib/infra/llm/src/completion_stream.cpp:127-130` is the pattern next door: the token outranks the transport.

## Acceptance Criteria

1. `WyomingTtsClient::synthesize` re-tests `cancel` immediately after `co_await worker_.run(...)`, before any member
   is touched, and throws `OperationCanceledException`; the frame reader tests the token once per frame, so a long
   synthesis stops at the next chunk rather than at `audio-stop`.
2. `RecordAudio::execute` re-tests the token immediately before `bus_->publish` — the rule every handler follows.
3. A speech test over a scripted connection whose `audio-stop` arrives only after the token was cancelled:
   `synthesize` throws `OperationCanceledException` and `tts_requests_total` does not move.
4. A tools test with a fake synthesizer that completes after the executor's deadline: the executor answers
   `tool_timeout`, and the bus holds no `SendVoiceCommand` once the fake completes.
5. `docs/e2e/voice.md` gains, beside E2E-VOICE-10, "a synthesis that finishes after the call's deadline publishes no
   note"; `docs/EVENT_FLOW.md` § 3 (*A voice note is answered when it exists*) and `docs/LLM.md` § *Speech: the
   record_audio tool* say a note is dropped once its call is over.
6. The shutdown tests (`app/tests/runtime_shutdown_test.cpp`) gain a stop with a `record_audio` call in flight, and
   asan and tsan pass over them.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only) — the diff
   touches coroutines, cancellation and the shutdown lifetime order.
8. One commit: `fix(speech): check cancel after the blocking synthesis, not only between reads`, deleting this task
   file.

## Files

1. `lib/infra/speech/src/wyoming_tts_client.cpp`, and `lib/infra/speech/include/speech/wyoming_tts_client.hpp` if
   the reader's shape changes; `lib/domains/tools/src/providers/record_audio.cpp`.
2. Tests `lib/infra/speech/tests/tts_test.cpp` and `wyoming_fake.hpp` (the scripted connection),
   `lib/domains/tools/tests/test_record_audio.cpp`, `app/tests/runtime_shutdown_test.cpp`.
3. `docs/e2e/voice.md`, `docs/EVENT_FLOW.md`, `docs/LLM.md`.

## Dependencies

- Independent of 154 (the PostgreSQL cutover) and of 155: lands in any order.
- Pays no DEBT marker: the `ponytail:` at `lib/domains/tools/src/executor/tool_executor.cpp:198` stays, because a
  hung provider still outlives its call — this task is a provider that completes late.
- Nothing under ai-warevo/.github.

## Out of scope

- Cancelling the blocking socket call itself (a close from another thread): the worker finishes its read slice and
  only the result is dropped.
- The management tools, which ignore the deadline token altogether
  (`lib/domains/tools/src/providers/management_tools.cpp:202`): each of their requests is bounded to 5 s — a
  follow-up.
- `take_photo` (its job is joined by `stop()`), `react_with_emoji` (its query is bounded to 5 s), the numbers
  (`kToolTimeout`, the 120 s deadline, the read slice) and an MCP provider that outlives its call (157, 159).
