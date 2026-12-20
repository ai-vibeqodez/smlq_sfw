# 189 — channel_tg: define as_result and shape_error once, in requests/

**Status: decided, not implemented.**

## Why

Three definitions of "the type TDLib promised" under `lib/domains/channel_tg/src` mean a fix to one — a stricter shape
check, a different error code — is made once and forgotten twice; the messages TU already shows it, being the copy that
was not switched to the shared header. Any new `queries/` translation unit must copy again, because the shared header
sits above it in the ladder.

- `as_result` and `shape_error` are defined three times with the same body: `management/answers.hpp:33-48` (the shared
  header), `management/channel_management_messages.cpp:23-37` (an anonymous-namespace copy) and
  `queries/channel_queries.cpp:41-61`.
- `answers.hpp:7-9` says the helpers "live here rather than three times over"; the four sibling TUs include it
  (`channel_management.cpp:6`, `channel_management_groups.cpp:6`, `channel_management_files.cpp:7`,
  `channel_management_moderation.cpp:6`), but `channel_management_messages.cpp:6` includes only `value_checks.hpp`.
- `queries/` is ladder position 6 and `management/` 7 (`docs/DOMAIN_BOUNDARIES.md:25-43`;
  `cmake/aw_smlq_sfw__check_src_ladder.cmake:35-42` fails an upward include), so the query's copy is forced; the one
  directory both may include is `requests/` (position 5), whose `RequestKind`, `request_name` and `request_error_code`
  (`requests/request_tracker.hpp:27,116,248`) every copy already uses.
- The two `shape_error` variants differ only in the code: `channel_queries.cpp:57-61` hard-codes `channel_query_fail`;
  `answers.hpp:44-47` uses `request_error_code(kind)`, which returns `channel_query_fail` for every kind a query sends
  (`request_tracker.hpp:266-277`).
- The shape check is hand-rolled 31 times, 10 of them the same "expect `ok`" block:
  `channel_management.cpp:145-152,159-165,200-207`, `channel_management_groups.cpp:58-64`,
  `channel_management_messages.cpp:49-53,69-73`, `channel_management_moderation.cpp:100-103`.

## Acceptance Criteria

1. New `requests/answer_shape.hpp` — `as_result`, `shape_error` (through `request_error_code(kind)`) and
   `expect_shape<Result>(const td_api::Object&, RequestKind, const core::TraceId&)`, plus `expected_ok` for the ten
   `ok` sites; it includes only `request_tracker.hpp`.
2. `management/answers.hpp` keeps what is management's own — the `read_failed` log line (`:53-57`) — and includes
   `answer_shape.hpp`; the copies in `channel_management_messages.cpp:23-37` and `channel_queries.cpp:41-61` are
   deleted. `TgChannel::expect` (`channel/tg_channel_responses.cpp:193-202`) calls `as_result` and keeps its log-only
   contract.
3. `grep -rn 'as_result(const td_api::Object' lib/domains/channel_tg/src` finds one definition;
   `grep -rn 'as_result<td_api::ok>(' lib/domains/channel_tg/src` finds only the shared helper (today 10 sites).
4. The `channel_tg_src_ladder` target passes: `requests/` is below both `queries/` and `management/`.
5. No behaviour change: for every kind a query sends, `request_error_code` is `channel_query_fail`, the code the deleted
   variant hard-coded. New cases in the channel's test binary assert, per path, that a query's and a management write's
   wrong-type answer is refused with the request's name in the line and the documented code — no test covers those two
   paths today; `tests/test_outbound_voice.cpp:286` (which goes through `TgChannel::expect`) keeps passing.
6. `docs/DOMAIN_BOUNDARIES.md` § Inside a domain names `requests/` as the home of the answer shape (one sentence).
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. One commit: `refactor(channel_tg): define as_result and shape_error once, in requests/`, deleting this task file.

## Files

1. `lib/domains/channel_tg/src/requests/answer_shape.hpp` (new).
2. Under `lib/domains/channel_tg/src/`: `management/answers.hpp`, `channel_management.cpp`,
   `channel_management_groups.cpp`, `channel_management_files.cpp`, `channel_management_messages.cpp`,
   `channel_management_moderation.cpp`, `queries/channel_queries.cpp`, `channel/tg_channel_responses.cpp`.
3. `lib/domains/channel_tg/tests/`: the two new wrong-type cases.
4. `docs/DOMAIN_BOUNDARIES.md`.

## Dependencies

- Independent in order. 160 edits `tg_channel_responses.cpp` too (the send-outcome count) and the outbound tests,
  `test_outbound_voice.cpp` among them: any order, rebase whichever lands second. 181 edits `tg_channel_auth.cpp` only.
- No `ponytail:` marker moves; no relation to #8/#10.

## Out of scope

- `TgChannel::expect`'s log-only contract: a fire-and-forget answer has no caller to return an `Error` to.
- Any change to a query's or a write's error code, log text or `RequestKind` vocabulary.
- The ladder itself: no directory is added or reordered (`docs/DOMAIN_BOUNDARIES.md:45-48`).
- `TgChannel`'s header at exactly 500 lines (`tg_channel_impl.hpp`): seen and not filed.
