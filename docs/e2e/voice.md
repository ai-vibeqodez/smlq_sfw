# Voice

What a voice request becomes: `record_audio` authorised by the sender alone and answered once the note exists, one
Piper synthesis over Wyoming from the model's words to an OGG/Opus note — kept in the cache under what it is — and one
voice note in the chat. E2E-VOICE-01..06 are graph runs of the delivery: the production `channel_tg` over its fake
`ITdClient`, with the in-process bus, the log capture and the recording `ITelemetry`, the test the publisher of the
voice command to the chat `500` under the trace `0123456789abcd00`, for a note of sixteen bytes; the delivered note's
message id is `4242`. E2E-VOICE-07..11 are graph runs of the tool over the production executor, a scripted synthesizer
and the in-process bus: the chat `424242`, the husband `5151`, the contact `5152`, the trace `0123456789abcdef`, the
words `привет, как дела?`. E2E-VOICE-12..15 are the speech client's own, over a scripted Wyoming connection at
`tts:10200`. [Configuration](configuration.md) and [Observability](observability.md) hold the settings and the
served families.

**Sources:** [RULE-CONTENT-08](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
[RULE-CONTENT-06](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
[RULE-RATE-03](../DOMAIN_RULES.md#rate--how-much),
[LLM § Speech: the synthesizer](../LLM.md#speech-the-synthesizer),
[EVENT_FLOW § 4. The channel executes the reply](../EVENT_FLOW.md#4-the-channel-executes-the-reply),
[EVENT_FLOW § 5. The channel publishes what was sent](../EVENT_FLOW.md#5-the-channel-publishes-what-was-sent),
[CONFIGURATION § Keys](../CONFIGURATION.md#keys).

### E2E-VOICE-01 — A voice command sends the note as a voice note, and its delivery is published and counted
- **Tag:** [auto-e2e] · drive=graph · source:
  [EVENT_FLOW § 4. The channel executes the reply](../EVENT_FLOW.md#4-the-channel-executes-the-reply),
  [EVENT_FLOW § 5. The channel publishes what was sent](../EVENT_FLOW.md#5-the-channel-publishes-what-was-sent),
  [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** the catalog's ready husband chat; a `SendVoiceCommand{trace_id, chat_id, text, audio}` carrying sixteen
  bytes and the words `the words no line carries`; TDLib scripted to answer the send with a provisional voice message,
  then to deliver the final one `4242` through `updateMessageSendSucceeded`
- **Action:** the publisher publishes the voice command
- **Assert:**
  - action: exactly one request — `sendMessage` to the chat `500`, with no reply target, whose `inputMessageVoiceNote`
    holds an `inputFileLocal` under the session's `outbox` directory whose file holds the command's bytes; no caption,
    and a duration of `0`
  - action: the file is gone after the outcome
  - action: no counter moves before the outcome; after it the bus holds one `MessageSentEvent` with `message_id=4242`,
    the chat, the sender, the command's `trace_id`, the command's words as `text` and `kind=voice`
  - metrics: `tg_messages_sent_total{status="ok"} += 1`; `generated_media_bytes{kind="audio"} += 16`
  - log: one `Debug` line `channel_tg: sending voice note` carrying `trace_id=0123456789abcd00`, `chat_id=500` and
    `bytes=16`; no record at any level contains the words, the path or the bytes

### E2E-VOICE-02 — An empty note, or one over the cap, is refused before TDLib is asked
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-06](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** the catalog's ready husband chat; `media.max_file_bytes=8`; two voice commands — one carrying no note,
  one of sixteen bytes
- **Action:** the publisher publishes the two voice commands
- **Assert:**
  - action: no request reached TDLib for either, and no file was written under the outbox
  - log: two `Error` lines `channel_tg: sendVoice rejected`, each with its `trace_id`, `chat_id=500` and
    `error_code=104 (channel_send_fail)`, naming in turn `the command carries no voice note` and `the voice note is
    over the cap of media.max_file_bytes`
  - metrics: `tg_messages_sent_total{status="dropped"} += 2`

### E2E-VOICE-03 — A voice note TDLib refuses, or whose answer is not a message, leaves no file behind
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-06](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported)
- **Setup:** the catalog's ready husband chat; a voice command of sixteen bytes, its file written; two faults, one per
  run — TDLib answers the send `400 VOICE_NOTE_INVALID`; TDLib answers it with `ok` instead of a message
- **Action:** the publisher publishes the voice command
- **Assert:**
  - action: exactly one `sendMessage` — nothing is retried — no `MessageSentEvent`, and no file left under the outbox
  - log: for the refusal an `Error` line `sendVoice rejected … error_code=104 (channel_send_fail) tdlib code 400
    VOICE_NOTE_INVALID`; for the other an `Error` line naming `sendVoice` and `answered with result_id`
  - metrics: for the refusal `tg_messages_sent_total{status="error"} += 1`, and nothing for the answer that is not a
    message; `generated_media_bytes{kind="audio"}` unchanged

### E2E-VOICE-04 — A voice command to a channel not yet authorized is refused under channel_auth_fail
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-04](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported)
- **Setup:** a session that has not reached `authorizationStateReady`; a voice command of sixteen bytes
- **Action:** the publisher publishes the voice command
- **Assert:**
  - action: no request reached TDLib, and no file was written
  - log: one `Error` line `channel_tg: sendVoice rejected` with its `trace_id`, `chat_id=500` and
    `error_code=100 (channel_auth_fail)`
  - metrics: `tg_messages_sent_total{status="dropped"} += 1`

### E2E-VOICE-05 — A voice note draws on its chat's quota like a text message
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-03](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** the catalog's ready husband chat; three voice commands, the third under the trace `0123456789abcd03`
- **Action:** the publisher publishes the three voice commands inside the burst window
- **Assert:**
  - action: two `sendMessage` requests reached TDLib and two notes wait under the outbox; the third's file was
    removed with the drop
  - log: one `Warn` line `sendVoice dropped` with `trace_id=0123456789abcd03`, `error_code=103 (channel_rate_limit)`
    and `chat quota`
  - metrics: `tg_messages_sent_total{status="dropped"} += 1`

### E2E-VOICE-06 — stop() waits for a voice note's send to settle before the close
- **Tag:** [auto-e2e] · drive=graph · source:
  [RUNTIME § Startup and shutdown](../RUNTIME.md#startup-and-shutdown)
- **Setup:** the catalog's ready husband chat; a shutdown step budget of three seconds; a voice command of sixteen
  bytes whose send TDLib has not answered
- **Action:** the test calls `stop()`, then TDLib answers with the provisional message and, last, the outcome
- **Assert:**
  - action: one `Info` line `1 send(s) pending`; the provisional answer keeps the send pending with no `close` sent
    and the file still there; the outcome releases it, the file goes, and exactly one `close` follows
  - metrics: `tg_messages_sent_total{status="ok"} += 1`; `generated_media_bytes{kind="audio"} += 16`

### E2E-VOICE-07 — The husband's request is synthesized once and leaves as one voice command
- **Tag:** [auto-e2e] · drive=graph · source:
  [LLM § Speech: the record_audio tool](../LLM.md#speech-the-record_audio-tool)
- **Setup:** voice on; the synthesizer scripted to answer the words `привет, как дела?` with a note
- **Action:** the model calls `record_audio` with `{"text":"привет, как дела?"}`, the sender `5151`
- **Assert:**
  - reply: the tool result `{"ok":true}`, not an error; one `SendVoiceCommand{trace_id, chat_id, text, audio}` with
    the call's words as `text` and the note as `audio`
  - action: one synthesis request under the trace, with the configured voice (none named) and the speed `1.0`
  - metrics: `tool_calls_total{tool="record_audio",status="ok"} += 1`
  - log: one `Debug` line `tools: voice note ready trace_id=0123456789abcdef` naming the note's bytes; no line at any
    level carries the words or the note

### E2E-VOICE-08 — A contact's voice request, or a proactive one, is refused with the rule and nothing is made
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-08](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported)
- **Setup:** voice on; the model calls `record_audio`
- **Action:** a contact the allowlist names asks for a note, then a proactive turn makes the same call with no sender
- **Assert:**
  - reply: the tool result is an error object whose `error` begins `RULE-CONTENT-08` and whose `code` is
    `tool_unavailable`; no voice command
  - action: no synthesis request was made
  - metrics: `tool_calls_total{tool="record_audio",status="refused"} += 2`

### E2E-VOICE-09 — An over-long text is refused before synthesis
- **Tag:** [auto-e2e] · drive=graph · source: [LLM § Speech: the record_audio tool](../LLM.md#speech-the-record_audio-tool)
- **Setup:** voice on with `voice.max_chars=8`; four calls — a text of seventeen characters, one of whitespace only,
  an empty one, one carrying a key the schema does not name
- **Action:** the husband makes the four calls
- **Assert:**
  - reply: each is an error object with `code` `tool_arguments_invalid`; the long one's `error` is
    `the text is 1–8 characters and no more`
  - action: no synthesis request, no voice command
  - metrics: `tool_calls_total{tool="record_audio",status="refused"} += 4`

### E2E-VOICE-10 — A synthesis failure is an error result, and no note is published
- **Tag:** [auto-e2e] · drive=graph · source:
  [EVENT_FLOW § The error contract](../EVENT_FLOW.md#the-error-contract)
- **Setup:** voice on; the synthesizer scripted to fail, or to answer only after the call's deadline
- **Action:** the husband asks for a note
- **Assert:**
  - reply: the call fails with `tts_synthesis_fail` under the trace, which the turn turns into an error result; no
    voice command
  - action: a synthesis that finishes after the call's deadline publishes no voice command
  - metrics: `tool_calls_total{tool="record_audio",status="error"} += 1`
  - log: one `Error` line `tools: call failed trace_id=0123456789abcdef tool=record_audio code=tts_synthesis_fail`,
    or the same line with `code=tool_timeout` for the late variant

### E2E-VOICE-11 — With voice off, record_audio is not in the catalog
- **Tag:** [auto-e2e] · drive=graph · source:
  [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** the graph built with `voice.enabled=false`
- **Action:** the turn lists the tools
- **Assert:**
  - reply: the catalog holds no spec named `record_audio`, so the model cannot ask for one

### E2E-VOICE-12 — A request is one synthesize frame and the audio comes back as an OGG/Opus note
- **Tag:** [auto-e2e] · drive=graph · source:
  [LLM § Speech: the synthesizer](../LLM.md#speech-the-synthesizer)
- **Setup:** a scripted connection at `tts:10200` answering one second of a 440 Hz tone at 22050 Hz
- **Action:** the caller asks for `Привет, как дела?` in the voice `ru_RU-dmitri-medium`
- **Assert:**
  - action: one connection, written exactly one `synthesize` event whose data is `{"text":"Привет, как дела?","voice":{"name":"ru_RU-dmitri-medium"}}`
  - action: the answer's container is `audio/ogg`, its bytes start with `OggS` and carry `OpusHead`, and pass the
    container check
  - metrics: `tts_requests_total{status="ok"} += 1`; `tts_latency_seconds` observed once

### E2E-VOICE-13 — The bounds are checked before any connection is opened
- **Tag:** [auto-e2e] · drive=graph · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** `voice.max_chars=10`; seven requests — no text, fifteen characters, a speed of `0.49`, one of `2.01`, a
  speed that is not a number, a control byte in the voice name, a voice name of 201 characters
- **Action:** the caller makes the seven requests
- **Assert:**
  - action: every answer is `media_unsupported`, and no connection was opened
  - metrics: `tts_requests_total` unchanged

### E2E-VOICE-14 — A note is synthesized once and read from the cache afterwards
- **Tag:** [auto-e2e] · drive=graph · source: [LLM § Speech: the synthesizer](../LLM.md#speech-the-synthesizer)
- **Setup:** `voice.cache_dir` on a scratch directory; a scripted service whose `info` names the version `2.5.5`
- **Action:** the caller asks for the same note twice, then a second client built on the same directory asks once more,
  and lastly a service naming `2.6.0`
- **Assert:**
  - action: the first request writes `describe` then `synthesize`; the next two write `describe` alone and answer the
    same bytes; the last writes `synthesize` again
  - metrics: `tts_requests_total{status="ok"} += 2`; `tts_cache_hits_total += 2`; `tts_cache_bytes` is the note's size
  - action: the directory holds two notes

### E2E-VOICE-15 — A cache that cannot take its part is one Warn, and the note is sent uncached
- **Tag:** [auto-e2e] · drive=graph · source: [LLM § Speech: the synthesizer](../LLM.md#speech-the-synthesizer)
- **Setup:** three faults, one per run — a service whose `info` names no version, a kept note that is no container
  any more, a `voice.cache_dir` that cannot be written
- **Action:** the caller asks for a note
- **Assert:**
  - action: every answer is a note that passes the container check, made by one `synthesize` request
  - metrics: `tts_requests_total{status="ok"} += 1`; `tts_cache_hits_total` unchanged
  - log: exactly one `Warn` line carrying `code=tts_cache_error` per request, and a repeated request is one more
    synthesis and one more Warn — never a retry
