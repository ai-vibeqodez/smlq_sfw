# The model client

`infra::llm::LlamaClient` answers `core::llm::ILLMClient`, `infra::speech::SpeechTranscriber` answers
`core::media::ITranscriber` and `infra::comfy::ComfyClient` answers `core::image::IImageGenerator`. All three leave
the process through `infra/http`; this page is the protocol each speaks and the failures each answers with — and, for
the reply, the second protocol it can be asked in: read as it is written; the recall reranker is a third model
protocol on the same client. `infra::speech::WyomingTtsClient` answers
`core::media::ITTSClient` and leaves the process through `platform::TcpStream`, since Piper speaks Wyoming over TCP
and no HTTP at all. `infra::character_spec` answers `core::ICharacterSpec` and leaves the process for nothing: the
brief it assembles is text the build embedded.

## The reply contract

`infra::llm::LlamaClient` POSTs `make_chat_completion_body(...)` to the resolved provider's
`<endpoint>/v1/chat/completions`. The body carries:

- that provider's `model`;
- the messages in order — first the static prefix: `system` = the approved profile's persona, else
  `llm.system_prompt`, cut to the system cap; then the speaker line, the bounded sections, the recent window and the
  current message, built by `brain::IPromptBuilder` inside the shared budget of
  [MEMORY.md § Prompt budget](MEMORY.md#prompt-budget);
- `temperature 0.7`, `top_p 0.9`, `max_tokens 1024`;
- one grammar per request — either the native `tools` payload with `tool_choice: "auto"` and
  `parallel_tool_calls: true`, or a structured side call's JSON Schema as `response_format`, never both;
- `stream false` — except for the streamed reply of [§ Streaming](#streaming), which is the same body with `stream true`.

A reply turn carries neither grammar: its answer is plain assistant `content`, or a tool-call turn, or both.

A tool's parameter schema carries descriptions and small enums only: no large `maxLength`/`minLength`, because the
schema-to-grammar conversion can reject the whole request — a tool states its range in the description and enforces it
in C++. A spec's `search_text` — the Russian context tags Brain's retrieval index embeds — is never serialized, so the
model reads a tool's name, description and schema and nothing else.

The server's context is 8,192 tokens ([DOCKER](DOCKER.md#profiles)) and the system prompt is budgeted at 1,200 of them
([CONFIGURATION](CONFIGURATION.md#keys)). The shipped reply model's native GGUF template renders exactly this protocol — the `<tools>` preamble, an
assistant turn's `<tool_call>` blocks and each `role: "tool"` result as the `tool` role ([DOCKER §
Profiles](DOCKER.md#profiles)). A replacement model must render the same protocol.

### The static prefix and caching

Every request starts with the same static persona prefix bytes, so llama.cpp's local KV cache and a cloud provider's
prompt cache can reuse them. The builder opens the first `system` message with the prefix; the speaker line follows it
in the same message, and every per-turn section (mood, recall frames, facts, the approved profile's examples, the recent
window and the web section) comes after it, so the persona is never repeated among them. The round's native `tools`
payload is rendered by the chat template ahead of the messages and is fixed for that round's exposure, so the whole
rendered prefix stays stable while the catalog does. The bounded side calls — facts, mood, recall's query rewrite and
the contact's standing proposal — send the same prefix as their first `system` message, then their own
schema-formatting instruction and their data; a reply turn carries no schema instruction. The prefix changes only when
the persona itself changes: a config reload of `llm.system_prompt`, or a new approved profile version.

## What a turn is accepted as

A turn is accepted as one of three shapes:

- a **text turn** — non-empty `content`, at most 4,096 code points;
- a **call turn** — at most four calls, each with a non-empty name and one JSON object of at most 8 KiB as its
  arguments;
- **both** — the calls win and the text is context only.

A turn with neither is `llm_invalid_response`.

Some models can also write a call in their native
`<invoke name="tool"><parameter name="arg">value</parameter></invoke>` form into `content` when the server's parser
does not consume it; the shipped reply model does. The validator recovers those blocks only on a request that carried tools and only when the
envelope had no native `tool_calls`: the blocks leave the text, each parameter is typed from the exposed tool's schema
and the calls enter the loop. A malformed block, more than four calls or arguments over 8 KiB are
`llm_invalid_response`; with no tools requested the same words stay a reply. The native `tool_calls` path is preferred.
The recovery is provider- and model-agnostic: a cloud provider that answers through native `tool_calls` never enters
it.

The calls are replayed as an assistant turn carrying `tool_calls` and then one `role: "tool"` turn per call id; an id
the server omitted or repeated is synthesized as `call_<round>_<index>`, so the replay correlates by construction.

A reply carries no action object: a photo or a voice note is a tool of the phase that owns it, so no later phase adds a
second way to ask for something.

## Deadlines and retries

Each attempt has a 2 s connect and a 45 s total deadline, and at most two retries follow — after 250 ms, then 1 s — only
for a connect failure (reset, refused, DNS), an HTTP 408, 429 or 5xx.

A timeout is never retried (a second 45-second wait is a worse answer than the first) and neither is any other 4xx (a
request this client will keep getting wrong). A dev-only `llm.min_timeout_sec` raises the chat attempt and the image
describer to that lower bound (and the stream's first-chunk and total deadlines with it); zero, the default, leaves
every number above as written. It exists so the local GPU swap can wait out a cold llama-server load ([DOCKER §
Profiles](DOCKER.md#profiles)).

### Fallthrough

`llm.providers` and `llm.embedding_providers` are tried in index order. A provider that answers 402, 408, 429 or 5xx,
a connect failure, or a timeout is recorded as `fallthrough` and the next provider is asked; 400, 401 and 403 are
terminal, so the one `Error` names the provider and no later provider is tried. A provider's own retries run before the
list moves on: the chat call keeps the two retries above, while an embedding is one attempt. When every entry is
exhausted by an attempted call it returns the last provider's existing code — `llm_unavailable`, `llm_rate_limited` or
`llm_timeout`, never a new one — and the one-entry local configuration behaves exactly as it did before the arrays.

A provider entry may also carry a daily budget. Before an attempt the loop reads today's `provider_usage` row for that
provider's name; when its summed prompt, completion and embedding tokens reach `daily_token_cap`, or its estimated
`cost_micros` reaches `daily_cost_micros`, the entry is skipped with `status="quota"` and the next one is tried. The
day is the UTC date of the client's injected clock, and the row is durable, so a restart on the same day does not reset
the spend. When every entry is over its cap the call returns `llm_unavailable`, not a new code.

After a successful call the reported prompt and completion tokens, or an embedding's prompt tokens as embedding tokens,
are added atomically for that provider and day. The estimated cost is integer micro-units: `input_cost_micros_per_mtok`
applies to prompt and embedding tokens and `output_cost_micros_per_mtok` to completion tokens, with absent rates
counting zero. A response without a `usage` object counts zero and logs one `Warn`; a stream's accounting chunk may
carry the block and is charged the same way. A failed usage write logs one `Warn` and never fails the already
successful reply ([MEMORY § Schema](MEMORY.md#schema) names the table). Both caps and both rates are optional; a zero
cap is already reached.

A stream falls through only while no text has reached the caller: once a delta was handed over, the next provider is
never asked because the text cannot be taken back. A provider is never retried after a stream begins.

The resolved provider's name is carried in each relevant log line with the trace id and is the `provider` label of
`llm_provider_requests_total{provider,status}` (`ok`, `fallthrough`, `quota` or `error`),
`llm_provider_tokens_total{provider}` and `llm_provider_skipped_total{provider,reason="daily_cap"}` — the only labels
into which a resolved provider enters ([RUNTIME § Health endpoint](RUNTIME.md#health-endpoint)). The `api_key` never
reaches a log, a metric, a trace or an error; an empty key sends no `Authorization` header and a non-empty one sends
`Bearer` to that provider alone. [CONFIGURATION § Keys](CONFIGURATION.md#keys) owns the entry fields.

The transport itself (`infra/http`) has no retry policy and speaks for no one client: no HTTP response arrives as
`http_unavailable` (800) or, for a deadline, `http_timeout` (801). The LLM adapter answers in its own vocabulary:

- `llm_unavailable` (300: the transport failed, 402, 408, 5xx);
- `llm_timeout` (301: a deadline);
- `llm_stream_timeout` (305: one of a streamed reply's three deadlines, [§ Streaming](#streaming));
- `llm_rate_limited` (303: 429);
- `llm_invalid_response` (302: any other non-2xx status — including the terminal 400, 401 and 403 — a turn cut by
  `max_tokens`, which llama.cpp answers with `200` and `finish_reason == "length"`, an empty turn, an overlong reply,
  a malformed call);
- `embedding_dimension_mismatch` (304: the embedding server answered a vector of another size than the resolved
  embedding provider's configured dimension; an omitted dimension accepts the model's own answer).

The reply client's cap is two concurrent requests — `HttpWorker`'s thread count, so a third call waits its turn; a
streamed reply holds one of the two for as long as it runs. The embedding and reranking servers each have their own
two-thread worker, so a stalled one never holds a reply worker. Each worker's `stop()` is idempotent, joins the
threads, and fails a call that arrives afterwards instead of queueing it for a thread that no longer exists. Per-chat
order is `HandlerRunner`'s, as for every handler.

## Streaming

A reply can be asked for as it is written: `ILLMClient::generate_streaming(request, cancel, on_delta)` sends the body of
[§ The reply contract](#the-reply-contract) with `stream true` and answers in server-sent events. Each event is one
JSON chunk whose `choices[0].delta.content` is a piece of plain text — one call to `on_delta`, in order — and
`data: [DONE]` is the sentinel that ends the read. Nothing else is read: a tool call is never parsed and no schema is
involved, so it is the caller that decides when a turn streams and a tool round never does. The caller is
`brain::TurnPipeline`, for a reply with no tool to call while `brain.live_reply` is on: every delta goes to the
chunker, a piece is published as its sentence ends, and the answer's text is what the remainder is cut from
([EVENT_FLOW § A reply sent while it is written](EVENT_FLOW.md#a-reply-sent-while-it-is-written)). A round with a tool
the model may call, a turn with nothing to answer and a reply with the setting off are asked with `generate` — and
since the stream reads no tool call, that is every reply of a build that ships a catalog until a streamed call can be
read.

The return is the assembled text, held to a reply's own bounds while it streams rather than only at its end: a delta
that would take the reply past 4,096 code points is refused before it is handed over, because a caller may already
have sent what came before it; an answer with no text is `llm_invalid_response`; and the body is capped at the
transport's 1 MiB. The last chunk's `finish_reason` is read, so a turn cut by `max_tokens` ends as
`llm_invalid_response` with the cut named, and the text before it stays the caller's.

Three deadlines bound one stream, each longer than the buffered call's because the husband is watching the text arrive
instead of waiting: the first chunk within 30 s of the start, then 20 s of silence is a timeout, and 120 s in total —
to within about a second, the rate the transport's clock is asked at. A request's `bound` narrows the total and the
output reserve as it narrows a buffered call's. A stream is one attempt and has no retry: a second one would deliver
the text twice.

A failure is one code, logged as `llm: stream failed` before it is returned:

- `llm_stream_timeout` — one of the three deadlines ended it;
- `llm_unavailable` — the stream broke before its first delta: no answer at all, or a body that closed before the
  sentinel;
- `llm_timeout` — it broke after its text began: the connection dropped, or the body closed before the sentinel;
- `llm_rate_limited`, `llm_unavailable` or `llm_invalid_response` — an error status, classified exactly as a buffered
  answer's, and no piece of its body reaches the caller.

The deltas arrive on the worker thread the blocking call runs on, while the calling coroutine is suspended: the
callback must not touch what the coroutine touches meanwhile, and what it throws is rethrown to the caller once the
call has ended. Cancellation is checked between two chunks and never inside one — a chunk handed over is complete —
and ends the call with `OperationCanceledException`, as every generation does.

## The transport

The transport (`lib/infra/http`, shared with the transcriber and the image generator) is hardened against the endpoint
as well:

- the response body is capped at 1 MiB after transparent decompression — a larger one is a short write, so
  `CURLE_WRITE_ERROR` and `http_unavailable`, instead of an allocation a small compressed body can inflate without
  bound, which would have ended in a `bad_alloc` inside libcurl's C write callback;
- every `curl_easy_setopt` is checked;
- the `Content-Type` is the caller's (a multipart body names the boundary its parts were built with);
- the handle is forced direct (`CURLOPT_PROXY ""` with `NOPROXY "*"`), because libcurl reads `http_proxy`/`ALL_PROXY` on
  its own and the process names no proxy for the model transport;
- `post_stream` is the same call with the body handed to a reader as it arrives: a 2xx body piece by piece, any other
  status buffered whole for the caller as `post` returns it, under the same 1 MiB ceiling. The first-chunk and idle
  deadlines have no libcurl option, so the transport keeps them itself on an injected clock from libcurl's progress
  callback, which a blocking perform calls about once a second — the resolution of the two;
- `get` is the second verb, for a server that answers a request for a document rather than a reply to a POST — a job's
  status, the file a job produced: no body and no media type, the answer read whole under the same ceiling unless the
  request names its own, which the image download does at 20 MiB;
- a request that asks for it refuses a non-public address at connect — the IPv4 ranges the address rule refuses as
  literals, and the IPv6 ranges that are the connect gate's own, the address rule refusing every IPv6 literal by its
  bracket: `refuse_non_public_addresses` installs libcurl's open-socket callback, which judges every address the
  name resolved to — the loopback, private, link-local and unspecified space, the IPv4-mapped spellings inside IPv6
  included — and answers `CURL_SOCKET_BAD` for one, so the host's own network is never dialled, whatever the name was;
  when the callback refused an address and the call failed as a connection that could not be made, the call ends as
  `http_unavailable` with the fixed message `a non-public address` — any other outcome keeps libcurl's own reason —
  which is how a caller tells it from a public address that was down. The address is read by family and by the length
  libcurl vouches for, and the decision fails closed; the operator-named hosts leave the flag unset, because they are
  private on purpose.

`infra::http::SseReader` turns those bytes into server-sent events: a line is ended by LF (a CR before it is CRLF), a
line that starts with a colon is a comment, a blank line dispatches the event's `data:` lines joined with newlines, and
`event`, `id` and `retry` are read past. A line or a UTF-8 sequence cut between two reads waits for the rest; nothing is
cut before the line's own end. What a `data` payload means is the client's.

The `usage` token counts are clamped to `int32` after a type check rather than narrowed by `get<int32_t>()`, which
`static_cast`s: a count past the type would arrive as a negative number that the log and the metric then carry as fact.

The validator answers with a reply or an `Error`, never an exception, whatever the envelope.

## What the client logs

The logs carry the trace, the resolved provider's name, the HTTP status or error code, the attempt, the prompt and
completion token counts and the call count (`llm: completion ok` at Debug, `llm: rejecting completion` / `HTTP
<status>` / `transport failed` at Error, `transient failure … retrying` at Warn, `llm: provider fallthrough` at Warn
naming the failed and next provider, `provider daily cap reached` at Warn when a cap skips an entry, and the one
`Warn` `provider response has no usage` or `provider usage not stored` when the accounting block is absent or its
write fails; `brain: llm reply` with the turn's rounds and calls at Info; a stream adds
`llm: stream ok` at Debug with its chunk count and `llm: stream failed` at Error with its code, and the turn's
delivery adds `brain: reply delivered` at Info with its piece count and its status, `brain: reply stopped` at Warn
when a stream fails behind its first piece). The message names what was wrong, never the content — a whole reply or a
piece of one streamed — a tool's arguments or a tool's result.

Every completion is also one `llm_requests_total{status}` increment and one `llm_generation_latency_seconds`
observation, reported by the loop with the same code the log carries. Each provider it reached is one
`llm_provider_requests_total{provider,status}` sample, recorded by the fallthrough loop; each successful call's
reported tokens add to `llm_provider_tokens_total{provider}`, and a daily-cap skip is one further
`llm_provider_skipped_total{provider,reason="daily_cap"}` sample
([RUNTIME § Health endpoint](RUNTIME.md#health-endpoint)).

The composition root wraps that one client in `brain::TracingLlmClient`, so each `generate` is also one metadata-only
step in the turn journal; the handler is unchanged and the wrapper's writer is fail-open
([Runtime § Turn traces](RUNTIME.md#turn-traces)).

## Embeddings

`ILLMClient::embed` walks `llm.embedding_providers` in index order, one attempt per provider with a 2 s connect and a
10 s total deadline, on its own two worker threads. The request names the resolved provider's model, and the answer's
size is pinned against that provider's `dimension` when one is configured — a different size is
`embedding_dimension_mismatch`, a counted skip, never a comparison. The returned model is the resolved provider's
model, which labels the stored vector; a fallback with another model or size therefore writes a space the store keeps
separate, and the older provider's rows stay invisible until re-embedded
([MEMORY.md § Recall](MEMORY.md#recall)). A failed provider is followed by the next on the same triggers as a chat
call, with no retry inside a provider; an exhausted list returns its last existing error.

## Reranking

`ILLMClient::rerank` is the adapter's third server: `POST <llm.rerank_endpoint>/rerank` with the Jina shape — the
configured `llm.rerank_model`, the query and the `documents` array of candidate texts. The answer's `results` array
must carry exactly one finite `relevance_score` for each text and cover every index once; the scores are returned in
input order, so the caller — `brain::TurnPipeline` — reorders the top sixteen cosine candidates, breaks ties by cosine
then message id, and expands at most the final eight ([MEMORY § Recall](MEMORY.md#recall)). The call has its own two
worker threads, a 2 s connect and a 10 s total deadline, and no retry; a failed or refused call maps to the same codes
as a completion, and the caller keeps cosine order. The query, the candidates and the scores never appear in a log or
a label. An unset `llm.rerank_endpoint` is the off switch and the caller makes no request.

## Structured side calls

Two more schemas travel the same way, and the client validates only that each answer is one JSON object, which it hands
back in `GenerateResponse::text` for `brain::TurnPipeline` to range-check:

- `facts` sends `{facts: [{key, value, confidence}]}` — at most three facts, a key of at most 64 characters, a value of
  at most 512, a confidence in 0..1 ([MEMORY.md § Facts](MEMORY.md#facts));
- `mood` sends the reply's proposal, `{valence_delta, arousal_delta, energy_delta}`, three numbers in −1..1
  ([MEMORY.md § Mood](MEMORY.md#mood));
- `photo_prompt` sends the photo tool's engineered prompt, `{prompt, negative_prompt}`, each at most 2,000 code points,
  and `photo_verdict` its judgement of a picture, `{accepted, fix}` with a `fix` of at most 600 characters
  ([§ Drawing: the photo](#drawing-the-photo)).

A request may also carry its own `bound` — a deadline, a retry count and an output reserve — which narrows the
configured 45 s, two and 1,024 and never widens them; the extraction's is 10 s and one retry, the proposal's 10 s, no
retry and 64 tokens.

## Hearing: the speech client

`infra::speech::SpeechTranscriber` answers `core::media::ITranscriber`: one `multipart/form-data` POST to
`<media.transcription.endpoint>/v1/audio/transcriptions`, with:

- a `model` part (`media.transcription.model`);
- the caller's `language` when it has one;
- the note's bytes as the `file` part named `voice.<subtype>` — a mime that could end a header line is sent as
  `application/octet-stream` instead, so nothing from the message becomes a second header or a path.

The boundary is the note's own digest, so it cannot appear inside the audio; the digest is also the cache key and the
only part of a note a log may ever name.

The deadline is a 2 s connect and 20 s in total, and at most one retry after 250 ms, under the LLM client's rule: a
transient failure (no answer, 408, 429, 5xx) is repeated once, a timeout or any other 4xx is not.

A non-2xx status, a body that is not one JSON object or one without a `text` is `transcription_fail` (902); so is an
empty note, which is refused before any request.

Each request is one `transcription_requests_total{status}` increment and one `transcription_latency_seconds` observation
— `ok`, `error` or `timeout`, and a cache hit moves neither because it makes no call. Transcripts are cached by the
SHA-256 of the model and the bytes, 1,000 entries or 64 MiB of the audio they stand for, oldest evicted first, in a
store of its own and not Seeing's ([RUNTIME § Health endpoint](RUNTIME.md#health-endpoint)).

## Speech: the synthesizer

`infra::speech::WyomingTtsClient` answers `core::media::ITTSClient` against the Piper container the Compose graph
pins ([DOCKER § Profiles](DOCKER.md#profiles)). The image serves Wyoming over TCP and no HTTP, so the client is the
one adapter that does not go through `infra/http`: it opens one `platform::TcpStream` per request, on its single
worker thread, and closes it when the note is made. The engine stays behind the interface — another local voice that
speaks Wyoming is a new service container and no change to a caller.

The protocol is the reference client's. A request is one event: a header line `{"type":"synthesize","data_length":N}`
followed by N bytes of JSON — `{"text": …}`, plus `{"voice": {"name": …}}` when the request names a voice, an omitted
voice meaning the one the service started with. The service answers `audio-start`, then `audio-chunk` frames, then
`audio-stop`, each a header line carrying `data_length` and `payload_length` followed by that many bytes of data and of
payload; a chunk's payload is raw 16-bit mono PCM at the voice's recorded rate (`ru_RU-dmitri-medium` records at
22,050 Hz), least significant byte first. The first `audio-stop` ends the note; an `error` event ends the request.

Before any connection is opened the request is checked, and a refusal is `media_unsupported` (904) with no counter
moved: the text must be non-empty and at most `voice.max_chars` code points, a voice name a bounded word without a
control byte, and the speed a finite number in 0.5–2.0. Everything after that is one code, `tts_synthesis_fail` (909),
and nothing is retried — a synthesis is seconds long, so a second attempt is a worse answer than the first error: no
connection within 2 s, a frame this client cannot read, the service's `error` event (its class name alone — its text
may quote what it was asked to say), audio that is not 16-bit mono or that changes shape, a frame that names a length
this client does not read, or a read that outlives the deadline. The deadline is 120 s for the whole exchange, because
Piper speaks at about its real-time factor on one core; a request it ends is counted `timeout` apart from the rest.

The PCM is encoded in process, with libopus and libogg, so the release binary needs no external encoder. The samples
are resampled to 48 kHz by linear interpolation and read `speed` times faster than recorded — the sample rate is the
only lever on pace an engine with no speed setting leaves, so a faster voice is also a higher one. The encoder makes
20 ms packets at 24 kbit/s in the voice mode, and the container follows RFC 7845: the `OpusHead` page alone, with the
encoder's pre-skip and the 48 kHz input rate; the `OpusTags` page alone, with libopus's version as the vendor and no
comment, since the text of a note is nobody's business but the husband's; then the audio, each page's granule the
samples encoded so far, the last page marked end of stream. Before it leaves, the adapter walks the pages itself — the
capture pattern, the version, every checksum, the page order, one stream, the two header packets, audio after them,
the end-of-stream flag — and a container that fails any of it is `tts_synthesis_fail`, never a note.

The same words are synthesized once. With `voice.cache_dir` set, the connection first writes a `describe` event and
reads the `info` the service answers, which names its TTS program's version (`2.5.5` for the pinned image — the one
line of it that changes when the engine is replaced; the voices it lists carry no version of their own). The key of a
note is the SHA-256 of the engine, that version, the voice, the speed and the text, as one JSON array: the voice and
the text trimmed of the whitespace at their ends, the speed in its shortest decimal — and nothing about who asked, so
no trace id, chat id or secret can reach a file name. The directory holds one file per note, named by the key, under
`voice.cache_max_entries` and `voice.cache_max_bytes`, the oldest written evicted first by each file's write time,
which is what survives a restart; a note bigger than the byte bound is not kept, rather than evicting everything for
it. A note is written to a temporary file and renamed into place, so a crash leaves no half-written entry — a
temporary file is no entry. A note read back is checked to be the container it was stored as, and one that is not is
a miss, dropped. Every failure of the cache — no version had, a note not read, a note not kept — is one `Warn` under
`tts_cache_error` (910) and the request goes on uncached: never a failed reply, never a retry.

A read waits a slice at a time, and between two slices the client looks at its cancellation token and its deadline: a
shutdown is noticed at the next slice, and the request ends with the ordinary cancellation exception. The token is
read before every frame too, and once more after the blocking synthesis has answered: a service that streams its chunks
steadily never hands the client an empty read, so a cancelled synthesis stops at its next chunk rather than at its
`audio-stop`, and a cancel that lands on the stop's last byte is honoured before any counter moves or a note is
returned — the resumed coroutine reads its token and nothing else, since the client may already be destroyed. The
connection's own error is the OS's message under the client's code.

Each request is one `tts_requests_total{status}` increment and one `tts_latency_seconds` observation — `ok`, `error`
or `timeout`, the connection, the speech and the encoding included; a request refused before any connection moves
neither, and a note answered from the cache moves `tts_cache_hits_total` alone — no request, no latency. The cache's
`tts_cache_bytes` is what its directory holds, read when the client is built and set again after every note it keeps,
evicts or drops. A log line names the trace, the character count, the rate, the byte count and a key's digest: never
the text, never a byte of the audio, never the service's own words.

## Speech: the record_audio tool

`record_audio` — `tools::RecordAudio`, one provider of `domains/tools` — is the synthesizer's one caller, and the one
tool whose call waits for its work: a synthesis is seconds, inside the call's 10 s deadline, so the turn is told the
note exists (`{"ok":true}`) and the model is told not to write the same words as text. A synthesis that outlives that
deadline all the same is the executor's `tool_timeout`, and the note that arrives after it is dropped, never published.
The tool is registered only while `voice.enabled` is on — the root builds no synthesizer otherwise — so the catalog is
the set that can answer, and the model cannot ask for a voice that is not there.

**The gate.** `RULE-CONTENT-08`, the photo's: the call is authorised by the sender's identity from the message and never
by its text, so only a call whose `sender_user_id` is `telegram.husband_user_id` reaches the synthesizer. A contact's
request, and a proactive turn (which carries no sender), are refused with the rule named, as an error result the model
reads (`tool_unavailable`), and nothing is made.

**The text.** `{"text": "…"}`, non-empty and at most `voice.max_chars` code points — the synthesizer's own bound,
checked by the tool first, so the refusal is the model's to read (`tool_arguments_invalid`) and no connection is opened
for it. The words go to the service as the model wrote them: no mark-up, nothing trimmed inside, a line break a pause.

**The note.** One `synthesize` to `ITTSClient` with the configured voice (none named: the service's own) at the recorded
pace; a note the cache kept comes back from it, and a miss is synthesized and kept
([§ Speech: the synthesizer](#speech-the-synthesizer)). What comes back leaves as one
`SendVoiceCommand{trace_id, chat_id, text, audio}` — the words for the record, the bytes for the chat
([EVENT_FLOW § 4. The channel executes the reply](EVENT_FLOW.md#4-the-channel-executes-the-reply)). A synthesizer that
cannot answer is its own code (`tts_synthesis_fail`, `media_unsupported`, a call outliving its deadline `tool_timeout`):
one `Error` line by the executor and an error result the model reads — never a failed turn, and the text reply goes
on. A note is dropped once its call is over: the executor has already answered `tool_timeout`, or a shutdown has
cancelled the turn, and the tool reads its token before it publishes — the rule every handler follows — so a late
synthesis is one clear failure to the model and never a second voice note. The cache's failures never reach the tool:
each is one `Warn` inside the client and an uncached note.

**What the tool logs.** `tools: voice note ready` at Debug, with the trace and the note's bytes — or, for a note
dropped after its call ended, `tools: voice note dropped` with the same two; a refusal or a failure through the
executor's one line, with the trace, the tool and the code. Never the words, never a byte of the note.

## Seeing: the describer

`infra::llm::LlamaDescriber` answers `core::media::IImageDescriber` against the primary chat provider's server — the
one llama.cpp instance that loads the reply model and its vision projector, so Seeing adds a requester and no service
([DOCKER § Profiles](DOCKER.md#profiles)). One `POST` to that provider's documented `/v1/chat/completions` whose single
user turn is two content parts:

- `{"type": "text", "text": <prompt>}` — the describer's instruction (the adapter's own; part of the cache identity);
- `{"type": "image_url", "image_url": {"url": "data:<mime>;base64,<bytes>"}}` — the image as a base64 data URI. A
  mime that could confuse the URI (a control byte, a quote, a comma or a semicolon) is sent as
  `application/octet-stream`, which the server sniffs from the bytes.

The model is `media.vision_model`, or the primary chat provider's model when that is empty; the sampling is
`temperature 0.2`, `max_tokens 1024`, no schema, no tools. The describer has its own retry and no provider
fallthrough. The deadline is a 2 s connect and 30 s in total, and at most one retry after 250 ms, under
the same transient rule as Hearing. A non-2xx status, a body that is not one completion with a text, or a turn cut by
`max_tokens` is `vision_fail` (903); an empty image is `media_unsupported` (904), refused before any request.

The answer is cut to `media.description_max_chars` code points — never inside one — at the adapter, the last place the
bound can be, and the cut text is what is cached.

Each request is one `vision_requests_total{status}` increment and one `vision_latency_seconds` observation — `ok`,
`error` or `timeout`; a cache hit and a refused empty image move neither. Descriptions are cached by the SHA-256 of the
model, the prompt and the bytes, 1,000 entries or 64 MiB of the images they stand for, oldest evicted first, in a store
of its own and not Hearing's.

## Drawing: the character brief

`infra::character_spec::CharacterSpec` answers `core::ICharacterSpec`. The character specification —
`tools/ComfyUI/character_spec.md`, one file in the tree — is read when CMake configures, into a generated header, and
compiled into the module: the binary carries the text, no run opens a path and no setting names one, and a checkout
without the file fails the configure. The composition root injects what `create_character_spec()` returns into `take_photo`, which asks
for a brief for every picture ([§ Drawing: the photo](#drawing-the-photo)).

**The grammar.** Every `## ` section of the file is one block, and its `* **Index:**` line is the machine-readable half:
`core`, or `scene · tags: …`. A brief is the `# ` title and then its sections in file order, each the heading over its
prose — the Index line is for the parser, and so is everything before the first heading but the title, the comment
addressed to whoever edits the file.

**The selection.** `assemble(scene)` takes the request's wording and the conversation around it, and answers the core
sections plus the scene sections whose tags the wording contains — lowercased on both sides, the Cyrillic block
included, and matched as substrings, so the file lists the word forms a request uses. When no tag matches, every scene
section is in the brief: which modules the scene needs is not known, and none is left out.

**The bound.** A brief is at most 2,000 tokens, by the prompt budget's estimate of one token per three UTF-8 bytes
([MEMORY § Prompt budget](MEMORY.md#prompt-budget)). Over it a scene section goes, the last in the file first, and a
core one never does — the core alone may exceed the bound, and still names the face. The shipped specification is under
the bound whole, so it is for one that grows.

**What it logs.** `character_spec: read N sections` at Debug when the text is read, and `character_spec: brief
assembled` at Debug for every brief, with its core, scene and dropped counts and its token estimate. A text the module
cannot read — a section with no Index line or two, a line that names neither role, a `scene` line with no tag, no
`## ` heading — is one `Warn`, naming the section when there is one, and the whole text from then on: the brief loses
its focus and a picture is still made. An identity core over the bound on its own is one `Warn` the same way. No line
at any level carries the wording or the brief — nothing of the text but a heading the module could not read.

**What pins this contract.** `lib/infra/character_spec/tests/character_spec_brief_test.cpp` pins the shape of a brief
against the whole string, the embedded file read with every section in a role, the core in every brief, a wardrobe
scene, a no-match scene and the case fold of each Cyrillic run; `character_spec_read_test.cpp` the bound against the
literal, its drop order, a core over the bound, every unreadable Index line and the one `Warn` it costs, and a file
saved with CRLF line endings or a byte order mark.

## Drawing: the image generator

`infra::comfy::ComfyClient` answers `core::image::IImageGenerator` against the deployed ComfyUI
([DOCKER § Profiles](DOCKER.md#profiles)). A request names a versioned workflow template and carries a prompt, an
optional negative prompt and an optional seed; it gets one PNG of at most 1024×1024 pixels or an `Error`, and never
sees a socket, a job id or JSON (`RULE-RATE-10`).

**The template.** A template is a file of ComfyUI's API format under `image.workflow_dir` — the versioned workflow
directory the deployment names — named `<workflow>.json` for the request's `workflow`, a plain name of at most 64
characters. It is read on every request, so a new version is used by the next picture without a restart, and nothing
else builds a graph: the caller supplies three values and no nodes. Three
placeholders are filled and no other is allowed — `{{prompt}}` in the text input the positive prompt belongs to, which
a template must hold; `{{negative_prompt}}` where a template encodes a negative one, as a Flux graph does not; and
`{{seed}}`, written as text and sent as a number, in every sampler's seed. A request that carries no seed gets one of
the client's own drawing.

**The allowlist.** The filled graph is checked before anything is submitted, node by node and input by input: a class
this client admits and only the inputs named for that class. The classes are the core text-to-image stack — a
checkpoint or separate UNet, CLIP and VAE loaders, an optional LoRA, the text encodes, Flux's guidance and its zeroed
negative, a sampler shift, an empty latent, `KSampler`, the decoder and `SaveImage`; nothing that reads a file of its
own (`LoadImage`), changes a picture's size (any scaler), saves elsewhere (`PreviewImage`) or comes from a custom
package is admitted. A link must name a node of the template; every width and height is a number in 64..1024 pixels; a
batch is 1; a seed is a whole number of 0 or more; a prompt is at most 2,000 code points; the saver's prefix and every
model file name are plain names. The graph must hold exactly one `SaveImage`: its node is the one the job's picture is
read from.

**The job.** `POST /prompt` with `{"prompt": <graph>, "client_id": "smlq_sfw"}` answers a prompt id, taken only when it
is shaped like one because it goes into a path, and its `number`, the job's place in the queue, is taken, when present,
only as a whole number that fits and, absent, as 0 — anything else is refused as `comfy_job_fail` (905). The job is
then followed by `GET /history/<prompt_id>` about once a second. An empty history is a job still queued or running; a
`status_str` of `error` is `comfy_job_fail` (905); one of `success` must name, for the saver node, exactly one image of
type `output` whose file name is a plain PNG name and whose subfolder is a plain path, or the answer is
`comfy_output_invalid` (906). The file is fetched with `GET /view?filename=…&subfolder=…&type=output` — both values
percent-encoded, the type fixed, under a 20 MiB cap — and taken only as a PNG whose own header declares neither side
over 1024 pixels. A poll ComfyUI does not answer is asked again: a server that is rendering is slow to answer its own
API, and one failed ask is not a failed job.

**The caps.** At most one job runs at a time for the whole process — one per chat, and stricter — and at most four are
started inside any hour. A request past either waits for its turn, counted in `image_job_queue_depth`; only the job's
deadline or a shutdown ends a wait. The deadline is ten minutes from the request to the picture, the wait included:
past it the job is cancelled and purged at ComfyUI — `POST /queue` with `{"delete":["<id>"]}`, then `POST /interrupt`
with `{"prompt_id":"<id>"}` — and answered `external_timeout` (907); a shutdown gives a submitted job up the same way
and throws. A server built before the interrupt took an id interrupts whatever runs, which behind the one-job gate is
only ever this job. Nothing is retried: a second job would be a second picture.

**The picture.** The client writes it to `image.output_dir` as `photo_<trace_id>.png`, in a directory made owner-only
on first use, and answers its path — for the channel to upload, never for Brain to read — and its bytes, for a check
made against it. `take_photo` is its one caller ([§ Drawing: the photo](#drawing-the-photo)).

Each request is one `image_generation_total{status}` increment — `ok`, `job_fail`, `output_invalid` or `timeout` — and
one `image_job_latency_seconds` observation, its wait included; a request that shutdown cancelled throws and moves
neither. `generated_media_bytes{kind}` is served with its `image` series and is moved by the channel when it delivers a
picture into a chat ([EVENT_FLOW § 5](EVENT_FLOW.md#5-the-channel-publishes-what-was-sent)), not by the generator.

**What the client logs.** `comfy: job submitted` and `comfy: picture taken` at Debug, with the trace, the prompt id,
the byte count and the picture's size; `comfy: job waiting for its turn` at Debug; `comfy: job failed` at Error with
the trace and the code; `comfy: job timed out` — in the queue or after its submission — and `comfy: could not give the
job up` at Warn. A refusal names the rule a template broke, by node and input, and never a value: no line at any level
carries a prompt, the bytes, the graph or a model file name.

## Drawing: the photo

`take_photo` — `tools::TakePhoto`, one provider of `domains/tools` — is the generator's one caller. A call is
`{"scene": "…"}` with an optional `style` of `casual`, `portrait` or `romantic`, and it answers at once: the turn is
told the photo is rendering (`{"ok":true,"status":"rendering"}`) and writes its reply, while the job runs on the pool for
as long as the picture takes — a render is minutes behind a lane that answers one conversation at a time, so nothing in
the tool loop waits for it. The job outlives the turn, and the executor's `stop()` is what ends one still running at
shutdown ([RUNTIME § Startup and shutdown](RUNTIME.md#startup-and-shutdown)).

**The gate.** `RULE-CONTENT-08`: the call is authorised by the sender's identity from the message and never by its text —
whether a scene is explicit is not the tool's to judge — so only a call whose `sender_user_id` is
`telegram.husband_user_id` goes on. A contact's request, and a proactive turn (which carries no sender), are refused
with the rule named, as an error result the model reads (`tool_unavailable`), and nothing is made. The tool is registered
only when the character spec, the generator and the describer are all present: with vision off there is nothing to judge
a picture by, and the catalog is the set that can answer.

**The brief and the conversation.** The job asks `ICharacterSpec::assemble(scene + " " + style)` for the brief and the
store for the chat's newest eight messages, each cut to 160 code points and read oldest first; a store failure is one
`Warn` and the prompt is engineered without them.

**The engineering.** One side call with the `photo_prompt` schema over an instruction, the brief, the conversation and
the request: the model writes the two prompts the generator takes — the identity core in every prompt, the scene modules
the request needs, the mirroring rules applied literally — each cut to the generator's 2,000-code-point bound. The bound
is the reply's 45 s with one retry and 1,024 tokens.

**The picture, the description, the verdict.** The picture is generated from `portrait_v1`, the one template this build
asks for, with a seed of the client's own per attempt; it is described once under the tool's instruction — an inventory
in the specification's terms, the sides as the viewer sees them, which is what the verdict reads against the mirroring
rules — and a second side call, the `photo_verdict` schema (20 s, one retry, 256 tokens), judges the description against
the brief and the request. An accepted picture is the one delivered: one `SendPhotoCommand` with the generator's path and
no caption
([EVENT_FLOW § 4. The channel executes the reply](EVENT_FLOW.md#4-the-channel-executes-the-reply)). A rejected one
re-engineers the prompt — the next engineering call reads the description and the correction — for at most three
pictures per job; a job that never passes is `photo_rejected` (908), one `Error` line, and nothing is sent. A generator
failure ends the job at once with its code, and nothing is retried: a second job would be a second picture. A describer
or a judge that cannot answer is one `Warn`, and the picture is sent as generated — the check is the picture's quality
gate, not a condition for sending one. Each attempt is a job to the generator, so its caps (`RULE-RATE-10`) count it.

**What the tool logs.** `tools: photo job started`, `prompt engineered`, `photo judged`, `photo attempt` and `photo job
cancelled` at Debug, `tools: photo ready` at Info with the attempts it took; `photo not described` and `photo not judged`
at Warn; `photo job failed` at Error with the trace, the attempts and the code, and `photo job ended in an exception`
at Error. The model's `fix` correction reaches only `tools: photo verdict` at Trace, so it is absent from the default
Info log and is meant for a local diagnosis. Every other line carries the trace and nothing else of the job: never the
prompt, the negative prompt, the brief, the description, the path or the bytes.

## What pins this contract

`lib/infra/speech/tests/speech_test.cpp` pins the multipart request field by field, both deadlines, the retry and its
two refusals, the cache identity, the counters — and that no log line carries the note or its text — through a scripted
transport, and `transcript_cache_test.cpp` the digest and both bounds.

`lib/infra/llm/tests/llm_test.cpp` pins the plain-text request, the tools request, the assistant/tool replay, the
invoke recovery and the mood request field by field and every retry and rejection path through a scripted
transport,
`provider_caps_test.cpp` the daily-cap skip, day rollover on the injected clock, accumulation and integer cost
arithmetic, the failed write, the all-exhausted path and the missing-usage `Warn`, and `facts_schema_test.cpp`
the facts request, its schema, the one-JSON-object rule and the bound. `stream_test.cpp` pins the streamed reply the same
way — the three deadlines and `stream true`, a body cut anywhere and assembled delta by delta, the sentinel, the cut
turn, each code a failure maps to, the bound held while the text streams, the body ceiling, cancellation between
chunks, a callback that throws, and that no log line carries the text; `lib/infra/http/tests` pins the event framing
itself and the transport's decision between the two deadlines, and `llm_completion_stream_fuzz` drives the framing and
each chunk's JSON with arbitrary bytes ([FUZZING](FUZZING.md#targets)). The WireMock double
([LOCAL](LOCAL.md#test-double-for-http-services)) speaks the same protocol over a real socket, for a run against a
server.

`lib/infra/comfy/tests/workflow_test.cpp` pins the template contract — the three placeholders, the allowlist, and the
link, side, batch, seed and prompt bounds; `job_api_test.cpp` the submission, the history's outcomes and the output it
may name, the view query and the picture's header; `job_gate_test.cpp` the two caps and the wait; and `comfy_test.cpp`
with `comfy_caps_test.cpp` the client end to end through a scripted transport — the conversation of one job, every
failure and its code, the cancel, the counters, and that no log line carries the prompt, the picture or the graph.
`comfy_workflow_fuzz` and `comfy_job_fuzz` drive the template and the server's answers with arbitrary bytes
([FUZZING](FUZZING.md#targets)). The double speaks none of it: it answers no ComfyUI route.

`lib/infra/speech/tests/tts_test.cpp` pins the synthesize frame byte for byte, the note read back through a scripted
connection, the bounds refused before any connection, each frame the client cannot read and its reason, the deadline
and its counter, the cancellation between two reads, at the next frame of a stream that never pauses and after a
synthesis that ran to its end, the describe round trip with a miss kept and a hit read back by the same client and by
the next one, every failure of the cache as one `Warn` and a note sent uncached, and that no log line carries the text,
the audio or the service's words; `speech_cache_test.cpp` the key of a note and its
encoding, both bounds by age, a temporary file that is no entry, a note that is not a container, and a second cache
on the same directory; `opus_encoder_test.cpp` decodes what the encoder made with libopus's own decoder — the speech that went in, at
48 kHz and at the pace asked for — and each damage the container check refuses. `lib/shared/platform/tests` asserts the
socket itself against a loopback listener.

`lib/domains/tools/tests/test_record_audio.cpp` pins the voice tool through the production executor over a real bus:
the husband's request synthesized once and published as one command with the words and the note; the contact's and the
proactive request refused with the rule; an over-long text, a blank one and a key the schema does not name refused
before any synthesis; a synthesis failure as one code and no message; a synthesis that finishes after the call's
deadline as `tool_timeout` and no note, its one `Debug` line naming the dropped bytes; the family that registers the
tool; and that neither the words nor the note reaches a log line.
`lib/domains/channel_tg/tests/test_outbound_voice.cpp` pins the delivery over the production channel and the fake TDLib
client: the one request with the note's file under the session's `outbox`, the delivery published with the words and the
voice kind and its bytes counted, the file gone however the send ends, the empty and the oversized note refused, the
unauthorized channel, the chat's quota and the shutdown's wait.

`lib/infra/llm/tests/photo_schema_test.cpp` pins the two photo request bodies field by field. `lib/domains/tools/tests/
test_take_photo.cpp` pins the gate and the job through the production executor over a real bus: the husband's request
engineered from the brief, the conversation and the request, generated, judged and delivered; the re-engineering against
what a rejected picture showed, three attempts and no fourth; `photo_rejected`; a generator failure and a model failure
as one code and no message; a picture the describer cannot answer for sent as generated; the arguments that start no
job; the family that registers the tool; the stop that ends a job still rendering; and that no prompt, description,
path or byte reaches a log line, with the correction written only at Trace.
