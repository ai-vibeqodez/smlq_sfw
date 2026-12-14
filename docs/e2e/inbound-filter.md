# Inbound filter scenarios

Every reason a message is not answered, the drop line it writes and the count it moves. Each case is one
`drive=graph` run: the fake `ITdClient` injects the update, the injected steady clock stands in for time, and the
recording `ITelemetry` and the log capture hold the signals. Nothing here reaches Telegram or a model server.

**Sources:** [DOMAIN_RULES § Chat — which inbound messages are answered](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered),
[§ Access — who may interact](../DOMAIN_RULES.md#access--who-may-interact),
[§ How to read an entry](../DOMAIN_RULES.md#how-to-read-an-entry),
[EVENT_FLOW § 1. The channel receives and filters](../EVENT_FLOW.md#1-the-channel-receives-and-filters),
[RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint), [§ Exit codes](../RUNTIME.md#exit-codes),
[CONFIGURATION § Keys](../CONFIGURATION.md#keys),
[E2E_SCENARIOS § The assertion surfaces](../E2E_SCENARIOS.md#the-assertion-surfaces).

The shared ids: own id from `getMe` `900`, husband `telegram.husband_user_id=1000`, admitted contact `301`, bot sender
`410`, sender nobody named `412`; chats `401` (a group), `402` (never named by `updateNewChat`), `403` and `404`
(`chatTypePrivate`). Except where a case says otherwise, its Setup reports `unix_time=1700000000` then
`authorizationStateReady` and injects every message with `date_` `1700000000`, so no drop below is the backlog's doing,
and sets `logging.level=TRACE` so the `Debug` and `Trace` drop lines are captured (the default is `INFO`). Every `+=` in
an `Assert` line is the delta over that case's Action; a `==` is its absolute value.

### E2E-CHAT-01 — Our own words are never inbound traffic: outgoing, and self-sent from another session
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-01, RULE-CHAT-02, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `getContacts` answered with `301`, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names `301` `userTypeRegular` with `is_contact = true` and the account's own id `900` `userTypeRegular`.
- **Action:** the fake client injects into chat `403` one message with `is_outgoing` set (`message_id` `1301`, `date_` `1700000000`) and one with `is_outgoing` clear whose sender is the account's own id `900` (`message_id` `1302`, same date).
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 0`, `tg_messages_received_total{status="filtered"} += 1` — only the self-sent one is counted, because an outgoing message is not inbound traffic at all
  - log: exactly one `Trace` drop line for `message_id` `1301`, and exactly one drop line for `message_id` `1302`
  - db: no row in `conversation_messages` for `chat_id=403` and `message_id` `1301`, nor for `1302`
  - reply: no outbound `SendMessageCommand`

### E2E-CHAT-02 — Chat and sender kinds come from TDLib, never from the id
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-03, RULE-CHAT-04, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `getContacts` answered with `301`, `410`, `412` and `1000`, so every sender below is admitted and the drop that fires is the kind check; `updateNewChat` names `401` a group (not `chatTypePrivate`), `403` and `404` `chatTypePrivate`, and says nothing about `402`; `updateUser` names `301` `userTypeRegular` with `is_contact = true`, `410` a bot, the husband `1000` a deleted account, and never names `412`.
- **Action:** the fake client injects `message_id` `1311` from `301` into the group chat `401`, `1312` from `301` into the unnamed chat `402`, `1313` from the unnamed sender `412` into `403`, `1314` from the bot `410` into `403` and `1315` from the deleted husband `1000` into `404`; it then sends `updateNewChat` naming `402` `chatTypePrivate` and re-injects `1312`; every message carries `date_` `1700000000`.
- **Assert:**
  - log: exactly one `Debug` line matching `filter drop — not a private chat chat={c} msg={m} chat_type={kind}` with `{c}` = `401` and `{m}` = `1311`, `{kind}` the kind `updateNewChat` gave `401`
  - log: exactly one `Debug` line containing `sender type not known yet` and `sender={u}` with `{u}` = `412`
  - log: exactly two `Debug` lines containing `filter drop — sender is not a regular user` and `user_type={kind}`, for `1314` and `1315`
  - metrics: `tg_messages_received_total{status="filtered"} += 5`, `tg_messages_received_total{status="accepted"} += 1`
  - db: one row in `conversation_messages` for `message_id` `1312` and none for `1311`, `1313`, `1314` or `1315` — the cache is written at the publish, so the dropped `1312` was never a duplicate of itself

### E2E-CHAT-03 — A sender that is not a user at all
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-05, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `updateNewChat` names chat `403` `chatTypePrivate`, `getContacts` answered with `301`, `updateUser` names `301` `userTypeRegular` with `is_contact = true`; a channel's own sender `700` appears only as `messageSenderChat`.
- **Action:** the fake client injects into chat `403` one message whose sender is `messageSenderChat` `700` (`message_id` `1321`, text content, `date_` `1700000000`).
- **Assert:**
  - log: exactly one `Debug` line `filter drop — non-user sender`, for `message_id` `1321`
  - metrics: `tg_messages_received_total{status="filtered"} += 1`, `tg_messages_received_total{status="accepted"} += 0`
  - db: no row in `conversation_messages` for `chat_id=403` and `message_id` `1321`
  - reply: no outbound `SendMessageCommand`

### E2E-CHAT-04 — Only messageText and an admitted image are answered; what no phase reads is non-text, by kind
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-06, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `getContacts` answered with nobody, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`; `media.vision_enabled` at its default `true`, so nothing below is refused for the feature being off; `media_received_total`'s series exist at zero before the first message.
- **Action:** the fake client injects into chat `403`, from `1000`, all with `date_` `1700000000` and none of them `messageText`: a video (`message_id` `1331`), a photo Telegram sent no file for (`1332`) and a service message (`1333`).
- **Assert:**
  - log: exactly three `Trace` lines `filter drop — non-text content`, one per `message_id`
  - metrics: `tg_messages_received_total{status="filtered"} += 3`, `tg_messages_received_total{status="accepted"} += 0`
  - metrics: `media_received_total{kind="video",status="dropped"} += 1` — a kind core names and no phase reads is counted by it
  - metrics: `media_received_total{kind="photo",status="dropped"} += 0` and `media_received_total{kind="unknown",status="dropped"} == 0` — a message with no file to read is not media
  - db: no row in `conversation_messages` for `1331`, `1332` or `1333`

### E2E-CHAT-05 — A text message with empty text is dropped with one Warn
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-07, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `updateNewChat` names chat `403` `chatTypePrivate`, `getContacts` answered with `301`, `updateUser` names `301` `userTypeRegular` with `is_contact = true`; `logging.level` left at its default `INFO`, since the line this case asserts is a `Warn`.
- **Action:** the fake client injects into chat `403` one `messageText` message from `301` whose text is empty (`message_id` `1341`, `date_` `1700000000`).
- **Assert:**
  - log: exactly one `Warn` line `dropped — empty text chat={c} msg={m}` with `{c}` = `403` and `{m}` = `1341`
  - metrics: `tg_messages_received_total{status="filtered"} += 1`, `tg_messages_received_total{status="accepted"} += 0`
  - db: no row in `conversation_messages` for `chat_id=403` and `message_id` `1341`
  - reply: no outbound `SendMessageCommand`
  - action: the fake client's request log holds no `setChatTyping` for chat `403`

### E2E-CHAT-06 — The backlog boundary is Telegram's clock: the boundary passes, a second before is dropped
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-08, RULE-CHAT-09, [EVENT_FLOW § 1. The channel receives and filters](../EVENT_FLOW.md#1-the-channel-receives-and-filters)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `updateNewChat` names chat `403` `chatTypePrivate`, `getContacts` answered with `301`, `updateUser` names `301` `userTypeRegular` with `is_contact = true`; at the start of the case the fake client has reported neither `unix_time` nor `authorizationStateReady`; the injected steady clock is not advanced, so no drop below is a duplicate.
- **Action:** the fake client injects one text message from `301` into chat `403` with `date_` `1700000000` and `message_id` `1351` before `authorizationStateReady`; it then reports `unix_time=1700000000`, reports `authorizationStateReady`, and injects `message_id` `1352` dated exactly `1700000000` and `message_id` `1353` dated `1699999999`.
- **Assert:**
  - log: exactly one drop line containing `backlog before the session was ready`, for `message_id` `1351`, and no such line after the boundary was cut
  - metrics: `tg_messages_received_total{status="accepted"} += 1` — only `1352`, dated at the boundary itself; `tg_messages_received_total{status="filtered"} += 2`
  - db: one row in `conversation_messages` for `chat_id=403` and `message_id` `1352`, none for `1351` or `1353`
  - reply: no outbound `SendMessageCommand` answering `1353`

### E2E-CHAT-07 — ready without a reported clock is terminal, and fails closed
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-08, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`; the fake client never reports `unix_time`, so no message could ever be dated against anything.
- **Action:** the fake client reports `authorizationStateReady` with no prior `unix_time`, then injects one text message from the husband `1000` into chat `403` (`message_id` `1361`, `date_` `1700000000`).
- **Assert:**
  - log: one line naming `channel_connection_fail`
  - metrics: `tg_messages_received_total{status="accepted"} += 0`
  - db: no row in `conversation_messages` for `chat_id=403` and `message_id` `1361`
  - reply: no outbound `SendMessageCommand`, and no further update is answered — the session is terminal, not retried

### E2E-CHAT-08 — A published pair is a duplicate for kSeenTtl, ten minutes on the injected clock
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-10, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `getContacts` answered with nobody, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`, so the pinned husband is the only sender; `telegram.husband_rate.burst=256` and `telegram.husband_rate.refill_per_sec=256` so no drop below is the limiter's; the injected steady clock starts at zero.
- **Action:** the fake client injects `message_id` `1371` from `1000` into chat `403` (`date_` `1700000000`), re-injects the identical pair after the runner advances the injected steady clock by 9 minutes, then re-injects it again after a further 3 minutes — 12 minutes past the publish, beyond `kSeenTtl`.
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 2`, `tg_messages_received_total{status="filtered"} += 1`
  - log: exactly one `Trace` drop line, for the re-injection inside the ten minutes, and none for the one past `kSeenTtl`
  - db: one row in `conversation_messages` for `chat_id=403` and `message_id` `1371`, deduplicated by `(chat_id, message_id)`

### E2E-CHAT-09 — The 128-entry cache evicts the oldest entry, never the smallest key
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-10, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; a graph run of its own on a fresh temp DB, so the cache starts empty: `getContacts` answered with nobody, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`; `telegram.husband_rate.burst=256` and `telegram.husband_rate.refill_per_sec=256`; `logging.level=TRACE`; the injected steady clock is never advanced, so no entry expires by age.
- **Action:** the fake client injects 128 messages from `1000` into chat `403` with `message_id` counting down from `1728` to `1601` (so the oldest entry is the largest id and the smallest key is the newest), then one more with the smallest id yet, `1600` — the 129th entry — and then re-injects `1601` and, after it, `1728`.
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 130` (the 129 publishes plus the re-injected `1728`), `tg_messages_received_total{status="filtered"} += 1`
  - log: exactly one `Trace` drop line, for `message_id` `1601`, which is still in the cache, and none for `1728`, the evicted oldest entry
  - db: exactly one row in `conversation_messages` for `chat_id=403` and `message_id` `1728` after its re-publish

### E2E-CHAT-10 — After stop_accepting() every message is dropped, and commands still run
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-11, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `getContacts` answered with `301`, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names `301` `userTypeRegular` with `is_contact = true`; the graph is running and one message from `301` (`message_id` `1549`) has already been accepted; `logging.level` left at its default `INFO`, since the line this case asserts is an `Info`.
- **Action:** the runner calls `stop_accepting()`, then injects one text message from `301` into chat `403` (`message_id` `1550`, `date_` `1700000000`) and publishes one `SendMessageCommand` for chat `403` on the in-process bus.
- **Assert:**
  - log: exactly one `Info` line `dropped — shutting down`, and no second one for the run
  - metrics: `tg_messages_received_total{status="filtered"} += 1`, `tg_messages_received_total{status="accepted"} += 0`, `tg_messages_sent_total{status="ok"} += 1`
  - reply: the command's text reaches chat `403` as an outbound message, after inbound traffic stopped
  - db: no row in `conversation_messages` for `message_id` `1550`

### E2E-CHAT-11 — The husband's voice note is published with its attachment, without a download
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-13, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** shared ids; fresh temp DB; `media.transcription.endpoint` non-empty and `media.transcription.model` set, which is what turns hearing on; `media.max_file_bytes` and `media.voice_max_seconds` at their defaults `20971520` and `300`; fake `ITdClient`: `getContacts` answered with nobody, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`.
- **Action:** the fake client injects into chat `403` one voice note from `1000` — `message_id` `1801`, `date_` `1700000000`, `file_id` and `unique_id` set, size 1 MiB, duration 42 s — carrying no `messageText`.
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 1`, `media_received_total{kind="voice",status="accepted"} += 1`
  - action: no `download_media` call precedes the publish: the note travels as Telegram's handle, and the bytes are what a turn asks for later
  - db: one row in `conversation_messages` for `chat_id=403` and `message_id` `1801`
  - log: no drop line at any level for `message_id` `1801`

### E2E-CHAT-12 — With no transcriber configured, the husband's note is a named drop
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-13, [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** shared ids; fresh temp DB; `media.transcription.endpoint` at its default empty — the documented "hearing is off" — with `media.max_file_bytes=20971520` and `media.voice_max_seconds=300` unchanged; fake `ITdClient`: `getContacts` answered with nobody, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`.
- **Action:** the fake client injects into chat `403` the same note E2E-CHAT-11 injects, from `1000` — `message_id` `1802`, `date_` `1700000000`, size 1 MiB, duration 42 s.
- **Assert:**
  - log: exactly one drop line containing `no transcriber is configured`, for `message_id` `1802`
  - metrics: `media_received_total{kind="voice",status="dropped"} += 1`, `tg_messages_received_total{status="filtered"} += 1`, `tg_messages_received_total{status="accepted"} += 0`
  - action: no `download_media` call is made and no transcription request leaves the process
  - db: no row in `conversation_messages` for `chat_id=403` and `message_id` `1802`

### E2E-CHAT-13 — A contact's note and an over-cap note are refused before any download
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-13, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** shared ids; fresh temp DB; `media.transcription.endpoint` non-empty and `media.transcription.model` set; caps at their defaults (`media.max_file_bytes=20971520`, `media.voice_max_seconds=300`); fake `ITdClient`: `getContacts` answered with `301` (`is_contact = true`), `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names `301` and the husband `1000` `userTypeRegular`.
- **Action:** the fake client injects three voice notes into chat `403` with `date_` `1700000000`: one from the contact `301` (`message_id` `1811`, 1 MiB, 30 s), one from the husband `1000` reported at `22020096` bytes (`1812`, above `media.max_file_bytes`) and 40 s, and one from `1000` at 1 MiB and `301` seconds (`1813`, above `media.voice_max_seconds`).
- **Assert:**
  - log: exactly one drop line containing `a contact's voice note is not transcribed`, for `message_id` `1811`
  - log: two further drop lines, for `message_id` `1812` and `1813`, and exactly three drop lines in the run
  - metrics: `media_received_total{kind="voice",status="dropped"} += 3`, `tg_messages_received_total{status="filtered"} += 3`, `tg_messages_received_total{status="accepted"} += 0`
  - action: no `download_media` call for any of the three: both caps are checked on the message's own numbers before any download
  - db: no row in `conversation_messages` for `1811`, `1812` or `1813`

### E2E-CHAT-14 — The husband's photo, sticker and video-note thumbnail are published with their attachments, without a download
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-14, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** shared ids; fresh temp DB; `media.vision_enabled` at its default `true` and `media.max_image_bytes` at its default `20971520`; fake `ITdClient`: `getContacts` answered with nobody, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`.
- **Action:** the fake client injects into chat `403`, from `1000`, with `date_` `1700000000` and no `messageText`: a photo (`message_id` `1821`), a still sticker (`1822`) and a video note whose thumbnail is the file (`1823`); the file each carries is 1 MiB.
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 3`; `media_received_total{kind="photo",status="accepted"} += 1`, `{kind="sticker",status="accepted"} += 1` and `{kind="video_note",status="accepted"} += 1`
  - action: no `getFile` request and no `downloadFile` request in the run — the filter decides on the message's own numbers
  - db: one row in `conversation_messages` for each of `1821`, `1822` and `1823`
  - log: no drop line at any level for `1821`, `1822` or `1823`

### E2E-CHAT-15 — A contact's image, vision off and an over-cap image are named drops before any download
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-14, [§ Chat](../DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** three graph runs of their own, each on a fresh temp DB, `updateNewChat` naming chat `403` `chatTypePrivate` and `updateUser` naming its sender `userTypeRegular`: (1) `getContacts` answered with `301` (`is_contact = true`) and the media defaults; (2) `media.vision_enabled=false`, the husband `1000` the only sender; (3) `media.max_image_bytes=1048576`, the husband the only sender.
- **Action:** run (1) injects one photo from `301` (`message_id` `1831`, 1 MiB); run (2) one photo from `1000` (`1832`, 1 MiB); run (3) one photo from `1000` (`1833`, 1 MiB and one byte). Each carries `date_` `1700000000` and no `messageText`.
- **Assert:**
  - log: exactly one `Debug` drop line in each run — `a contact's image is not described` in (1), `vision is off, no image is described` in (2) and `over the 1048576-byte cap` in (3) — and no other drop line
  - metrics: in each run `tg_messages_received_total{status="filtered"} += 1`, `tg_messages_received_total{status="accepted"} += 0` and `media_received_total{kind="photo",status="dropped"} += 1`
  - action: no `getFile` request and no `downloadFile` request in any of the three runs
  - db: no row in `conversation_messages` for `1831`, `1832` or `1833`

### E2E-CHAT-16 — A forwarded text post is published with its mark
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-07, [MEMORY § Prompt](../MEMORY.md#prompt), [EVENT_FLOW § 2. The channel publishes the fact](../EVENT_FLOW.md#2-the-channel-publishes-the-fact)
- **Setup:** shared ids; fresh temp DB; fake `ITdClient`: `getContacts` answered with nobody, `updateNewChat` names chat `403` `chatTypePrivate`, `updateUser` names the husband `1000` `userTypeRegular`.
- **Action:** the fake client injects into chat `403` one `messageText` from `1000` whose TDLib message carries `forward_info_` (`message_id` `1901`, `date_` `1700000000`, text `переслано из канала`).
- **Assert:**
  - metrics: `tg_messages_received_total{status="accepted"} += 1`, `tg_messages_received_total{status="filtered"} += 0`
  - log: one `Info` line `accepted msg chat=403 msg=1901`, and no drop line at any level for `message_id` `1901`
  - db: one row in `conversation_messages` for `chat_id=403` and `message_id` `1901` with `kind` `forwarded`

### E2E-CHAT-17 — A group is answered only behind `telegram.answer_groups`
- **Tag:** [auto-e2e] · drive=graph · source: RULE-CHAT-12, [CONFIGURATION § Keys](../CONFIGURATION.md#keys) (`telegram.answer_groups`), [EVENT_FLOW § 1](../EVENT_FLOW.md#1-the-channel-receives-and-filters)
- **Setup:** two graph runs of their own, each on a fresh temp DB, `getContacts` answered with nobody and `updateUser` naming the husband `1000` `userTypeRegular`: (1) the documented default, `telegram.answer_groups` `false`; (2) `telegram.answer_groups=true`. Each run's fake client names chat `900` — a supergroup in the first, a basic group in the second.
- **Action:** the fake client injects one `messageText` from `1000` into chat `900` — `message_id` `1901` in the first run and `1902` in the second, both dated `1700000000`.
- **Assert:**
  - log: run (1) has one `Debug` line `group answering is off chat=900 msg=1901` with `chat_type=supergroup` and `telegram.answer_groups`; run (2) has no drop line at any level
  - metrics: run (1) `tg_messages_received_total{status="filtered"} += 1` and `tg_messages_received_total{status="accepted"} += 0`; run (2) `tg_messages_received_total{status="accepted"} += 1` and `tg_messages_received_total{status="filtered"} += 0`
  - db: run (1) no row in `conversation_messages` for `900`/`1901`; run (2) one row for `chat_id=900` and `message_id` `1902`, which is the published event the writer stored

## Notes

- Three quoted lines carry the catalog's own ellipsis — `sender type not known yet … sender={u}`, `filter drop — sender is
  not a regular user … user_type={kind}`, `contact removed …` — matched byte-for-byte plus the bindings, never a tail.
- A drop is one log line — `Debug` for the access, kind and media checks, `Trace` for outgoing, non-text and duplicate.
  The self-sent, backlog and cap refusals are quoted only by their reason or `DropReason`, so those cases assert the
  count, the `filtered` delta and the absence of a reply instead of wording the catalog does not give.
- A terminal `channel_connection_fail` stops the process with exit `2` (RUNTIME § Exit codes), which no `drive=graph`
  run has; E2E-CHAT-07 asserts the failure, and the exit code belongs to the live pages.
