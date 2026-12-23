# Coding conventions

The code-level rules of `smlq_sfw`: how a line is written once the architecture says where it goes. The system design is in [ARCHITECTURE.md](ARCHITECTURE.md), and the business rules a change may not break are cataloged by `RULE-*` ID in [DOMAIN_RULES.md](DOMAIN_RULES.md).

## Logging

**Use `Trace/Debug/Info/Warn/Error/Critical` from `lib/infra/telemetry/include/telemetry/logger.hpp`.**
The struct-based API captures `std::source_location` automatically; calling it needs no macros or `using namespace`.

**Log aggressively.** Do not be afraid to log everything that could help diagnose state and reproduce a bug. A log line costs nanoseconds; debugging without context costs hours. When in doubt, log it.

**A log call never throws.** The arguments' formatters are user code, so `Log` catches everything: the record is dropped and the failure is reported on stderr (`logger: record dropped — formatting threw at file:line: …`), never through a sink. A log call is therefore safe in a destructor or a `noexcept` path.

```cpp
#include "telemetry/logger.hpp"

namespace tel = aw::smlq_sfw::telemetry;

tel::Trace("enter handle_update: update_id={} client_id={}", update_id, client_id);
tel::Debug("chat_id={} sender={} text='{}'", msg.chat_id, msg.sender_user_id, msg.text);
tel::Info("auth ready: self_user_id={}", self_user_id);
tel::Warn("flood-wait {}s on chat {}, pausing bucket", wait_sec, chat_id);
tel::Error("sendMessage failed trace_id={}: {}", trace_id, err.message);
tel::Critical("event bus drain timeout — initiating shutdown");
```

Log level policy:

| Level      | When to use |
|------------|-------------|
| `Trace`    | Every branch, loop iteration, coroutine suspension point, state machine step |
| `Debug`    | Key values: IDs, counts, intermediate results, resolved config |
| `Info`     | Lifecycle transitions: startup, auth ready, first message, shutdown |
| `Warn`     | Recoverable anomaly: rate-limit paused, config key missing with fallback, empty optional |
| `Error`    | One operation failed, process continues: TDLib call rejected, handler threw |
| `Critical` | Process cannot continue: bus/DB init failed, unrecoverable state |

**Default level in production: `Info`. Lower levels via `tel::Logger::SetLevel(tel::LogLevel::Debug)`.**

Do not use:

```cpp
std::cout << ...       // ❌
printf(...)            // ❌
fmt::print(...)        // ❌ for diagnostics
spdlog::info(...)      // ❌ bypasses our sink configuration
```

Log enough that a bug is reproducible from the log alone without attaching a debugger.

