/** @file wyoming_fake.hpp ScriptedConnection, the service's answers and a recorder — the collaborators the synthesis
    tests script */

#ifndef INFRA_SPEECH_TESTS_WYOMING_FAKE_HPP
#define INFRA_SPEECH_TESTS_WYOMING_FAKE_HPP

/* Test support for infra/speech's speaking half. The connection is scripted: what the client writes is kept for the
   case to read back, and what the "service" answers is a byte string handed out in pieces, so the frame reader's
   buffer is exercised by boundaries that fall inside a header, a data block and a payload alike. */

#include "speech/wyoming_tts_client.hpp"

#include "core/telemetry/itelemetry.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::speech::testing {

/* One request's script, kept by the test rather than by the connection: the client drops the connection when the
   request ends, and the case reads the script back afterwards. */
struct Script {
    /* Everything the client wrote, in order. */
    std::string written;
    /* What the service still has to answer. */
    std::string incoming;
    /* How many bytes one read hands out at most: a small number puts the boundaries everywhere. */
    std::size_t piece = 7;
    /* Whether an exhausted script is the service closing the connection (true) or its saying nothing yet (false). */
    bool closes_at_end = true;
    /* A case's hook, run on the worker thread after every read, once that read's answer is settled: where a case
       makes a cancellation land on the read it chooses. */
    std::function<void()> on_read;
    std::atomic<int> reads{0};
};

class ScriptedConnection final : public WyomingConnection {
public:
    explicit ScriptedConnection(std::shared_ptr<Script> script)
        : script_(std::move(script)) {}

    [[nodiscard]] std::expected<void, core::Error> write(std::string_view bytes) override {
        script_->written.append(bytes);
        return {};
    }

    [[nodiscard]] std::expected<std::optional<std::size_t>, core::Error> read(char* buffer, std::size_t size) override {
        ++script_->reads;
        std::optional<std::size_t> got;
        if (!script_->incoming.empty()) {
            const auto count = std::min({size, script_->piece, script_->incoming.size()});
            std::ranges::copy_n(script_->incoming.begin(), static_cast<std::ptrdiff_t>(count), buffer);
            script_->incoming.erase(0, count);
            got = count;
        } else if (script_->closes_at_end) {
            got = 0;
        }
        if (script_->on_read) script_->on_read();
        return got;
    }

private:
    std::shared_ptr<Script> script_;
};

/* One Wyoming event in the form the reference service writes it: a header line with the byte counts, then the data
   and the payload. */
[[nodiscard]] inline std::string frame(const std::string& type, const nlohmann::json& data,
                                       std::string_view payload = {}) {
    const std::string body = data.dump();
    nlohmann::json header{{"type", type}, {"version", "1.7.0"}};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    if (body != "null") header["data_length"] = body.size();
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    if (!payload.empty()) header["payload_length"] = payload.size();
    return header.dump() + "\n" + (body == "null" ? std::string{} : body) + std::string{payload};
}

/* The service's whole answer to describe: one info event naming its one TTS program and the version of it. The
   reference Piper's also lists every voice it could download — some 90 KiB of JSON — which the client skips as data;
   the program's version is its package version, and the voices carry none of their own. */
[[nodiscard]] inline std::string describe_answer(std::string_view version) {
    const nlohmann::json program{
        {"name", "piper"}, {"installed", true}, {"version", version}, {"voices", nlohmann::json::array()}};
    return frame("info", {{"tts", nlohmann::json::array({program})}});
}

/* The describe event as the reference client writes it: a header line and no data. */
[[nodiscard]] inline std::string describe_frame() {
    return nlohmann::json{{"type", "describe"}}.dump() + "\n";
}

/* A sine wave as 16-bit mono PCM, least significant byte first, the way the service's chunks carry it. */
[[nodiscard]] inline std::string pcm_of_sine(double frequency, std::int32_t rate, std::size_t samples,
                                             double amplitude) {
    std::string pcm;
    for (std::size_t n = 0; n < samples; ++n) {
        const auto value = static_cast<std::int16_t>(
            std::lround(amplitude * std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(n) /
                                             static_cast<double>(rate))));
        pcm.push_back(static_cast<char>(static_cast<std::uint16_t>(value) & 0xffU));
        pcm.push_back(static_cast<char>((static_cast<std::uint16_t>(value) >> 8U) & 0xffU));
    }
    return pcm;
}

/* The service's whole answer to one request: audio-start, the chunks of `pcm` in the given shape, audio-stop. */
[[nodiscard]] inline std::string audio_answer(std::int32_t rate, std::string_view pcm, std::int64_t width = 2,
                                              std::int64_t channels = 1, std::size_t chunk_samples = 8192) {
    const nlohmann::json format{{"rate", rate}, {"width", width}, {"channels", channels}, {"timestamp", nullptr}};
    std::string answer = frame("audio-start", format);
    for (std::size_t offset = 0; offset < pcm.size(); offset += chunk_samples * 2) {
        answer += frame("audio-chunk", format, std::string_view{pcm}.substr(offset, chunk_samples * 2));
    }
    return answer + frame("audio-stop", {{"timestamp", nullptr}});
}

/* What became of every request, as the telemetry interface was told. */
class Recorder final : public core::ITelemetry {
public:
    std::vector<core::TtsStatus> requests;
    std::size_t latencies = 0;
    std::size_t cache_hits = 0;
    /* Every value the bytes gauge was set to, in order: the last is what it reads now. */
    std::vector<std::size_t> cache_bytes;

    void tts_request(core::TtsStatus status) override { requests.push_back(status); }
    void observe_tts_latency(std::chrono::duration<double>) override { ++latencies; }
    void tts_cache_hit() override { ++cache_hits; }
    void set_tts_cache_bytes(std::size_t bytes) override { cache_bytes.push_back(bytes); }
};

/* Whether one synthesis ended by its cancellation rather than by an answer. Asserted by hand: `std::rethrow_exception`
   is `[[noreturn]]`, so the statement a Catch2 macro expands after the call is unreachable code (MSVC C4702, an error
   under /WX). */
template <class Task>
bool ended_by_cancel(Task& task) {
    try {
        [[maybe_unused]] const auto result = task.result();
    } catch (const aw::tpl::OperationCanceledException&) {
        return true;
    }
    return false;
}

} // namespace aw::smlq_sfw::infra::speech::testing

#endif // INFRA_SPEECH_TESTS_WYOMING_FAKE_HPP
