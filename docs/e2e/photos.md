# Photos

What a picture request becomes: one ComfyUI job from the template on the shared workflow volume to a validated picture
under `data/user`, then one photo in the chat. E2E-PHOTO-01..06 are `drive=graph` runs of the production
`infra::comfy::ComfyClient` — the real template contract, job gate, wire reading and file writing — over a scripted
transport, a clock that moves only when it is asked and a scratch tree, so a job's conversation with ComfyUI is two
lists of answers and never a timer; the caller in them is the test, in production `take_photo` is (E2E-PHOTO-11..12).
E2E-PHOTO-07..10 are graph runs of the delivery: the production `channel_tg` over its fake `ITdClient`, with the
in-process bus, the log capture and the recording `ITelemetry`, the test the publisher of the photo command to the chat
`500` under the trace `0123456789abcd00`, for a file of sixteen bytes; the delivered photo's message id is `4242`.
[Configuration](configuration.md) and [Observability](observability.md) hold the refusals and the served families.

**Sources:** [RULE-RATE-10](../DOMAIN_RULES.md#rate--how-much),
[RULE-CONTENT-08](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
[RULE-CONTENT-04](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
[RULE-CONTENT-06](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
[LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator),
[EVENT_FLOW § 4. The channel executes the reply](../EVENT_FLOW.md#4-the-channel-executes-the-reply),
[EVENT_FLOW § The error contract](../EVENT_FLOW.md#the-error-contract),
[CONFIGURATION § Keys](../CONFIGURATION.md#keys), [DOCKER § Profiles](../DOCKER.md#profiles).

Fixed ids: the chat `7`, the trace `0000000000000001`, the template `portrait_v1`, the prompt id ComfyUI answers
`3f5a1c8e-0000-4000-8000-000000000001` (written `3f5a…` below), the saver node `9` and its file `smlq_sfw_00001_.png`.

### E2E-PHOTO-01 — A job yields a validated picture
- **Tag:** [auto-e2e] · drive=graph · source: RULE-RATE-10,
  [LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator)
- **Setup:** `portrait_v1` on disk — a Flux 2 Klein text-to-image template holding the `{{prompt}}` and `{{seed}}`
  placeholders; the clock one second a question; the answers scripted in order: the submission
  `{"prompt_id":"3f5a…","number":7}`, `/history` `{}`, `/history` `success` naming `smlq_sfw_00001_.png` of type
  `output`, and `/view` a 1024×1024 PNG
- **Action:** the caller asks the generator for one picture of chat `7`, carrying no seed
- **Assert:**
  - action: exactly four calls, in order — `POST http://comfyui:8188/prompt`, `GET …/history/3f5a…` twice, then
    `GET …/view?filename=smlq_sfw_00001_.png&subfolder=&type=output`
  - action: the submission's body carries `client_id=smlq_sfw`, node `107`'s text equal to the prompt and node `133`'s
    seed `1` — one the client drew; the three document calls are made under the 1 MiB body cap and the download under
    the 20 MiB image cap
  - action: the answer holds the PNG's bytes and the path `…/user/photo_0000000000000001.png`, and that file holds the
    same bytes
  - metrics: `image_generation_total{status="ok"} += 1`; `image_job_latency_seconds` observed once;
    `image_job_queue_depth == 0`; `generated_media_bytes{kind="image"}` unchanged
  - log: one `Debug` line `comfy: picture taken`; no line at any level carries the prompt, `class_type`, a model file
    name or the PNG signature

### E2E-PHOTO-02 — A job ComfyUI reports failed is one code, and nothing is downloaded
- **Tag:** [auto-e2e] · drive=graph · source: RULE-RATE-10,
  [LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator)
- **Setup:** the submission answered; `/history` answers `status_str=error` with no outputs
- **Action:** the caller asks the generator for one picture
- **Assert:**
  - action: three calls — the submission and two history asks — and no `/view`
  - action: the answer is `comfy_job_fail`, its message `ComfyUI reported the job failed`, under the request's trace
  - action: no file is written under the output directory
  - metrics: `image_generation_total{status="job_fail"} += 1`
  - log: one `Error` line `comfy: job failed trace_id=0000000000000001 code=comfy_job_fail`, carrying no prompt

### E2E-PHOTO-03 — An output this client will not take is refused before it is written
- **Tag:** [auto-e2e] · drive=graph · source: RULE-RATE-10,
  [LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator)
- **Setup:** five jobs scripted to finish, one fault each: `/history` names an image of type `temp`; `/view` answers
  a 2048×1024 PNG; `/view` answers `GIF89a` and padding; `/view` answers `404`; `/view` gets no answer
  (`http_timeout`)
- **Action:** the caller asks the generator for one picture per job
- **Assert:**
  - action: every answer is `comfy_output_invalid` — (1) `the output is not of type output`, refused before any
    `/view`; (2) `the picture is 2048x1024: over the 1024x1024 ceiling`; (3) `the output is not a PNG`;
    (4) `the output could not be downloaded: HTTP 404`; (5) the same line ending `curl: Operation timed out`
  - action: at most one `/prompt` and at most one `/view` per job — nothing is retried
  - action: no file is written under the output directory in any of the five
  - metrics: `image_generation_total{status="output_invalid"} += 5`

### E2E-PHOTO-04 — A job past its deadline is cancelled and purged, and nothing is retried
- **Tag:** [auto-e2e] · drive=graph · source: RULE-RATE-10,
  [LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator)
- **Setup:** the submission answered; no `/history` ask answered; the clock one second a question; `/queue` and
  `/interrupt` answered `200`
- **Action:** the caller asks the generator for one picture
- **Assert:**
  - action: the answer is `external_timeout`, its message `ComfyUI did not finish the job within 10 minutes`
  - action: the calls are one `/prompt`, then 501 to 600 asks of `/history`, then `POST …/queue` carrying
    `{"delete":["3f5a…"]}` and `POST …/interrupt` carrying `{"prompt_id":"3f5a…"}` — dropped from the queue before it
    is interrupted
  - metrics: `image_generation_total{status="timeout"} += 1`
  - log: one `Warn` line `comfy: job timed out trace_id=0000000000000001`

### E2E-PHOTO-05 — One job runs at a time; a request of another chat is submitted only once the first is done
- **Tag:** [auto-e2e] · drive=graph · source: RULE-RATE-10,
  [LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator)
- **Setup:** a clock that stands still, so only the case lets a job finish; the first request's submission and one
  `/history` `{}` answered, its remaining answers held; the second request's answers scripted behind them
- **Action:** a second picture request, of chat `8`, arrives while the first is still being asked for
- **Assert:**
  - action: while the first is in flight, `POST …/prompt` was made exactly once
  - action: once the first finishes the second runs; over the whole conversation the second `POST …/prompt` comes after
    the first `GET …/view`
  - action: both answers are pictures
  - metrics: `image_generation_total{status="ok"} += 2`; `image_job_queue_depth` reached `1` while the second waited
    and is `0` at the end

### E2E-PHOTO-06 — The fifth request inside the hour gets no turn and submits nothing
- **Tag:** [auto-e2e] · drive=graph · source: RULE-RATE-10,
  [LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator)
- **Setup:** the clock one second a question; four jobs scripted to finish — about eight seconds of the clock each,
  all inside the hour; the fifth request's trace `0000000000000005`
- **Action:** the caller asks the generator for a fifth picture
- **Assert:**
  - action: the answer is `external_timeout`, its message `no turn before the job deadline`
  - action: the transport saw exactly 16 calls for the four jobs — four each — and none for the fifth
  - metrics: `image_generation_total{status="timeout"} += 1`; `image_job_queue_depth == 0`
  - log: one `Warn` line `comfy: job timed out in the queue trace_id=0000000000000005`, naming
    `nothing was submitted`

### E2E-PHOTO-07 — A photo command sends the file as a photo, and its delivery is published and counted
- **Tag:** [auto-e2e] · drive=graph · source:
  [EVENT_FLOW § 4. The channel executes the reply](../EVENT_FLOW.md#4-the-channel-executes-the-reply),
  [EVENT_FLOW § 5. The channel publishes what was sent](../EVENT_FLOW.md#5-the-channel-publishes-what-was-sent),
  [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** the catalog's ready husband chat; a file of sixteen bytes on disk; a
  `SendPhotoCommand{trace_id, chat_id, path, caption}` naming it; TDLib scripted to answer the send with a provisional
  message, then to deliver the final photo message `4242` through `updateMessageSendSucceeded`
- **Action:** the publisher publishes the photo command, with a caption
- **Assert:**
  - action: exactly one request — `sendMessage` to the chat `500`, with no reply target, whose `inputMessagePhoto`
    holds an `inputFileLocal` with the command's path and the caption as its text
  - action: no counter moves before the outcome; after it the bus holds one `MessageSentEvent` with `message_id=4242`,
    the chat, the sender, the command's `trace_id`, the caption as `text` and `kind=image`
  - metrics: `tg_messages_sent_total{status="ok"} += 1`; `generated_media_bytes{kind="image"} += 16`
  - log: one `Debug` line `channel_tg: sending photo` carrying `trace_id=0123456789abcd00`, `chat_id=500` and
    `bytes=16`; no record at any level contains the file's path or the caption

### E2E-PHOTO-08 — A missing, non-regular or oversized file is refused before TDLib is asked
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-06](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [EVENT_FLOW § The error contract](../EVENT_FLOW.md#the-error-contract),
  [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** the catalog's ready husband chat; `media.max_image_bytes=8`; four photo commands, one per file — none
  named at all, one that was never written, a directory, and a file of sixteen bytes
- **Action:** the publisher publishes the four photo commands
- **Assert:**
  - action: no request reached TDLib for any of the four
  - log: four `Error` lines `channel_tg: sendPhoto rejected`, each with its `trace_id`, `chat_id=500` and
    `error_code=104 (channel_send_fail)`, naming in turn `the command names no file`, `no file at the path the
    command names`, `the path the command names is not a regular file` and `the file is over the cap of
    media.max_image_bytes`; no record contains a path
  - metrics: `tg_messages_sent_total{status="dropped"} += 4`

### E2E-PHOTO-09 — A photo TDLib refuses, or that fails to send, is one Error and is never retried
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-06](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [EVENT_FLOW § The error contract](../EVENT_FLOW.md#the-error-contract)
- **Setup:** the catalog's ready husband chat; a file of sixteen bytes; two captioned photo commands, one fault each —
  TDLib answers the first send `400 Can't find real file path`; the second is answered with a provisional message and
  then `updateMessageSendFailed` carrying `400 SEND_FAILED`
- **Action:** the publisher publishes the two photo commands
- **Assert:**
  - action: exactly one `sendMessage` per command — nothing is retried — and no `MessageSentEvent` for either
  - log: for the first one an `Error` line `sendPhoto rejected … error_code=104 (channel_send_fail) tdlib code 400
    Can't find real file path`; for the second one an `Error` line `message send failed … error_code=104
    (channel_send_fail) tdlib code 400 SEND_FAILED`; each under its `trace_id`; no record contains the caption
  - metrics: `tg_messages_sent_total{status="error"} += 1` — the outcome that failed, the refused request having no
    outcome to count; `generated_media_bytes{kind="image"}` unchanged

### E2E-PHOTO-10 — A photo command to a channel not yet authorized is refused under channel_auth_fail
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-04](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [EVENT_FLOW § The error contract](../EVENT_FLOW.md#the-error-contract)
- **Setup:** a session that has not reached `authorizationStateReady`; a file of sixteen bytes; a photo command
  naming it
- **Action:** the publisher publishes the photo command
- **Assert:**
  - action: no request reached TDLib
  - log: one `Error` line `channel_tg: sendPhoto rejected` with its `trace_id`, `chat_id=500` and
    `error_code=100 (channel_auth_fail)`
  - metrics: `tg_messages_sent_total{status="dropped"} += 1`

### E2E-PHOTO-11 — The husband's picture request is answered at once, and the photo follows when it is ready
- **Tag:** [auto-e2e] · drive=graph · source:
  [LLM § Drawing: the photo](../LLM.md#drawing-the-photo)
- **Setup:** vision on; the model scripted to answer the `photo_prompt` call with `{"prompt":"P","negative_prompt":"N"}`
  and the `photo_verdict` call with `{"accepted":true,"fix":""}`; ComfyUI as in E2E-PHOTO-01
- **Action:** the husband, the sender `5151`, sends `сделай фото в парке`
- **Assert:**
  - reply: the tool result `{"ok":true,"status":"rendering"}` reaches the model before any `/prompt`; one photo command
    `SendPhotoCommand{trace_id, chat_id, path="…/user/photo_0000000000000001.png"}` with no caption follows it
  - action: node `107`'s text is `P`; one description request under the tool's instruction; the `photo_prompt` request's
    text carries the brief and the chat's newest messages, oldest first
  - metrics: `tool_calls_total{tool="take_photo",status="ok"} += 1`; `image_generation_total{status="ok"} += 1`
  - log: one `Info` line `tools: photo ready trace_id=0000000000000001 attempts=1`; one `Trace` line
    `tools: photo verdict trace_id=0000000000000001 accepted=true fix=''`; no line at any level carries `P`, `N`, the description or the path

### E2E-PHOTO-12 — A contact's picture request, or a proactive one, is refused with the rule and nothing is made
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-08](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported)
- **Setup:** the model calls `take_photo`; the spec, the generator and the describer scripted as in E2E-PHOTO-11
- **Action:** a contact the allowlist names asks `сделай фото`, then a proactive turn makes the same call with no sender
- **Assert:**
  - reply: the tool result is an error object whose `error` names `RULE-CONTENT-08`, its `code` `tool_unavailable`; no photo command
  - action: no completion, no `/prompt` and no description request was made; the character spec was not asked
  - metrics: `tool_calls_total{tool="take_photo",status="refused"} += 2`; `image_generation_total` unchanged
