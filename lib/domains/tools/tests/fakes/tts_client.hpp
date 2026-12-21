/** @file tts_client.hpp The synthesizer as a voice case scripts it: every request recorded, every answer scripted —
    a note or a failure — or held until the case lets it answer, as a synthesis that outlives its call */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_TTS_CLIENT_HPP
#define TOOLS_TESTS_FAKES_TTS_CLIENT_HPP

/* Behind `core::media::ITTSClient`: a case writes the answers in the order the tool asks for them and reads the
   requests in the order they came. An exhausted script is a synthesis failure, as a Piper that cannot answer is. */

#include "core/media/imedia.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <atomic>
#include <chrono>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace tools_test {

namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;

struct FakeTts final : core::media::ITTSClient {
    std::vector<core::media::SpeechRequest> requests;
    /* The notes in order; an exhausted script is `tts_synthesis_fail`. */
    std::vector<std::string> notes;

    [[nodiscard]] tasks::Task<std::expected<core::media::SpeechResponse, core::Error>>
    synthesize(core::media::SpeechRequest request, aw::tpl::threading::CancellationToken) override {
        requests.push_back(std::move(request));
        if (notes.empty()) {
            co_return std::unexpected(core::Error{core::ErrorCode::tts_synthesis_fail, "the service reported an error",
                                                  requests.back().trace_id});
        }
        auto audio = std::move(notes.front());
        notes.erase(notes.begin());
        co_return core::media::SpeechResponse{.audio = std::move(audio), .container = "audio/ogg"};
    }
};

/* A synthesis that outlives its call: every request is recorded, `entered` says the tool is waiting, and the note
   comes only once the case opens the gate — whatever token the call handed it, which the executor has cancelled by
   then. `done` says the gate opened and the answer was made. The note is taken into a local before the suspension and
   the flags are atomics, so the coroutine that resumes after the gate reads nothing another thread may be writing. */
struct LateTts final : core::media::ITTSClient {
    std::vector<core::media::SpeechRequest> requests;
    /* The note every late answer carries. */
    std::string note = "OggS-the-late-note";
    std::atomic<bool> entered{false};
    std::atomic<bool> done{false};
    aw::tpl::threading::CancellationTokenSource gate;

    /* Lets the held synthesis answer. */
    void open() { gate.cancel(); }

    [[nodiscard]] tasks::Task<std::expected<core::media::SpeechResponse, core::Error>>
    synthesize(core::media::SpeechRequest request, aw::tpl::threading::CancellationToken) override {
        requests.push_back(std::move(request));
        auto audio = note;
        entered.store(true, std::memory_order_release);
        bool opened = false;
        try {
            co_await tasks::async_sleep(std::chrono::hours{24}, gate.token());
        } catch (const aw::tpl::OperationCanceledException&) {
            /* The gate is what ended the wait — the call's token never reaches this fake: the late answer, not a
               cancelled synthesis. */
            opened = true;
        }
        done.store(opened, std::memory_order_release);
        co_return core::media::SpeechResponse{.audio = std::move(audio), .container = "audio/ogg"};
    }
};

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_TTS_CLIENT_HPP
