# Photos

What a picture request becomes: one ComfyUI job from the template on the shared workflow volume to a validated picture
under `data/user`. Every case here is a `drive=graph` run of the production `infra::comfy::ComfyClient` — the real
template contract, job gate, wire reading and file writing — over a scripted transport, a clock that moves only when
it is asked and a scratch tree, so a job's conversation with ComfyUI is two lists of answers and never a timer. The
section's refusals and the served families are a real process's to show: [Configuration](configuration.md) and
[Observability](observability.md) hold those two cases.

**Sources:** [RULE-RATE-10](../DOMAIN_RULES.md#rate--how-much),
[LLM § Drawing: the image generator](../LLM.md#drawing-the-image-generator),
[CONFIGURATION § Keys](../CONFIGURATION.md#keys), [DOCKER § Profiles](../DOCKER.md#profiles).

Fixed ids: the chat `7`, the trace `0000000000000001`, the template `portrait_v1`, the prompt id ComfyUI answers
`3f5a1c8e-0000-4000-8000-000000000001` (written `3f5a…` below), the saver node `9` and its file
`smlq_sfw_00001_.png`. No tool asks the generator for a picture in this build: the test is the caller.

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
