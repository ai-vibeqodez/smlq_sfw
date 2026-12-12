/** @file image_generator.hpp The image generator and the describer as a photo case scripts them: every request recorded,
    every answer scripted — a picture or a failure — and a job that waits for its token like a render still running */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_IMAGE_GENERATOR_HPP
#define TOOLS_TESTS_FAKES_IMAGE_GENERATOR_HPP

/* Behind `core::image::IImageGenerator` and `core::media::IImageDescriber`: a case writes the answers in the order
   the job asks for them and reads the requests in the order they came. A generator with `hangs` set answers nothing
   until its token fires, which is what a render outliving the run looks like; it throws the way the real client does. */

#include "core/image/iimage_generator.hpp"
#include "core/media/imedia.hpp"

#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tools_test {

namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;

struct FakeGenerator final : core::image::IImageGenerator {
    std::vector<core::image::ImageGenerationRequest> requests;
    /* The answers in order; an exhausted script is `comfy_job_fail`. */
    std::vector<std::expected<core::image::ImageGenerationResponse, core::Error>> scripted;
    /* Set: every job waits for its token and then throws, as a shutdown finds a render still running. */
    bool hangs = false;

    [[nodiscard]] tasks::Task<std::expected<core::image::ImageGenerationResponse, core::Error>>
    generate(core::image::ImageGenerationRequest request, aw::tpl::threading::CancellationToken cancel) override {
        requests.push_back(std::move(request));
        if (hangs) {
            co_await tasks::async_sleep(std::chrono::hours{1}, cancel);
        }
        if (scripted.empty()) {
            co_return std::unexpected(core::Error{core::ErrorCode::comfy_job_fail, "ComfyUI reported the job failed",
                                                  requests.back().trace_id});
        }
        auto answer = std::move(scripted.front());
        scripted.erase(scripted.begin());
        co_return std::move(answer);
    }
};

struct FakeDescriber final : core::media::IImageDescriber {
    std::vector<core::media::ImageRequest> requests;
    /* The descriptions in order; an exhausted script is `vision_fail`, as is `failure` when it is set. */
    std::vector<std::string> descriptions;
    std::optional<core::Error> failure;

    [[nodiscard]] tasks::Task<std::expected<core::media::ImageDescription, core::Error>>
    describe(core::media::ImageRequest request, aw::tpl::threading::CancellationToken) override {
        requests.push_back(std::move(request));
        if (failure) co_return std::unexpected(*failure);
        if (descriptions.empty()) {
            co_return std::unexpected(core::Error{core::ErrorCode::vision_fail, "no answer", requests.back().trace_id});
        }
        auto text = std::move(descriptions.front());
        descriptions.erase(descriptions.begin());
        co_return core::media::ImageDescription{.text = std::move(text)};
    }
};

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_IMAGE_GENERATOR_HPP
