# 175 — app: keep the reply lane's start barrier off the writer's embedding call

**Status: decided, not implemented.**

## Why

Brain's one lane opens with a bus-wide barrier: `HandlerRunner::drain_lane()` awaits `bus_->drain()` before it takes
its first batch, and that barrier completes only once every delivery the bus started has finished — every
subscriber's, not only the runner's own enqueue-only callback. The root's `MemoryWriter` is one of them, and its
delivery does not return after the `save`: it awaits `attach_embedding`, an HTTP call to the embedding server and the
`save_embedding` that follows. So every burst's first `SendTypingCommand` waits for the embedding of every message
published before the lane was spawned.

The embedding worker has two threads, so a k-message burst waits about ceil(k/2) serialized embeds before "typing…"
appears — the documented p95 is 30.8 ms per query on the CPU embedding server — and a hung embedding server holds
the start of every reply up to the 10 s total deadline, on the one lane, so a second chat waits as well. The docs
promise the opposite: the embedding is best-effort, its own worker pool means "a stalled embedding server never takes
a reply thread", and the writer "never blocks a reply". `send_pieces` pays the same barrier behind each of its own
drains whenever a reply's embedding is in flight.

- `lib/domains/brain/include/brain/handler.hpp:288-293` — the lane opens with `co_await bus_->drain();`.
- `aw::tobus` `src/detail/dispatcher.cpp:109-136` (the pinned sibling) — every delivery counts in `inflight_` until
  its `Task` completes; `drain()` is `inflight_.wait_async()`.
- `app/src/wiring/memory_writer.cpp:45-47` and `:22-32` — the delivery awaits `save`, then `embed` and
  `save_embedding`; `app/src/runtime.cpp:58-60` subscribes it before Brain.
- `lib/domains/brain/src/turn/turn_pipeline.cpp:249-252` — the typing indicator follows the barrier and the batch
  take; `lib/domains/brain/src/turn/turn_pipeline_reply.cpp:252,260` — the drains of `send_pieces`.
- `docs/MEMORY.md:781` and `:851-852`, `app/src/wiring/memory_writer.hpp:28` — the p95, the isolation promise, "never
  blocks a reply".
- `lib/domains/brain/tests/test_orchestrator.cpp:193-216` — already pins the mechanism: a sibling subscriber that
  sleeps 300 ms parks the lane.

## Acceptance Criteria

1. The writer's three deliveries end after their synchronous `save` or `attach_media_text`; `attach_embedding` runs
   as a task the writer owns (an `aw::tpl::threading::tasks::TaskGroup` filled by `co_spawn`) that starts only once
   the save returned — store first, exactly as today.
2. `MemoryWriter::stop()` unsubscribes and then waits on that group; it runs on the run's thread at
   `app/src/runtime.cpp:187`, before the final `bus->drain()`, so shutdown joins every in-flight embedding under the
   same deadlines as today.
3. A new case in `app/tests/` beside `test_memory_writer.cpp`: the production `MemoryWriter`, a fake `ILLMClient`
   whose `embed` blocks until released, and a `create_orchestrator` runner; one `MessageReceivedEvent` —
   `SendTypingCommand` is on the bus before the fake embed is released; released, `stop()` called, the row and then
   its embedding are stored, in that order.
4. The cases that used `bus->drain().wait()` to wait for the embedding (`app/tests/test_memory_writer.cpp`,
   `app/tests/e2e/memory_test.cpp`) call `MemoryWriter::stop()` before asserting; `app/tests/runtime_shutdown_test.cpp`
   pins that an embedding in flight when the run stops is joined before `run_configured` returns.
5. `docs/e2e/turn-flow.md` E2E-BRAIN-02 gains the Assert that the fake `ITdClient` request log holds the burst's
   `setChatTyping` while the double still holds the writer's `embed` of those messages — the lane did not wait for
   it; E2E-MEMORY-06's Warn and metric lines (`docs/e2e/memory.md`) are unchanged.
6. Measure, with `logging.level` Debug: the gap between `channel_tg: accepted …` and the first `sendChatAction` for
   one message, before and after; the lane may add one `Debug` line in `drain_lane` naming the barrier's wait in ms.
7. `docs/EVENT_FLOW.md` step 2 and `docs/MEMORY.md` § Recall (Generation and search) say the embedding runs on the
   writer's own task and the lane does not wait for it; `docs/RUNTIME.md` § Startup and shutdown moves if the stop
   order changes.
8. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
9. `make asan && make tsan` (Linux only): the diff touches the lane's barrier, a task group and the shutdown join.
10. One commit: `perf(app): keep the reply lane's start barrier off the writer's embedding call`, deleting this task
    file.

## Files

1. `app/src/wiring/memory_writer.hpp`, `app/src/wiring/memory_writer.cpp` — the deliveries, the task group, `stop()`;
   `app/src/runtime.cpp` only if the stop order changes.
2. Tests: `app/tests/test_memory_writer.cpp`, a new case beside it, `app/tests/e2e/memory_test.cpp`,
   `app/tests/runtime_shutdown_test.cpp`.
3. Docs: `docs/EVENT_FLOW.md`, `docs/MEMORY.md`, `docs/RUNTIME.md`, `docs/e2e/turn-flow.md`.
4. Brain is untouched: `lib/domains/brain/include/brain/handler.hpp` keeps its barrier for the runner's own deliveries.

## Dependencies

- Independent of the storage tasks 177, 178, 182, 184 and 188 and of 191 (brain: reads out of
  `TurnPipeline::run`); 190 reworks `app/src/wiring/graph.cpp`, which this task does not touch — land in either order.
- `docs/DEBT.md`: no marker is paid; `lib/domains/brain/include/brain/handler.hpp:275` (the `co_spawn` group count)
  stays as it is. Not a #8/#10 matter.

## Out of scope

- A runner-local barrier (a per-runner pending count the bus API does not expose) and any change to `HandlerRunner`.
- Making the post-reply tails concurrent or moving them off the lane (the documented "one more await on the one
  lane"), and streaming a reply that may call a tool (`live_reply` with a catalog is a phase plan).
- Batching the embeddings themselves — two per exchange is the Recall contract — and the 10 ms live-reply poll
  (`turn_pipeline_reply.cpp:32`, a documented `ponytail:`).
