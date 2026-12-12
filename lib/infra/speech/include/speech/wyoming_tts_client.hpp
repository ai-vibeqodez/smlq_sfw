/** @file wyoming_tts_client.hpp WyomingTtsClient — core::media::ITTSClient over the Wyoming protocol: one TCP
    connection per request, a synthesize event in, audio-chunk frames out, and the OGG/Opus note encoded in process */

#ifndef INFRA_SPEECH_WYOMING_TTS_CLIENT_HPP
#define INFRA_SPEECH_WYOMING_TTS_CLIENT_HPP

/* The speaking half of the speech service, beside the transcriber in this module: the Piper container the Compose
   graph pins speaks Wyoming over TCP, not HTTP, so the client opens a connection per request, writes one synthesize
   event, reads the audio-start, the audio-chunk frames and the audio-stop, and hands the PCM to the in-process
   encoder. The engine stays behind core::media::ITTSClient: another local voice that speaks Wyoming needs a new
   service container and none of the callers to change. The client owns one worker thread, the connection runs on it,
   and the composition root is the only place that names it. */

#include "core/config/address.hpp"
#include "core/media/imedia.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "http/http_worker.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::speech {

struct WyomingTtsOptions {
    /* Where the service listens: `voice.endpoint`. */
    core::TcpEndpoint endpoint = core::TcpEndpoint::parse("tcp://tts:10200").value();
    /* The most text one request carries, in code points: `voice.max_chars`. A longer one is refused, never cut. */
    std::uint32_t max_chars = 1000;
    std::chrono::milliseconds connect_timeout{2000};
    /* The whole synthesis — connection, speech and encoding — must end within this. Piper speaks at about its
       real-time factor on one core, so a note of a minute of speech is a minute of waiting (docs/LLM.md § Speech:
       the synthesizer); past it the note is late whether or not it would have come. Nothing is retried. */
    std::chrono::milliseconds deadline{120000};
};

/* The byte stream one request speaks over: the client's own picture of a connection, so the protocol is written and
   read the same way whether a TCP socket or a scripted test double is under it. */
class WyomingConnection {
public:
    virtual ~WyomingConnection() = default;
    /* Sends all of `bytes`, or the error that stopped it. */
    [[nodiscard]] virtual std::expected<void, core::Error> write(std::string_view bytes) = 0;
    /* Waits up to one slice for some bytes: nullopt when none arrived (the caller looks at its cancellation token and
       its deadline, then tries again), 0 when the service closed the connection, and otherwise how many were copied
       into `buffer`. */
    [[nodiscard]] virtual std::expected<std::optional<std::size_t>, core::Error> read(char* buffer,
                                                                                      std::size_t size) = 0;
};

/* How the client gets the connection a request speaks over: the composition root passes tcp_connections(), a test a
   scripted one. A reason is the client's own to log — never the service's text. */
using WyomingConnectionFactory = std::function<std::expected<std::unique_ptr<WyomingConnection>, std::string>(
    std::string_view host, std::uint16_t port)>;

/* The production connection: a TCP socket opened within `connect_timeout`, read in slices short enough that a
   cancellation is noticed between two of them. */
[[nodiscard]] WyomingConnectionFactory tcp_connections(std::chrono::milliseconds connect_timeout);

class WyomingTtsClient final : public core::media::ITTSClient {
public:
    /* `telemetry` counts each request by its outcome and times it; `clock` is the latency's — the composition root
       passes the steady clock, a test its own. One worker thread is the whole concurrency: a request that arrives
       while another is spoken waits its turn. */
    WyomingTtsClient(WyomingConnectionFactory connections, WyomingTtsOptions options,
                     std::shared_ptr<core::ITelemetry> telemetry,
                     std::function<std::chrono::steady_clock::time_point()> clock);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::media::SpeechResponse, core::Error>>
    synthesize(core::media::SpeechRequest request, aw::tpl::threading::CancellationToken cancel) override;

private:
    /* What the worker thread answers: the note or the error, and whether the deadline is what ended it. */
    struct Outcome {
        std::expected<core::media::SpeechResponse, core::Error> result;
        bool timed_out = false;
    };

    /* The whole exchange and the encoding, on the worker thread. */
    [[nodiscard]] Outcome speak(const core::media::SpeechRequest& request,
                                aw::tpl::threading::CancellationToken cancel) const;

    WyomingConnectionFactory connections_;
    WyomingTtsOptions options_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::function<std::chrono::steady_clock::time_point()> clock_;
    http::HttpWorker worker_{1};
};

} // namespace aw::smlq_sfw::infra::speech

#endif // INFRA_SPEECH_WYOMING_TTS_CLIENT_HPP
