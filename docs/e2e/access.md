# Access scenarios

Who may talk to the bot: the allowlist `Roster` builds from Telegram, how it follows Telegram's own answers, the
owner's management confirmations, and how a login is refused. Eight cases drive the configured graph against the fake
`ITdClient`, one drives the turn pipeline over the production tools and gate with a fake management half and a temp
database, and one is a live login an operator runs by eye. `[auto-e2e]` cases never reach the network, never sleep, and
advance the injected steady clock instead.

**Sources:** [DOMAIN_RULES § Access — who may interact](../DOMAIN_RULES.md#access--who-may-interact),
[§ Chat — which inbound messages are answered](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered),
[§ How to read an entry](../DOMAIN_RULES.md#how-to-read-an-entry),
[EVENT_FLOW § 1. The channel receives and filters](../EVENT_FLOW.md#1-the-channel-receives-and-filters),
[DEPLOYMENT § First-time login](../DEPLOYMENT.md#first-time-login),
[§ Session at rest](../DEPLOYMENT.md#session-at-rest),
[RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint), [§ Exit codes](../RUNTIME.md#exit-codes),
[CONFIGURATION § Keys](../CONFIGURATION.md#keys), [E2E_SCENARIOS § The assertion surfaces](../E2E_SCENARIOS.md#the-assertion-surfaces).

Every case shares the ids: the account's own id from `getMe` is `900`, the husband's `telegram.husband_user_id` is
`1000` unless the case says otherwise, contacts are `301`/`302`, a stranger is `999`, private chats are `403`/`404` (the same ids [Inbound filter](inbound-filter.md) uses). Every `+=` below is the delta over that case's Action; a `==` is an absolute.
Each Setup names the `updateNewChat` and `updateUser` the fake client sent, because a chat or sender TDLib has not
named is dropped before admission is ever read (`RULE-CHAT-03/04`).

### E2E-ACCESS-01 — The husband is admitted from construction, before any getContacts answer
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-01](../DOMAIN_RULES.md#access--who-may-interact)
- **Setup:** graph run on `app/config.base.json` with `logging.level=TRACE`, `telegram.husband_user_id=1000`; fresh temp DB; fake `ITdClient`: `getMe` answers `900`, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names `1000` and `301` `userTypeRegular` with no `is_contact` and no `getContacts` answer yet — the `getContacts` request the channel sends is left unanswered, so the allowlist is still empty; `authorizationStateReady` reported after `unix_time=1700000000`, so nothing injected here is backlog.
- **Action:** the fake client injects one text message into chat `403` from the husband `1000` (`message_id` `1201`, `date_` `1700000000`) and one from `301` (`message_id` `1202`, same date), while `getContacts` is still unanswered.
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 1`, `tg_messages_received_total{status="filtered"} += 1`
  - db: one row in `conversation_messages` for `chat_id=403` and `message_id=1201`, and no row for `message_id=1202`
  - log: no line matching `filter drop — sender not allowed chat={chat} sender={sender} contacts_loaded={loaded}` with `{sender}` = `1000`
  - log: exactly one `Debug` line matching `filter drop — sender not allowed chat={chat} sender={sender} contacts_loaded={loaded}` with `{chat}` = `403` and `{sender}` = `301`
  - reply: no outbound `SendMessageCommand` answering `1202`

### E2E-ACCESS-02 — husband_user_id = 0 pins nobody
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-02](../DOMAIN_RULES.md#access--who-may-interact), [§ How to read an entry](../DOMAIN_RULES.md#how-to-read-an-entry)
- **Setup:** graph run: the roster is built with `telegram.husband_user_id=0` (a value `load_config` cannot carry, since `telegram.husband_user_id` is required and positive — see Notes); `logging.level=TRACE`; fresh temp DB; fake `ITdClient`: `getMe` answers `900`, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names `0` `userTypeRegular`, `getContacts` answered with nobody.
- **Action:** the fake client injects one text message from sender `0` into chat `403` (`message_id` `1203`, `date_` `1700000000` after `unix_time=1700000000` and `authorizationStateReady`).
- **Assert:**
  - metrics: `tg_messages_received_total{status="filtered"} += 1`, `tg_messages_received_total{status="accepted"} += 0`
  - log: exactly one `Debug` line matching `filter drop — sender not allowed chat={chat} sender={sender} contacts_loaded={loaded}` with `{chat}` = `403` and `{sender}` = `0`
  - db: no row in `conversation_messages` for `chat_id=403` and `message_id=1203`
  - reply: no outbound `SendMessageCommand`

### E2E-ACCESS-03 — Default deny, and the drop line it writes
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-03](../DOMAIN_RULES.md#access--who-may-interact), [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** graph run on `app/config.base.json` with `logging.level=TRACE`, `telegram.husband_user_id=1000`; fresh temp DB; fake `ITdClient`: `getMe` answers `900`, `getContacts` answered with `301` only, `updateNewChat` names chat `404` `chatTypePrivate`, `updateUser` names `999` `userTypeRegular` with no `is_contact` — so `999` is in no `getContacts` answer and is not a contact; `authorizationStateReady` after `unix_time=1700000000`.
- **Action:** the fake client injects one text message from the stranger `999` into chat `404` (`message_id` `1204`, `date_` `1700000000`).
- **Assert:**
  - log: exactly one drop line, at `Debug`, matching `filter drop — sender not allowed chat={chat} sender={sender} contacts_loaded={loaded}` with `{chat}` = `404` and `{sender}` = `999`
  - metrics: `tg_messages_received_total{status="filtered"} += 1`, `tg_messages_received_total{status="accepted"} += 0`
  - db: no row in `conversation_messages` for `chat_id=404` and `message_id=1204`
  - reply: no outbound `SendMessageCommand`
  - action: the fake client's request log holds no `setChatTyping` for chat `404`

### E2E-ACCESS-04 — A getContacts answer rebuilds the allowlist from scratch
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-04](../DOMAIN_RULES.md#access--who-may-interact)
- **Setup:** graph run on `app/config.base.json` with `logging.level=TRACE`, `telegram.husband_user_id=1000`; fresh temp DB; the first authorisation has `getContacts` answered with `301` and `302`, and `updateNewChat` names chat `403` `chatTypePrivate` while `updateUser` names `301`, `302` and `1000` `userTypeRegular`; the runner then reports a second `authorizationStateReady` (after `unix_time=1700000000`) and the second `getContacts` answer names `301` alone, with no `updateUser` touching `302`.
- **Action:** after the second answer the fake client injects one text message into chat `403` each from `301` (`message_id` `1205`), the previously admitted `302` (`message_id` `1206`) and the husband `1000` (`message_id` `1207`), all with `date_` `1700000000`.
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 2`, `tg_messages_received_total{status="filtered"} += 1`
  - log: exactly one `Debug` line matching `filter drop — sender not allowed chat={chat} sender={sender} contacts_loaded={loaded}` with `{sender}` = `302`
  - db: rows in `conversation_messages` for `message_id` `1205` and `1207` and none for `1206`
  - reply: no outbound `SendMessageCommand` carrying an answer to `1206`

### E2E-ACCESS-05 — The allowlist follows updateUser, and the husband is pinned
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-05](../DOMAIN_RULES.md#access--who-may-interact)
- **Setup:** graph run on `app/config.base.json` with `logging.level=TRACE`, `telegram.husband_user_id=1000`; fresh temp DB; fake `ITdClient`: `getMe` answers `900`, `getContacts` answered with `302` only, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names `1000`, `301` and `302` `userTypeRegular`; `authorizationStateReady` after `unix_time=1700000000`.
- **Action:** the fake client sends `updateUser` with `is_contact = true` for `301`, then `updateUser` with `is_contact = false` for the admitted `302`, then `updateUser` with `is_contact = false` for the husband `1000`; it then injects one text message into chat `403` from each of `301` (`message_id` `1208`), `302` (`1209`) and `1000` (`1210`), all `date_` `1700000000`.
- **Assert:**
  - log: exactly one `Debug` line matching `contact added user={u} allowlist_size={n}` with `{u}` = `301`
  - log: exactly one `Debug` line beginning `contact removed` and naming `302` (the doc elides that line's tail — see Notes)
  - log: no line beginning `contact removed` naming `1000`
  - metrics: `tg_messages_received_total{status="accepted"} += 2`, `tg_messages_received_total{status="filtered"} += 1`
  - db: rows in `conversation_messages` for `message_id` `1208` and `1210` and none for `1209`

### E2E-ACCESS-06 — A failed getContacts leaves the filter closed and is retried on the injected clock
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-06](../DOMAIN_RULES.md#access--who-may-interact), [§ How to read an entry](../DOMAIN_RULES.md#how-to-read-an-entry)
- **Setup:** graph run on `app/config.base.json` with `logging.level=TRACE`, `telegram.husband_user_id=1000`; fresh temp DB; fake `ITdClient`: `getMe` answers `900`, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names `301` `userTypeRegular` and never marks it `is_contact`, and every `getContacts` request is answered with an error; `authorizationStateReady` after `unix_time=1700000000`; the runner advances the injected steady clock and never sleeps.
- **Action:** the fake client injects one text message into chat `403` from `301` (`message_id` `1211`, `date_` `1700000000`) and one from the husband `1000` (`message_id` `1212`, same date), and the runner then advances the injected steady clock by 2 s, then by 4 s, then by 8 s, 16 s, 32 s and 64 s in turn.
- **Assert:**
  - action: the fake client's request log holds six `getContacts` requests after the first, at gaps of 2 s, 4 s, 8 s, 16 s, 32 s and 60 s on the injected clock — never wider than 60 s
  - metrics: `tg_messages_received_total{status="filtered"} += 1` for `301`, `tg_messages_received_total{status="accepted"} += 1` for `1000`
  - log: exactly one `Debug` line matching `filter drop — sender not allowed chat={chat} sender={sender} contacts_loaded={loaded}` with `{sender}` = `301`
  - db: one row in `conversation_messages` for `message_id` `1212` and none for `1211`

### E2E-ACCESS-07 — A rejected code or 2FA password is asked again, at most auth_max_attempts times
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-07](../DOMAIN_RULES.md#access--who-may-interact), [DEPLOYMENT § First-time login](../DEPLOYMENT.md#first-time-login)
- **Setup:** graph run on `app/config.base.json` with `telegram.auth_max_attempts=2` (default `3`); the fake `ITdClient` holds the session awaiting a login code and answers every code entry offered with a rejected code; the prompt source `request_prompt` is recorded, so every ask for a code or a 2FA password is counted; no `authorizationStateReady` is ever reported.
- **Action:** the recorded prompt source answers the code prompt with a rejected value every time it is asked, and the runner lets the channel run until it stops asking.
- **Assert:**
  - action: the prompt source is asked again after each rejected code and is asked at most `telegram.auth_max_attempts` times in a row — two, never a third
  - log: one line naming `channel_auth_fail` after the attempts are exhausted
  - action: no `authorizationStateReady` follows, so the session never becomes ready
  - metrics: `tg_messages_received_total{status="accepted"} += 0`

### E2E-ACCESS-08 — An expired code is terminal, not asked again
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-07](../DOMAIN_RULES.md#access--who-may-interact), [DEPLOYMENT § First-time login](../DEPLOYMENT.md#first-time-login)
- **Setup:** graph run on `app/config.base.json` with `telegram.auth_max_attempts=3` at its default; the fake `ITdClient` holds the session awaiting a login code and answers the first code entry with an expired code; the prompt source `request_prompt` is recorded; `telegram.phone` stays at its default empty, so the mode is QR.
- **Action:** the recorded prompt source offers one code, and the fake client answers it as expired.
- **Assert:**
  - action: the prompt source records exactly one ask for the code and no second, though `telegram.auth_max_attempts` would have allowed three
  - action: the session is terminal — no `authorizationStateReady` follows and no further prompt is asked
  - metrics: `tg_messages_received_total{status="accepted"} += 0`

### E2E-ACCESS-09 — First-time login on a real terminal: QR, phone code, 2FA
- **Tag:** [manual-live] · drive=telegram-live · source: [DEPLOYMENT § First-time login](../DEPLOYMENT.md#first-time-login), [§ Session at rest](../DEPLOYMENT.md#session-at-rest), [RULE-ACCESS-07](../DOMAIN_RULES.md#access--who-may-interact), [RUNTIME § Exit codes](../RUNTIME.md#exit-codes)
- **Auto-blocked:** the only seam is the terminal itself — `TgChannel::handle_auth_state` / `request_prompt` (tg_channel_auth.cpp) reads a QR scan, a phone code and a 2FA password from a real TTY against a real session directory, so neither the fake `ITdClient` of `drive=graph` nor a `drive=process` run against the WireMock double can supply one.
- **Setup:** a real account and `app/config.prod.json`; first run with `telegram.phone` at its default empty (QR), second run with `telegram.phone` in international form (code login, no runtime fallback to QR) on an account with 2FA enabled; `telegram.auth_max_attempts=3` at its default; `telegram.tdlib_db_path` on the `data` volume with `telegram.tdlib_db_key` unset, so TDLib uses its published default key and start-up warns that file permissions are the remaining protection; `metrics_bind` at its default `127.0.0.1:9090`, `telemetry_enabled` at its default `true`; the service stopped, so two TDLib instances never share the session directory.
- **Action:** the operator runs `make prod-login` and scans the QR in Telegram → Settings → Devices → Link Desktop Device; then repeats it with `telegram.phone` set, entering a wrong code `telegram.auth_max_attempts` times, then the right code, then a wrong 2FA password followed by the right one.
- **Assert:**
  - action: the terminal shows an in-process Unicode QR code and, beside it, the `tg://login?token=…` fallback line
  - action: with `telegram.phone` set Telegram sends a code to the account's apps or SMS and the bot prompts for it; a password prompt follows, read without echo
  - log: no record at any level contains the printed `tg://login?token=…` value or `telegram.phone`
  - action: a rejected code is asked again, never more than `telegram.auth_max_attempts` times in a row; an expired code is not retried
  - log: once the attempts are exhausted the run logs `channel_auth_fail` and names the restart remedy
  - exit: `2`
  - health: after the restart, `GET /health` reads `tg_health_authorized 1` and `tg_health_connected 1`, the latter only once TDLib reports `connectionStateReady`
  - action: the session directory under `telegram.tdlib_db_path` holds `td.binlog` and is owner-only — mode `0700` on POSIX, a protected owner-only DACL on Windows

### E2E-ACCESS-10 — every management tool runs only through the owner's confirmation rule
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-ACCESS-08](../DOMAIN_RULES.md#access--who-may-interact), [RULE-ACCESS-09](../DOMAIN_RULES.md#access--who-may-interact), [EVENT_FLOW § The owner command](../EVENT_FLOW.md#the-owner-command)
- **Setup:** the production tools factory over a fake channel management half whose every method hands its typed command to the real `ConfirmationGate` over a temp SQLite audit store; the production `TurnPipeline` over a scripted `ILLMClient` with `facts.enabled=false`; the model is offered one management tool at a time (its real catalog spec); the husband `telegram.husband_user_id=424242` owns chat `77`; the trace is a fresh turn id each turn.
- **Action:** for each of the twenty write tools, the model asks for it once; for the thirteen `requires_confirmation` tools the owner then answers `подтверждаю` in the same chat and the model re-proposes the same call; for the seven non-confirmed tools the first call is the only one.
- **Assert:**
  - action: a destructive or privileged proposal reaches its management method but runs no action, opens one `pending_confirmations` row bound to actor `424242`, chat `77` and that proposing call's key, and leaves `management_audit` empty
  - reply: the proposal publishes the fixed confirmation ask naming the tool and `подтверждаю`; no nonce appears in a reply, tool result or log
  - action: the owner's `подтверждаю` in chat `77` makes the next call carry the pipeline's `owner_confirmed` flag; the same operation runs once, consumes its nonce and writes one `management_audit` row under the proposing call's idempotency key
  - action: the seven non-confirmed tools run on the owner's one call, through the same gate and its owner check, with no pending row
  - db: after each tool's turn the store holds exactly the expected `management_audit` rows: none for a proposal, one `applied` row for an execution, keyed by the proposing call's key
  - trace: the turn journal holds one `tool_exec` step per executed tool call, names only, and one `confirm_interrupt` step for the proposal

## Notes

- Three quoted lines carry the doc's own ellipsis: `contact removed …`, `sender type not known yet … sender={u}` and
  `filter drop — sender is not a regular user … user_type={kind}`. A runner matches the quoted fragments byte-for-byte
  and the placeholder bindings the entry names, never a tail the catalog does not spell out.
- `telegram.husband_user_id=0` is the documented unset value but not a loadable one (`telegram.husband_user_id` is
  required and positive), so E2E-ACCESS-02 builds the graph's roster with it directly.
- RULE-ACCESS-02's other half — the husband tier of `RULE-RATE-01` is never selected while `husband_user_id = 0` — is a
  limiter signal whose wording belongs to the Rate rules, not to this page.
- RULE-ACCESS-04's "the husband back first" is the order inside `Roster`; the only end-to-end observable is that he is
  still admitted after a rebuild, which E2E-ACCESS-04 asserts.
- A login's exit `2` (RUNTIME § Exit codes, DEPLOYMENT § First-time login) has no `drive=graph` observable: a graph run
  has no process, so E2E-ACCESS-07 and -08 assert the refusal through the prompt count and `channel_auth_fail`.
