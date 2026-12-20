# 163 — app: ship a tdlib_db_key placeholder in config.prod.json.example

**Status: decided, not implemented.**

## Why

The session directory is the one credential that outlives the login, and the production template ships it
unprotected: `tdlib_db_key` is empty, TDLib then encrypts with a key published in its source, and the start only
warns. The bot runs, and a stolen `data` volume is the account. TDLib never re-keys a session, so the cheap moment to
set the key is the first start — exactly the moment the template skips. It is the documented first step of `make prod`;
its test only requires it to fail on its placeholders, and an empty key is not one of them.

- `app/config.prod.json.example:11` — `"tdlib_db_key": ""` beside `"api_hash": "YOUR_API_HASH"` and
  `"husband_user_id": 0`.
- `lib/domains/channel_tg/src/channel/tg_channel_loop.cpp:64-68` — an empty key is one `Warn`: the session is
  "protected by the file mode alone, since TDLib then encrypts with a key published in its source".
- `docs/DEPLOYMENT.md:157` — "Anyone who can read it can use the account without a code or 2FA"; `:162` — TDLib never
  re-keys a session; `docs/LOCAL.md:20` — the default key leaves the directory readable by whoever gets it.
- `docs/DEPLOYMENT.md:57` — `cp app/config.prod.json.example app/config.prod.json` is step one of `make prod`;
  `.github/workflows/on_wfd__release.yml:229-231` repeats it in the generated release notes.
- `lib/core/tests/config_test.cpp:363-378` — every example must fail on its placeholder credential, so an empty key
  passes the suite.
- `lib/core/src/config/telegram.cpp:186-208` — validation stops at the first failed rule: `api_id`, the hash, the
  phone, `husband_user_id`, and only then the key.

## Acceptance Criteria

1. `app/config.prod.json.example` carries `"tdlib_db_key": "GENERATE_WITH_openssl_rand_hex_32"` — not hex, so
   `validate_telegram` refuses it by name and the start cannot proceed until the operator replaces it, as with
   `YOUR_API_HASH`. The five local templates and `app/config.base.json` stay empty
   (`lib/core/tests/config_test.cpp:83`): a development session keeps the default key and its `Warn`.
2. `lib/core/tests/config_test.cpp` (the example case, `:363-378`): the prod example still fails first on
   `telegram.api_id`, and a scratch copy of it with `telegram.api_id`, `api_hash` and `husband_user_id` filled fails
   on `telegram.tdlib_db_key` alone — the message names the setting and contains neither the placeholder nor a key
   value.
3. `docs/DEPLOYMENT.md § Session at rest` and the `make prod` block show `openssl rand -hex 32` as part of the first
   login, and say that an existing session directory keeps the key it was created with — a different value fails the
   start with exit `2`. The `tdlib_db_key` row of `docs/CONFIGURATION.md` says the production template requires one.
4. `docs/e2e/access.md` E2E-ACCESS-09 (first-time login, `[manual-live]`) states in its Setup that the production
   template's key is an `openssl rand -hex 32` value; the local scenarios keep the unset key.
5. The Getting Started text of the generated release notes (`.github/workflows/on_wfd__release.yml`,
   `release_notes_footer`) names `telegram.tdlib_db_key` beside the api credentials — that text block only, no other
   workflow change.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`. No extra check applies: the diff touches no build
   file, no script and no fuzzed parser.
7. One commit: `hardening(app): ship a tdlib_db_key placeholder in config.prod.json.example`, deleting this task file.

## Files

1. `app/config.prod.json.example`.
2. `lib/core/tests/config_test.cpp`.
3. `docs/DEPLOYMENT.md`, `docs/CONFIGURATION.md`, `docs/e2e/access.md`.
4. `.github/workflows/on_wfd__release.yml` — the `release_notes_footer` text.

## Dependencies

- None. 165 edits the same `config_test.cpp` and the same `tdlib_db_key` row of `docs/CONFIGURATION.md`: independent,
  one rebases on the other — the refusal message this task's test asserts is the same before and after it.
- Unrelated to #8/#10; no DEBT.md marker; nothing under ai-warevo/.github — the workflow edited is this repository's
  own.

## Out of scope

- Refusing an empty key in code: the default and the local templates stay empty, and the start keeps its `Warn`.
- Re-keying or migrating an existing session: TDLib never does (`docs/DEPLOYMENT.md:162`); the doc names the rule.
- The `api_id` and `husband_user_id` placeholders: unchanged — the template already fails there first.
- The release workflow's jobs and inputs: only the notes text moves.
