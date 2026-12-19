# 185 — telemetry: define each metric once in a table instead of seven places

**Status: decided, not implemented.**

## Why

A metric is shotgun surgery: seven edits in two layers, three in files with at most 13 lines of headroom under the
500-line ceiling; `docs/CODING_CONVENTIONS.md:99` documents the cost as the procedure. The 39 hand-copied label arrays
are indexed by the enum's value (`metrics_report.cpp:210`) and nothing checks a list against its enum: a value added
to the enum but not to its array is a `std::out_of_range` from `.at()` at report time, not a compile error. Bare names
below are under `lib/infra/telemetry/src/` or `lib/core/include/core/`.

- `core::ITelemetry` has 91 `virtual void` methods, one per family (`telemetry/itelemetry.hpp:32-281`);
  `telemetry::Telemetry` re-declares every override (`lib/infra/telemetry/include/telemetry/metrics.hpp:90-180`) and
  defines 84 bodies in `metrics_report.cpp`, 71 of them one-line forwards (`:301-303`, `:237-239`).
- One labelled counter, seven spellings — `mcp_tool_rejected`: the enum and its name function
  (`mcp/mcp.hpp:45,144-154`), the virtual (`itelemetry.hpp:269`), the override (`metrics.hpp:176`), the handle
  (`metrics_impl.hpp:80`), a second hand-typed list of the same values (`metrics_labels.hpp`), the `BuildCounter` loop
  (`metrics_mcp.cpp:56-62`) and the report (`metrics_report.cpp:376-378`).
- `metrics_labels.hpp` holds 39 such arrays (442 lines); `metrics.cpp` is 497 lines, already split into eight
  `metrics_<area>.cpp` satellites "by the 500-line ceiling" (`metrics_impl.hpp:3-5`, `metrics.hpp:188-208`);
  `labels.hpp` is 488 lines after two splits (`labels_provider.hpp`, `labels_recall.hpp`).
- `MoodProposal` and `AttitudeProposal` are the same five enumerators with two identical name functions
  (`labels.hpp:67,78,358-372,392-406`).

## Acceptance Criteria

1. One `constexpr` table in `core/telemetry/metric_table.hpp` — `enum class MetricId` plus `{name, help, kind, label
   names, buckets}` per row — is the single spelling of every family: the 39 `kXStatuses` arrays, the `metrics_impl.hpp`
   handles, the 92 `prometheus::Build*()` sites and the 71 one-line report bodies go; `Telemetry` registers in one loop.
2. The 91 typed calls stay the call-site API (of the 60 files including `itelemetry.hpp`, only criterion 7's three
   test doubles change) and become non-virtual inline forwarders over five `ITelemetry` primitives: `inc`, `add`, `set`,
   `observe` and one string-label variant for the three `Family<>` cases (provider name, profile version).
3. `MoodProposal` and `AttitudeProposal` merge into one `ProposalOutcome`; the two metric families keep their names.
4. No behaviour change: every metric name, help string, label name, label order and bucket is byte-identical — the
   eight test files under `lib/infra/telemetry/tests/` that call `render()` pass unchanged, and a new case pins a
   two-label family (e.g. `mcp_servers_total`) against its literal text. Any diff in `render()` fails this task.
5. `make lines-check` shows `metrics.cpp`, `labels.hpp` and `metrics_labels.hpp`'s successor each under 400 lines; the
   eight `metrics_<area>.cpp` files go or shrink to the non-trivial bodies — `management_op`'s split
   (`metrics_report.cpp:152-163`), `set_mood`'s bands (`:317-326`), `message_received`'s stamp (`:29-32`),
   `config_watch_change` (`:289-295`), `chat_active`.
6. A new test enumerates `MetricId` and asserts every id has a row and every label enum's value count equals its row's
   label count — the check missing today.
7. The three test doubles deriving from `ITelemetry` (`lib/infra/llm/tests/provider_test.cpp:36`,
   `provider_caps_test.cpp:38`, `lib/infra/speech/tests/wyoming_fake.hpp:122`) move to the primitives; their cases
   pass unchanged.
8. `docs/CODING_CONVENTIONS.md:99` and `docs/MODULES.md` state the one-table procedure; `docs/RUNTIME.md` is unchanged.
9. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only — the handles
   become table-indexed on a path several threads call); `make test PRESET=gcc-15-debug`, and on Windows
   `make test PRESET=msvc-debug` (a `core` header every preset compiles; the table and forwarders are template-heavy).
10. Two commits, the gate green after each: the table, the loop-driven registration and the merged `ProposalOutcome`
    first, the 91 virtuals still in place (`refactor(telemetry): define each metric once in a table instead of seven
    places`); then the primitives, the forwarders and the three test doubles, which deletes this task file.

## Files

1. `lib/core/include/core/telemetry/`: `itelemetry.hpp`, `labels.hpp` (twin enums merge), the new `metric_table.hpp`.
2. `lib/infra/telemetry/`: `include/telemetry/metrics.hpp`; `src/metrics.cpp`, `metrics_impl.hpp`, `metrics_labels.hpp`,
   `metrics_report.cpp` and the eight `metrics_<area>.cpp` satellites.
3. The three test doubles and `lib/infra/telemetry/tests/` (the completeness and two-label cases).
4. `docs/CODING_CONVENTIONS.md`, `docs/MODULES.md`.

## Dependencies

- After 160, whose new outcome of `tg_messages_sent_total` lands first so the table records it once, and preferably
  after 161, which shifts the `config_reload_total` outcome a reload reports without editing a metric file. 164 is the
  logger's file mode: independent. No `ponytail:` marker moves; no relation to #8/#10.

## Out of scope

- Any metric added, renamed, retagged or re-bucketed; `docs/RUNTIME.md`; the `/health` and `/ready` pages and
  `HealthState` (`metrics.cpp:29-69`); the logger (164's); a re-enabled `.clang-tidy` check.
- Splitting `ITelemetry` per domain, renaming a call or merging the twin tails' bodies
  (`turn_pipeline_tails.cpp:240-344`): the 91 typed calls stay and only their shared outcome enum merges.
