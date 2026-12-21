# Domain boundaries

## The two seams

Every domain is a static library that talks to the others through two seams only: the contracts in `core` and
`aw::tobus::IEventBus`.

## Allowed edges

A `smlq_sfw::` link outside the layer rule is a defect, and `aw_smlq_sfw__check_domain_graph()` fails the configure on
it. The rule itself — which folder is which layer, and which layer may link which — is
[Modules § The dependency graph](MODULES.md#the-dependency-graph); this page is about what crosses the two seams.

- `aw::aw_tobus` — as `std::shared_ptr<aw::tobus::IEventBus>`; a domain never names `InProcessBus`. Only
  `app/src/runtime.cpp` constructs the transport, so swapping in a network transport later is a one-file change.
- `telemetry/logger.hpp` — the logging functions are a sanctioned direct include in every domain. Diagnostics never
  travel on the bus.
- Infrastructure: `aw::aw_tpl`, `fmt`, `ctre`, and per-domain libraries such as `Td::TdStatic` in `channel_tg`.

`core` links no domain and no bus; `app` is the composition root and the only component that decides the process exit
code.

## Inside a domain: the `src/` ladders

**`channel_tg`'s private `src/` is a ladder.** Its files live in nine directories, and that list is the dependency
order: `td` (the `ITdClient` seam, and the one TU naming `td::ClientManager`), `inbound` (the roster, the filter's
decision, the dedup cache), `auth` (the credential seam, the prompt thread, TDLib's auth vocabulary), `outbound` (the
send contract, the photo command's file checks and Telegram's 4096-unit split), `limits` (the token bucket and its two
limiters), `requests` (the request table, its kinds and the provisional-send traces), `queries` (the read side:
`ChannelQueries` over the request table, the slots a query coroutine waits in, and the chat-scoped DTOs they answer with),
`management` (the one owner-command path: the gate that checks the owner, the chat scope, the idempotency key, the
confirmation nonce and the audit claim before an operation runs, the pending row's asking chat and proposing key, and
`ChannelManagement`, the account's contacts, profile, files and membership, a chat's messages and a member's status
through it, the reads beside them — the public-chat search among them — the checkpoint's narrow pending/cancel view and
the value checks and answer readers its five translation units share)
and `channel` (the `TgChannel` class across its TUs — the lifecycle, the loop, the auth dispatcher, the traffic, the photo
send, the sends both halves ask with, and the factory).

A file includes its own directory or an earlier one, never a later one, and a file directly under `src/` has no layer at
all. The include is the edge, so
[cmake/aw_smlq_sfw__check_src_ladder.cmake](../cmake/aw_smlq_sfw__check_src_ladder.cmake) — run by a target the module's
`CMakeLists.txt` makes a dependency of its library, so a header-only edit is checked on the next build — fails the build
on an upward include, the way `aw_smlq_sfw__check_domain_graph()` fails the configure on a back-link.

The split is what makes the parts testable on their own: only `channel/` genuinely shares one receive thread and a
handful of atomics. A phase's new area is a new directory inserted before `channel/` — the Messages and Groups phases
extend the `management/` area Contacts created, and the class that composes their operations is `channel/`'s — never a
reason to reshuffle the ones already there.

**`brain`'s private `src/` is a ladder too.** Its files live in `character` (the derived activity state, the mood engine
and its proposal's parse, the approved personality's reader and redactor, the reply's typo pass, and the proactive
policy and its tick), `prompt` (the budgeted builder and its token arithmetic), `tools` (the bounded tool loop, the
exposure mode, the retrieval index and Brain's own `find_tools` metatool), `turn` (the one turn pipeline, where every
stage of a reply lives),
`handlers` (the `Handler<T>` implementations that hand a batch to a pipeline) and `orchestrator` (the factory that
composes them), in that dependency order.