**Never log a secret at any level** — the log is persisted to the file and shipped, and `Trace` is one restart away: `tg://login?token=…` QR login links (whoever opens one first owns the session — it goes to the operator's terminal through the QR renderer or its stderr fallback only), login codes, 2FA passwords, `telegram.api_hash`, `telegram.phone`, `telegram.tdlib_db_key` (the session database key: the log may state its length and whether one is set), and the secret and credentials inside `telegram.proxy` (log a proxy as `server:port (kind)`). A rejected credential is logged by its kind and TDLib's error code, never by its value. A test that feeds a known secret asserts it is absent from every captured line (`LogCapture` in `channel_tg`'s tests).

## Secrets in memory

**A secret held in RAM is a `platform::SecretString`** (`lib/shared/platform/include/platform/secret_string.hpp`). It owns the bytes, is move-only — one owner, and no copy is made behind the code's back — and wipes its buffer on every move and on destruction, including the bytes a short value leaves in the source's own object. The value is read with `view()` at the handover; the copy the callee makes (TDLib's request) is the callee's own.

**A plain `std::string` that must hold a secret is wiped with `platform::wipe_string` by its owner** as soon as the value is no longer needed — the config's `api_hash`, `phone`, `proxy` and `tdlib_db_key`, and a buffer a parser returned. There is no copy that outlives the handover: a value is passed on, not duplicated so that a second object can hold it "for later". A raw byte buffer that held a secret is wiped with `platform::wipe_memory` when it dies.

**The barrier is the compiler's, not the reviewer's:** neither `SecretString` nor a type that wraps a secret carries an `fmt::formatter` or a conversion operator, so `fmt::format("{}", secret)` and a log call that names one are compile errors.

**Out of reach, and recorded as such:** TDLib keeps its own copy of what the bot hands it, the terminal driver owns the bytes the operator typed before the read returns, and a page may reach swap before the wipe runs. A wipe removes the copy this process owns, not the OS's; `mlock` and core-dump suppression are the upgrade if a memory dump enters the threat model.

## String formatting

**Always use `fmt::format` for string construction — and the logger formats with the same library** (`telemetry/logger.hpp` takes a `fmt::format_string`), so a type that appears in a log line and in a built string carries one specialisation, `fmt::formatter<T>`; never a `std::formatter` beside it.

```cpp
#include <fmt/core.h>

auto s   = fmt::format("trace_id={} chat={}", trace_id, chat_id);
auto hex = fmt::format("{:016x}", raw_value);  // zero-padded 16-char hex
```

Do not use:

```cpp
std::format(...)       // ❌
std::to_string(...)    // ❌ for anything logged or returned as a message
std::ostringstream     // ❌
```

`fmt::print` is allowed only for final user-facing CLI output (not log or diagnostic messages).

## Error handling

- Return `std::expected<T, core::Error>` from non-void functions that can fail.
- Use stable error codes from `core::ErrorCode`; never stringify an ad-hoc reason as the only record of failure.
- Log at `Error` or `Critical` before returning an error up the call chain.

How a failure crosses a module boundary — a bus command has no caller to return to, so the channel answers in its log with a stable `error_code` — is the error contract in [Event flow § The error contract](EVENT_FLOW.md#the-error-contract).

## Types and trace ids

- Name ids with the core aliases — `core::UserId`, `core::ChatId`, `core::MessageId`, `core::TraceId` — and never with a raw `int64_t` or `std::string` at a module boundary. They are aliases, not distinct types (`types.hpp`): a `ChatId` passed where a `MessageId` is expected compiles, so the compiler does not check argument order — the names are for the reader, and a signature that takes two ids of different kinds is where to look twice.
- A trace id is never built by hand. It comes from a source in `core/trace_id.hpp`: `make_random_trace_id_fn()` in production, `SequentialTraceIdSource` (or its `for_index(n)`) in tests. That is where the 16-lowercase-hex format is enforced; `core::is_trace_id` is the oracle a test checks a producer with.

## Metrics and health

Domains report through `core::ITelemetry` (injected `shared_ptr`; a plain `core::ITelemetry` is the no-op `app` passes when telemetry is disabled), never through prometheus types. Label values are enums (`ReceiveStatus`, `SendStatus`, `LlmStatus`, `BrainDropReason`), declared with their one spelling in `core/telemetry/labels.hpp`; the one configured label is a provider's `name`, bounded by its `[a-z0-9-]` rule, and never a chat/user id or free text. `telemetry::Telemetry` serves `/metrics`, `/health` and `/ready` on `metrics_bind` — liveness, health gauges and the readiness answer; the container health check requires both `tg_health_authorized 1` and `tg_health_connected 1`, because authorized alone is true for a session whose network is blocked. A new metric: add a method to `ITelemetry`, register its family in `telemetry/src/metrics.cpp`, report it from `telemetry/src/metrics_report.cpp`, document it in [RUNTIME.md](RUNTIME.md).

## Processes

Never start an external program through a shell (`std::system`, `popen`): build an argument vector and pass it to `platform::run_command`, and inject the launcher so tests use a fake and spawn nothing.

## Compile-time regexes

Available to any domain: `ctre::ctre` (compile-time regex, `#include <ctre.hpp>`). A malformed regex fails the build; note that ctre, unlike PCRE, rejects a bare `-` before `]` — write `\-` — and reads a `]` right after `[^` as an empty class, not as a literal — write `[^\]]`.

## JSON integers

A JSON integer that must fit int64 is read through `core::read_int64` (`core/json/read.hpp`), never `get<std::int64_t>()` behind `is_number_integer()`: nlohmann's predicate is true of an unsigned too, and the read wraps an unsigned above `INT64_MAX` to a negative. The reader answers an unsigned up to the maximum and a signed integer as their values, and empty for anything else, so the caller refuses where it would have acted on a number nobody wrote.

## Compiler-specific behaviour

- **`std::is_standard_layout_v` is false on MSVC Debug for any struct holding a standard container**, `std::string` included: the Debug STL keeps iterator-debug bookkeeping in a base class. `offsetof` on such a type is ill-formed. `core::events::HasTraceFirst<T>` therefore checks the `trace_id` member everywhere but its position only for a standard-layout type — on MSVC Debug a misplaced `trace_id` compiles, and the clang/gcc gates catch it. Do not write `offsetof` on a message type outside that concept.
- **`std::is_standard_layout_v` is true for the same types on MSVC Release** (the Debug-only iterator bookkeeping is the cause; the Release STL has no such base class — expected from the STL's design, not yet observed on a real `msvc-release` build). A check that passes in `msvc-release` therefore says nothing about `msvc-debug`; when a change is compiler-specific, build both.

## Comments

- **English only:** All comments, commit messages, and documentation must be in English.
- **Explain "Why", not "What":** Delete comments that narrate code (e.g., `// increment i`, `// null check`); keep only those explaining intent, business logic, non-obvious edge cases, or architectural constraints.
- **Prefer block comments:** Use `/* ... */` for multi-line or standalone comments; use `//` only for rare, ultra-short inline notes or tool directives (`// NOLINT`, `// clang-format off`).
- **No commented-out code:** a commented-out declaration is a contract the compiler does not check, and one that drifts from the design documents unnoticed. Planned API is described in the phase plans under `todo/` (each plan's Target Modules & Interfaces) and lands as compiling code with its first caller.
- **A `NOLINT` names an enabled check and states its reason:** clang-tidy ignores the text after `NOLINT(check)`, so `// NOLINTNEXTLINE(check) — why` keeps the marker one line (within 120 columns; a longer reason goes in a block comment above, `NOLINTBEGIN`/`NOLINTEND` fences a region). A marker for a check `.clang-tidy` disables is deleted, not kept as documentation: it suppresses nothing.
- **A `ponytail:` names the ceiling and the upgrade path:** a deliberate shortcut stays in the code as one line, `/* ponytail: <ceiling> — <upgrade path> */` — a sentence each side of the em dash, within 120 columns. The ceiling is what the short version cannot do, so a reader can judge whether it matters here; the upgrade path is how the full one would be written. `make debt-check` generates [DEBT.md](DEBT.md) from every marker under `app/` and `lib/` and fails the gate when the two disagree, so a new shortcut arrives with its row; paying the debt deletes the marker and regenerates the page in the same commit.
- **File role:** every `.hpp` and `.cpp` under `app/` and `lib/` opens with a `/** @file <basename> … */` block — one or two sentences on what the file decides and why, the first sentence its brief; a test file names the production behaviour its cases assert. It is written in the same commit as the file because `make docs` fails on a file that has none: the role belongs where the code is, not in a hand-kept list.
- **Doxygen headers:** Use `/** ... */` for public API, classes, or functions that need external documentation — in addition to the mandatory `@file` block above, never instead of it.

## Testing

- **Always test locally** before claiming it works: `make local-gate PRESET=<preset>` must end with `GATE PASSED` on the host's toolchain (`clang-22-libcxx-debug` on Linux, `msvc-debug` on Windows). CI is a gate, not a debugger.
- **A number in prose is a pinned number:** a doc sentence that states a compiled-in constant — a deadline, a retry delay, a token or character bound, a cache size — has a test asserting that constant against the literal and citing the sentence and section in the case's comment. `config_test.cpp` is the pattern for the config defaults in `config.base.json`, `llm_test.cpp` and the `channel_tg` unit tests for the compiled-in ones; the constant and the sentence change in one commit.
- **`.clang-tidy` enables every check and subtracts:** each `-check` line names what the check would flag in this repository and why that is not a defect; a check with nothing to flag is left on. A new exclusion is a reviewed line in that file with its evidence, never a default, and a finding in the code is fixed at its cause or carries a reasoned `NOLINT` (§ Comments). `HeaderFilterRegex` is anchored on `app/` and `lib/<layer>/`, never on the checkout's directory name, and a public header is analysed only through a translation unit that includes it.
- **No test hooks in production classes:** `TgChannel` is declared once in the private `src/channel/tg_channel_impl.hpp`, is named nowhere outside `src/`, and has no test interface. Tests build it with `make_channel` ([src/channel/tg_channel_factory.hpp](../lib/domains/channel_tg/src/channel/tg_channel_factory.hpp)), where every environment dependency (QR renderer, console input, TDLib client, steady and wall clock, trace-id source) is a constructor injection, and drive the real `start()`, receive loop and `stop()` through `testing::FakeTdClient` in `tests/testing.hpp`: queue an update, then `FakeTdClient::wait_idle()` and `bus->drain()` before asserting on sent requests, bus events or the recording telemetry. Test support lives under a domain's `tests/`, never under `include/`. Never add a setter, flag or second interface to a production class to make a test easier — add an injection or assert through a surface that already exists.
- **Test names are ASCII.** `catch_discover_tests()` turns every `TEST_CASE` name into a CTest test, and CTest hands the name back to the binary as a command-line argument; on Windows that trip goes through the ANSI code page, and a typographic dash or any other non-ASCII character arrives mangled, so the binary answers *No test cases matched* and the test fails without running. Prose elsewhere may use `—`; a test name uses `:` or `,`.
- **Every test case asserts something production code did:** a state it reached, a request it emitted, a record it logged. A case that is `SUCCEED()` or `REQUIRE(true)` alone, a struct copied and compared with itself, or a helper the test file defines and then tests against literals is not a test — delete it or turn it into one. A test file never carries a copy of production logic (a predicate that *checks* output, a regex or a table, is an oracle and is fine), and a dependency's behaviour (`tobus`, TDLib) is tested by the dependency, not here. A module with no behaviour is not in the tree ([MODULES § Directory structure](MODULES.md#directory-structure)): every module has a test binary, so the test count in `ctest` counts tests.
- **A case bounds what the product promises, never the machine:** the stop after a signal is bounded (`kRunBudget` in `app/tests/runtime_shutdown_test.cpp`); a start-up is not, because it depends on the sanitizer, the runner and the disk — the SIGTERM case in `app/tests/app_test.cpp` failed CI once with its graph not up a second after the run began. A case waits for the channel's `start()` for as long as the run lives (`while (!started.load() && result.wait_for(10ms) == timeout)`), and bounds what follows.
- **One file, one responsibility, at most 500 lines:** every C++ file under `lib/` and `app/` — production and tests alike, a source, a header, a template/inline unit or a module unit, whatever its extension — stays at or below 500 physical lines (blank lines and comments count) and carries one cohesive responsibility; a file that would cross the ceiling is split along that responsibility, not compressed to fit. Headers carry the same ceiling as sources, so logic cannot be moved into one to dodge the rule: `scripts/lines_check.py` holds the list of extensions and `make lines-check` (in the gate) fails on any file over it. An exception is a backlog task that records its rationale.

## Commit messages

- One task is one commit, with a [Conventional Commit](CONTRIBUTING.md#commit-conventions) message: the change, its tests, the doc updates and the deletion of the task file.
- `CHANGELOG.md` is generated and owned by the GitHub Actions release pipeline. It is never edited and no entry is added to it in a feature, fix, refactor, test or documentation commit. Change the release workflow or its inputs when the generated content needs to change; edit `CHANGELOG.md` only when explicitly changing the generator or when the user explicitly requests a generated-output update.
