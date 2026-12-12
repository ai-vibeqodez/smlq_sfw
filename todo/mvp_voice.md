# MVP Voice

## Goal

The bot sends voice messages in Russian: on a request she synthesizes speech with the deployed Piper voice, encodes it as a Telegram voice note and delivers it through the channel.

## Scope

- A TTS client against the pinned Piper container.
- In-process OGG/Opus encoding.
- A bounded, content-keyed cache and a `record_audio` tool.

## Modules

### Piper client

- `ITTSClient` / `SpeechRequest` / `SpeechResponse` in `core`; implemented in `lib/infra/speech/` (the audio services, with hearing's transcriber) as a Wyoming client over TCP `tcp://tts:10200` — the service [DOCKER § Compose services](../docs/DOCKER.md#compose-services) already pins — speaking the request header and `audio-chunk` frames, not an HTTP endpoint the container does not serve.
- Validate text (non-empty, bounded), voice, and speed 0.5–2.0; request raw mono PCM at the container's sample rate.
- Encode the PCM to OGG/Opus in process (libopus + libogg, added to Conan by this phase; [DEPENDENCIES](../docs/DEPENDENCIES.md) records the license) and validate the encoded container before it leaves the adapter.
- Keep the adapter independent of the engine, so another local voice can replace Piper without changing Brain.

### Cache

- Keyed by the SHA-256 of the normalized voice, speed, text and engine version; capped at 2,000 entries and 2 GiB.
- Writes go through a temporary file and an atomic rename; the key never contains a trace id or a secret.

### Delivery

- The `record_audio` tool of [Tools](../docs/DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query) synthesizes, then publishes the channel's voice-media command; the file is sent as a voice note, not as a document.
- Explicit audio is authorised like explicit photos (the husband's request only, `RULE-CONTENT-08`).

## Observability

- Add `tts_requests_total{status}`, `tts_latency_seconds`, `tts_cache_hits_total` and `tts_cache_bytes`.
- Add `TTS_SYNTHESIS_FAIL` and `TTS_CACHE_ERROR`.
- Never log the synthesized text at info level.

## Technical Decisions

1. Wyoming on TCP, not `POST /v1/audio/speech`: the deployed image is Wyoming-only and the client follows the service it calls.
2. Opus is produced in process, so the release binary needs no external encoder and the container stays a data directory.
3. One voice note per request, with the same cache and the same bounds for everyone; the engine version in the key makes a voice replacement invalidate the cache cleanly.
4. Explicit audio is authorised by the sender's identity, never by the text, exactly like explicit photos (`RULE-CONTENT-08`).
5. A cache write failure is a `Warn` and an uncached send, never a failed reply.

## Target Modules & Interfaces

- **Voice**: `ITTSClient`, `SpeechRequest`, `SpeechResponse`; the adapter in `lib/infra/speech/`.
- **Tools**: the `record_audio` tool in `domains/tools`, with the injected `ITTSClient` of this phase.
- **Channel**: voice-note upload and send through the media command.
- **Config**: `voice.enabled`, `voice.engine`, `voice.endpoint`, `voice.max_chars`, `voice.cache_dir`, `voice.cache_max_entries`, `voice.cache_max_bytes`.
- **Dependencies**: libopus, libogg.
- **Metrics/tests**: protocol frames, speed bounds, encoding container check, cache eviction, atomic write, fallback when the cache fails.

## Success Criteria

- [ ] The bot sends Russian voice messages.
- [ ] The output is a valid OGG/Opus voice note.
- [ ] The cache works, stays inside its bounds and survives a restart.
- [ ] A TTS failure is reported with a code and never blocks a text reply.