The same `check_src_ladder.cmake` target in `lib/domains/brain/CMakeLists.txt` fails the build on an upward include or a
file directly under `src/`. Brain holds no provider of its own — the registry, the argument validation and the execution
are `domains/tools` — so its `tools/` area is the loop, the exposure and the one metatool Brain answers itself, never a
tool over a Telegram query; and a phase's new area is a new directory inserted before `handlers/`, never a file beside
it.

**`tools`'s private `src/` is a ladder as well.** Its files live in `registry` (the mutex-guarded name index, the
catalog and the routes, whose version a registration or an MCP merge bumps), `validate` (the argument gate every call
passes before a provider sees it), `providers` (a provider's `tools`/`execute` seam: the v1, notes, photo and management tools, one
file each over the seam it reads, the MCP provider with its listed-tool refresh, and the shared answer shapes they
compile their JSON with) and `executor` (the one dispatch, with the per-call deadline and the result cap every provider
inherits, the local or MCP route it chooses, and the stop that joins the MCP refresh and ends the work a call leaves
behind), in that dependency order.

The same `check_src_ladder.cmake` target in `lib/domains/tools/CMakeLists.txt` checks it. A phase that adds a provider
family — the channel queries, the notes, the media, the management operations, MCP — adds files under `providers/` and registers them in the
factory, never a file beside `src/`; a provider never reaches up into `executor/`.

## The tool contract crosses as a query

