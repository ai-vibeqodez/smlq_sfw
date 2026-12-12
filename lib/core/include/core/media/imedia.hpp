/** @file imedia.hpp ITranscriber::transcribe, IImageDescriber::describe and ITTSClient::synthesize — the
    audio-to-text, image-to-text and text-to-speech queries, with their requests and answers */

#ifndef CORE_MEDIA_IMEDIA_HPP
#define CORE_MEDIA_IMEDIA_HPP

/* The transcriber and the describer as queries on injected interfaces, the same shape as ILLMClient: a handler asks
   for a spoken note's text or an image's description and gets a Transcript, an ImageDescription or an Error, and never
   sees a socket, a URL, a multipart body, a data URI or JSON. The HTTP adapter in infra/speech implements the first
   against the configured speech service; the one in infra/llm implements the second against the reply server's vision
   projector. The third is a command rather than a query: text goes in and a voice note comes out, made by the Wyoming
adapter in infra/speech and never seen as a socket or a protocol frame by the caller. */

#include "core/error.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <expected>
#include <string>

namespace aw::smlq_sfw::core::media {

/* One audio file to turn into text. `bytes` is the file as Telegram delivered it — opaque here, and never logged;
   `mime` is the container's type, which the service needs to pick a decoder; `language` is the caller's hint when it
   has one, and empty means let the service detect it. */
struct AudioRequest {
    TraceId trace_id;
    std::string bytes;
    std::string mime;
    std::string language;
};

/* What was heard. `language` is the service's answer when it names one and empty when it does not — it is useful to
   the prompt only as provenance, so nothing depends on it arriving. */
struct Transcript {
    std::string text;
    std::string language;
};

class ITranscriber {
public:
    virtual ~ITranscriber() = default;
    /* One audio file's text. Transient transport failures are retried inside, at most once, under the adapter's
       deadline; the caller sees the final outcome. Throws OperationCanceledException when `cancel` fires before it is
       ready — a shutdown must not wait out a second 20-second attempt. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<Transcript, Error>>
    transcribe(AudioRequest request, aw::tpl::threading::CancellationToken cancel) = 0;
};

/* One image to turn into a description: a photo, a sticker, or the thumbnail that stands for a video note. `bytes`
   is the file as Telegram delivered it — opaque here, and never logged; `mime` is the type the model server is told
   the bytes are; `prompt` is the describer's instruction, which the adapter bounds and which is part of the cache
   identity, so a changed prompt is a new description. */
struct ImageRequest {
    TraceId trace_id;
    std::string bytes;
    std::string mime;
    std::string prompt;
};

/* What the image shows, in the model's words and bounded by `media.description_max_chars`. Nothing else: the model's
   reasoning, the request and the bytes stay behind the adapter. */
struct ImageDescription {
    std::string text;
};

class IImageDescriber {
public:
    virtual ~IImageDescriber() = default;
    /* One image's description. Transient transport failures are retried inside, at most once, under the adapter's
       deadline; the caller sees the final outcome. Throws OperationCanceledException when `cancel` fires before it is
       ready. An empty `bytes` is refused before any request (`media_unsupported`). */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<ImageDescription, Error>>
    describe(ImageRequest request, aw::tpl::threading::CancellationToken cancel) = 0;
};

/* The slowest and the fastest a voice may speak and still be taken: half and twice the recorded pace. Speed is the
   multiple of the voice's recorded pace, and a request outside the two is refused before any connection is opened. */
inline constexpr double kMinSpeechSpeed = 0.5;
inline constexpr double kMaxSpeechSpeed = 2.0;

/* One text to turn into a voice note. `text` is what the service is told to say — the model's words, cut at
   `voice.max_chars` code points — a longer one is refused, never cut — and never logged; `voice` is the service's
   name for the voice to use, and empty means the one it started with; `speed` is the multiple of the voice's
   recorded pace. Nothing names the caller: two requests with the same three are the same note to whoever answers. */
struct SpeechRequest {
    TraceId trace_id;
    std::string text;
    std::string voice;
    double speed = 1.0;
};

/* The voice note as the channel sends it: `audio` is one OGG/Opus container — opaque here, and never logged — and
   `container` is its media type, which the upload needs. Nothing else: the service's frames, the sample rate it
   answered with and the encoder's settings stay behind the adapter. */
struct SpeechResponse {
    std::string audio;
    std::string container;
};

class ITTSClient {
public:
    virtual ~ITTSClient() = default;
    /* One request's voice note. Nothing is retried: a synthesis is seconds long, so a second attempt is a worse
       answer than the first error. A request the client will not take — no text, text past the bound, an empty
       voice or one with a control byte, a speed outside 0.5-2.0 — is refused before any connection
       (`media_unsupported`), and everything after that fails as `tts_synthesis_fail`: no connection, a frame this
       client could not read, the service's error event, audio of a shape it does not take, a read that outlived the
       deadline, or a container that failed its own check. A note the adapter synthesized before — the same engine,
       voice, speed and text — may come back from its cache rather than the service. Throws OperationCanceledException
       when `cancel` fires before the note is ready — a shutdown must not wait out a synthesis. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<SpeechResponse, Error>>
    synthesize(SpeechRequest request, aw::tpl::threading::CancellationToken cancel) = 0;
};

} // namespace aw::smlq_sfw::core::media

#endif // CORE_MEDIA_IMEDIA_HPP
