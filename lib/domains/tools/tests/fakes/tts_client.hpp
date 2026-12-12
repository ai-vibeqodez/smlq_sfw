/** @file tts_client.hpp The synthesizer as a voice case scripts it: every request recorded, every answer scripted —
    a note or a failure */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_TTS_CLIENT_HPP
#define TOOLS_TESTS_FAKES_TTS_CLIENT_HPP

/* Behind `core::media::ITTSClient`: a case writes the answers in the order the tool asks for them and reads the
   requests in the order they came. An exhausted script is a synthesis failure, as a Piper that cannot answer is. */

#include "core/media/imedia.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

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

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_TTS_CLIENT_HPP