`core/tools/tool.hpp` holds the values a call is made of — `ToolSpec` (one catalog entry, plus the Russian
`search_text` tags Brain's retrieval index embeds and a request never carries), `ToolCall` (what the model asked for),
`ToolResult` (the answer, `is_error` marking a refusal the model should read and recover from), `ToolInvocation` (whose
turn, which chat and sender, which message the turn answers and which deadline) and `ToolCatalog` — and
`core/tools/executor.hpp` the query above them, `list_tools` and `execute`, and `stop`, the root's shutdown step for
a tool whose work outlives its call.

The registry holds the local tools the build ships and the MCP tools `tools::McpToolProvider` merges: at most 16 per
server, 32 MCP tools and 64 in the merged catalog, with the catalog version bumped on every merge that changes the set so
`brain::ToolIndex` rebuilds on its next lookup. `McpToolProvider` refreshes each configured server in the background at
most once a 60-second window on the injected clock, normalizes and reduces what it lists before the merge, and is
fail-open — a failed list keeps that server's previous tools, a server that is down removes its own, and no MCP failure
fails the start, the channel or a reply. A route is either a local provider slot or the MCP `{server, remote_tool}` the
executor hands to `core::IMcpClient::call_tool` under the invocation's trace and deadline, and its named tool is never a
Brain type. Above the prompt's exposure bound Brain retrieves rather than truncates: `find_tools` is its own metatool
and never reaches the executor, so the only calls the registry sees are the ones the round's exposure named.

Brain holds that query and never a registry, a provider or an MCP type, which is why a networked executor that publishes
a command and waits for its result ([ROADMAP § Beyond the plans](ROADMAP.md#beyond-the-plans)) replaces the
implementation instead of the caller; `tools::create_tool_executor` is the only place a provider is named, and the app
is the only caller. The MCP client is `infra/mcp`: it implements `core::IMcpClient` over the shared `infra/http`
transport, speaks JSON-RPC 2.0 (initialize, notifications/initialized, tools/list, tools/call) and keeps every HTTP,
stdio and JSON-RPC type behind that contract.

The executor owns what every tool shares — the argument gate (a call whose arguments are not a JSON object is
`tool_arguments_invalid` before any provider runs), the scope guard (an argument named `chat_id` or `user_id` that
carries anything but the turn's own chat or its sender on a read tool is `invalid_operation` before any provider runs,
with one `Warn` and `tool_scope_refused_total{tool}`, [RULE-ACCESS-09](DOMAIN_RULES.md); the management tools are the
owner-command gate's caller and their targets are checked there), the per-call deadline taken from
`ToolInvocation::timeout` and the 8 KiB result cap, cut at a code point boundary — so a provider owns only its own
fields, its own range checks and its answer; a call's failure is one stable `ErrorCode` (`tool_unknown`,
`tool_arguments_invalid`, `tool_timeout`, `tool_unavailable`) and one log line carrying the trace, the tool and the
code, never the arguments or the result. A
provider whose call answers before its work does — `take_photo`, whose picture is minutes of rendering — tracks that work
and ends it in its `stop()`, which the executor's own forwards once the lane that issued the calls has stopped; a
provider whose every call ends with `execute` needs nothing there, `record_audio` included: its call waits for the
synthesis, and a synthesis that outlives the call is dropped when the provider resumes — it reads its token, never
the graph — so there is nothing to join. An MCP call's answer is untrusted data: it travels in the `role: "tool"` message
and is never a system instruction or a chat message, a failure becomes an error `ToolResult` with its code, and no
argument, result, header or env value reaches a log, a label or an error message ([RULE-ACCESS-10](DOMAIN_RULES.md)).

## Adding an interaction

Declare the struct in `lib/core/include/core/events/<kind>.hpp` — `channel.hpp` for a fact a channel publishes,
`messaging.hpp` for an order a channel executes, a new `<context>.hpp` for a new area — starting with `TraceId` (the
`static_assert(events::HasTraceFirst<T>)` in those files is the check; every trace id value comes from a source in
`core/trace_id.hpp`, never from a hand-built string), the id aliases from `core/types.hpp`, then `publish<T>(...)` from
the producer and `subscribe<T>(...)` in the consumer's `start()`, keeping the returned `aw::tobus::Subscription` as a
member that the consumer's `stop()` cancels.

Never add a method to another domain's interface for a notification. A struct whose name ends in `Request` or `Response`
is a method's parameter or return value, not a bus message: a caller that needs the answer is a query (next paragraph),
and a one-way bus has no way to hand it back.

## When not to use the bus

A query that needs a result (store and load memory, generate a completion) stays a coroutine method on a `core`
interface that the implementing domain provides; a metric or health observation goes through the injected
`core::ITelemetry`.

`publish` is fire-and-forget and never returns a value; routing counters through the pool would queue them under load
and make `drain()` wait on a counter.

## The lane

**A handler.** A feature's reaction to one bus message is a `Handler<T>` (`brain/handler.hpp`): one class, one
`handle(T message, CancellationToken)` coroutine (and, for a handler that answers a burst as a whole, one
`handle_batch(std::deque<T>, CancellationToken)` override), the business rule and nothing else.

**The runner.** `HandlerRunner<T>` owns everything else once for every handler — the subscription, running each delivery
as a tracked task, skipping deliveries once stopping began, routing exceptions to the log, and the ordered `stop()`:
unsubscribe, drain, cancel, join, final drain (pinned by `test_orchestrator`). The stop is terminal at both levels: a
stopped runner refuses `start()` with an `Error` and does not resubscribe, and so does the orchestrator — the shared
token is spent, so a restart would accept every delivery only to drop it. The stop also completes when a cancellation
callback a handler registered throws: `cancel()` runs them all and rethrows the first, so the runner catches it, logs
one `Error` and joins anyway, and a half-finished sequence leaves `started_` set for the destructor to finish. Whatever
the cancelled lane still held goes back with it — the inflight count and the `brain_waiting_chats` gauge both return to
zero. `Orchestrator` holds a set of runners and one shared cancellation source and task group, so shutdown is a single
sequence; it subscribes to nothing and holds no rule.

**The token is the shutdown check.** The token a handler receives is also its shutdown check: a handler re-tests it
immediately before publishing, and that test is the contract rather than a lock — a stop landing between the test and
the `publish` still delivers one command, which the root's final drain reaches a live consumer with.

**By value.** The message is passed **by value** into `handle`, and the whole batch **by value** into `handle_batch`:
the coroutine runs after the bus's delivery frame is gone, and a reference there read a reused frame under contention.

**Ordering and bounds.** The ordering and the bounds live in `HandlerRunner`, the one place that spawns: one lane (a
message from another chat waits, nothing preempts a reply that is running), one coalesced batch per chat sorted by
`message_id`, handed to the handler once, the husband's tier before any other's, a drain loop that first awaits the
bus's `drain()` — the quiescence point that says every delivery started before it has run its (enqueue-only) callback —
so the whole burst is queued before the first batch is taken; without that barrier a lane spawned by the burst's last
message would take it at once. The runner also bounds the work: `HandlerLimits{max_inflight, max_waiting_chats}`,
overflow dropped at `Warn` with the message's `trace_id` and counted in `brain_messages_dropped_total{reason}`
(`RULE-BRAIN-01..04`).

**The batch hand-over.** `handle_batch`'s default applies `handle` to each message in turn; `TurnHandler` overrides it
and hands the whole batch — every request's message, in the order the runner sorted them — to `brain::TurnPipeline` as
one `TurnInput`, with the last message current and the earlier ones context. `add_handler` takes the batch key beside
the priority predicate; the turn handler's is `(chat_id, trigger)`, so an inbound burst and a proactive turn of one chat
are two batches on the one lane.

## Semantics that shape the code

- `publish` returns before any handler runs: handlers execute concurrently on the `aw::tpl` pool, with no ordering
  between handlers or between two events delivered to one handler — workers race for the subscriber's mutex, so a burst
  arrives in any order. Ordering is the consumer's concern, and the order a consumer can keep is one the message
  carries: the lane, the batch key and `HandlerLimits` are [§ The lane](#the-lane) (`RULE-BRAIN-01..03` in
  [DOMAIN_RULES.md](DOMAIN_RULES.md#brain--in-which-order-conversations-are-answered)).
- Cancelling a `Subscription` stops new deliveries only; a delivery already spawned runs to completion. A consumer that
  tears down state a handler reads therefore cancels its subscriptions and then `co_await bus_->drain()` before touching
  it — Brain's `stop()` does exactly that — or is stopped by the composition root after the root's own drain, which is
  the channel's contract: `IChannel::stop()` assumes no command delivery is in flight and never drains a bus it does not
  own. The channel still guards the one object such a delivery touches: `client_` is read through a mutex-guarded
  snapshot (`client_snapshot()`) that outlives the call, so the teardown clears the member after the joins while a
  delivery that is already sending keeps the client alive; a `send` that finds the channel closing drops through the
  same `channel_auth_fail` line as one to a channel not yet authorised.
- `drain()` is the quiescence point and is idempotent; the composition root is the component that knows when every
  publisher has stopped, so the shutdown order is its sequence in [runtime.cpp](../app/src/runtime.cpp):
  `channel->stop_accepting()` (no new `MessageReceivedEvent`) → the proactive tick's cancellation (Initiative is the
  one producer that writes without being asked, refused before any other phase's work, joined before Brain stops) →
  the deferred queue's and the web poll's → the turn intake's `stop()` (no request is published after its handler's
  subscription is gone) → `brain->stop()` (joins every handler) → the tool executor's `stop()` (joins the MCP refresh
  thread and ends the photo jobs a turn left behind; the lane is joined, so no tool call is in flight) → the MCP
  client's `stop()` (its stdio children are terminated and reaped after the refresh thread can no longer list) → the
  reload thread's `stop()` (nothing reads the prompt
  once Brain stopped, so the watcher is joined before the drain) → `bus->drain()` (the handlers' last commands reach the
  channel) → `channel->stop()` → the writer's subscriptions, the retention coroutine, the backup job and the storage
  sampler → the start guard's wait → one last `bus->drain()` — no publisher is left by the end of
  that sequence, so the second drain is the root's final word: every delivery spawned during the teardown (a terminal
  `ChannelErrorEvent` that beat the close) has run before `run_configured` returns and before the subscription is
  dropped. The start guard is a detached `start()` tracked in a `TaskGroup` and waited for there, so a start that fails
  while the channel is being torn down cannot report into a frame that is gone; both it and the terminal handler capture
  a heap-owned run state (exit code, start failure, the host's `StopSource`), never a reference to the frame. The last
  step is the receive loop's, on its own thread: settle the sends still pending, send TDLib's `close`, keep receiving
  until `authorizationStateClosed`, each within `kShutdownStepTimeout` on the injected clock, and only then destroy the
  client — a step that runs out of time logs at `Error` and the shutdown goes on. Destroying a client TDLib has not
  confirmed makes `~ClientManager` close it in a loop with no bound, which is why the close is explicit and logged.
  `ChannelStoppedEvent` and the last teardown line are published before the lifecycle is told `stopped`, so a second
  concurrent `stop()` waits on `lifecycle_cv_` for the whole teardown instead of returning into a channel still using
  itself.
- `TgChannel`'s `start()` / `stop_accepting()` / `stop()` follow its `Lifecycle` state machine
  (`idle → starting → running → quiescing → stopping → stopped`, guarded by `lifecycle_mutex_`): repeated calls are
  logged no-ops, `stop()` waits for a `start()` still in flight so no thread outlives it, and a stopped channel is not
  restartable (TDLib needs a fresh client) — build a new one. A `start()` that throws tears down what it opened — the
  subscriptions, the prompt thread, the receive loop that closes TDLib within its budgets — returns to `idle` and
  rethrows, so idle means nothing runs and the next `stop()` joins at once; the proxy link and the database key are read
  before the client exists, so a start that cannot go through them owns no client. `stop_accepting()` is the composition
  root's first shutdown step (inbound traffic ends, commands go on, terminal failures are no longer reported); `stop()`
  is its last, after the root drained the bus — the channel never drains itself. Its first line marks the shutdown as
  voluntary (`shutdown_requested_`), before it waits for a `start()` in flight: a TDLib `authorizationStateClosed` that
  arrives from then on is the consequence of the stop, so no terminal event is reported and a SIGTERM shutdown exits
  zero. Never hold `lifecycle_mutex_` across a `co_await`.
- **The console is never read from the receive thread.** `WaitCode` / `WaitPassword` only call
  `TgChannel::request_prompt()` (`src/channel/tg_channel_auth.cpp`), which hands the request — and a seam, a
  `std::function` deciding what a value sends and what a missing one means — to `PromptThread`
  (`src/auth/prompt_thread.hpp`); that one thread calls the injected `auth_input_fn` (console provider in production,
  fake in tests; both return a `platform::SecretString`), runs the seam off the receive thread, and hands the answer
  over in that container — the prompt thread owns it until the seam returns, and it wipes its bytes as it is destroyed.
  A provider receives the thread's `std::stop_token` and must return promptly once stop is requested — `stop()` joins
  the prompt thread and is expected to stay bounded.
- A handler's exception goes to `EventBusConfig::on_error`, never to the publisher.
- A publisher's exception is the publisher's own: `publish` throws when the transport cannot carry the event
  (`InProcessBus`: `std::logic_error` for two event types sharing an id). The channel's receive thread is therefore its
  own exception boundary — an iteration that throws is logged at `Error` with `bus_publish_fail`, the request and object
  ids and the streak `n/telegram.receive_failure_limit`; a response handled cleanly starts the streak over, and the
  limit in a row is a terminal `ChannelErrorEvent` like any other. `shutdown_step()` runs outside that boundary and has
  one of its own: it is `noexcept`, a step that throws is logged at `Error` and ends the loop, and `stop()` joins it —
  an exception leaving the thread would have ended the process instead. The prompt thread wraps its seam the same way: a
  throw there is logged and the thread takes the next prompt.

## A future network transport

`InProcessBus` hands every subscriber a reference to the published object and never serialises, so no event needs a
codec today. When a transport splits the domains across processes, specialise `aw::tobus::EventTraits<T>` next to the
event in `core` (`name = "smlq_sfw.<area>.<Event>"` plus `serialize` / `deserialize`, or `JsonEventTraits<T>`), add
`aw::aw_tobus` to `core`'s `DEPS` at that point, and give every event type a distinct name — `EventTypeId` is the FNV-1a
hash of that name and only detects clashes within one process.
