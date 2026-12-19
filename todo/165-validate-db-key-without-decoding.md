# 165 — core: stop decoding tdlib_db_key inside validate_config

**Status: decided, not implemented.**

## Why

The convention is that a plain `std::string` holding a secret is wiped by its owner, and validation is the one owner
that cannot: `core` links no `platform`, so it has no wipe. `validate_telegram` decodes the session key to its raw
bytes only to check its shape and drops the temporary unwiped — once in `parse_document`, again in
`app::load_config`, and once more on every reload in the watcher thread. The one decode that is kept is handled
properly: the channel moves the bytes into a `SecretString` and wipes the hex. Whether heap residue matters is the
threat model DEBT.md already parks; this copy need not exist, because validation needs the shape, not the bytes.

- `lib/core/src/config/telegram.cpp:206-208` — `validate_telegram` calls `parse_tdlib_db_key(cfg.tdlib_db_key)`;
  `:144-160` — the decoder builds the raw key as a `std::string` and returns it.
- `lib/core/src/config/config.cpp:191-193` — the comment and marker that record the DOM's and the file text's unwiped
  copies; `core` cannot wipe.
- `lib/core/src/config/config.cpp:114-116`, `app/src/config_loader.cpp:59`, `app/src/config_reload.cpp:207` — the three
  places `validate_config` runs.
- `lib/domains/channel_tg/src/channel/tg_channel_loop.cpp:69-75` — the kept decode: the bytes move into
  `platform::SecretString` and the hex is wiped.
- `lib/core/include/core/config/telegram.hpp:82-85` — the decoder's declaration, reached by the fuzz target through
  `core/config.hpp` (`lib/core/tests/fuzz/telegram_text_fuzz.cpp:18`).
- `lib/core/tests/config_test.cpp:324-360` — the tests pin the rule, not the copy.

## Acceptance Criteria

1. `is_tdlib_db_key_hex(std::string_view)` sits beside `parse_tdlib_db_key` in
   `lib/core/include/core/config/telegram.hpp` and `telegram.cpp`: even length, every pair two hex digits through
   `std::from_chars`, at least `2 * kMinTdlibDbKeyBytes` characters — the decoder's rule without building the bytes.
2. `validate_telegram` calls the predicate and keeps its messages; `parse_tdlib_db_key` stays the one decode, called
   once in `TgChannel::open`, and still returns the bytes for the channel's `SecretString`.
3. `lib/core/tests/config_test.cpp:341-360` is unchanged and green: the same malformed keys are refused with the same
   messages and the floor case still passes. A new case feeds the predicate every sample the decoder cases use — the
   four malformed keys, the floor, the 16-byte and the upper-case keys — and asserts the two agree, the decoder being
   the oracle.
4. `core_telegram_text_fuzz` (`lib/core/tests/fuzz/telegram_text_fuzz.cpp`) drives the predicate beside the decoder,
   and its row in `docs/FUZZING.md` names it.
5. `docs/CONFIGURATION.md § Security rules` says validation checks the key's shape only, so "validated once at
   startup and then wiped by each owner that holds a copy" is true of every copy `core` makes.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make fuzz` (Linux only) — the diff touches a
   parser `core_telegram_text_fuzz` drives, the header it includes and the target itself.
7. One commit: `hardening(core): stop decoding tdlib_db_key inside validate_config`, deleting this task file.

## Files

1. `lib/core/include/core/config/telegram.hpp`, `lib/core/src/config/telegram.cpp`.
2. `lib/core/tests/config_test.cpp`, `lib/core/tests/fuzz/telegram_text_fuzz.cpp`.
3. `docs/FUZZING.md`, `docs/CONFIGURATION.md`.

## Dependencies

- None. 169 adds `TcpEndpoint::parse` to the same `core_telegram_text_fuzz` row of `docs/FUZZING.md`: independent, one
  rebases on the other. 163 edits the same `config_test.cpp` and the same `tdlib_db_key` row of
  `docs/CONFIGURATION.md`: independent.
- The DEBT marker `config.cpp:193` is not paid — the DOM and the file text are still unwiped. Unrelated to #8/#10;
  nothing under ai-warevo/.github.

## Out of scope

- Wiping the DOM's and the file text's copies (the `config.cpp:193` marker) and `mlock` / core-dump suppression (the
  `tg_channel_auth.cpp:264` marker): both stay.
- The one decode the channel keeps (`tg_channel_loop.cpp:69-75`): unchanged.
- The rule itself — hex, even length, at least 16 bytes — and its messages: unchanged; no setting is added.
- 163's production placeholder: a different change.
