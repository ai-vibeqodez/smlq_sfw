/** @file comfy_caps_test.cpp The client's job caps over a scripted transport: one job at a time, four in an hour, and
    the cancel a shutdown gives a job in flight — RULE-RATE-10 as the whole client keeps it */

#include "comfy/comfy_client.hpp"

#include "comfy_fake.hpp"
#include "log_capture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/format.h>

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace aw::smlq_sfw::infra::comfy {

namespace {

namespace http = aw::smlq_sfw::infra::http;

using testing::ends_cancelled;
using testing::history;
using testing::kPromptId;
using testing::kSubmission;
using testing::LogCapture;
using testing::png_header;
using testing::request;
using testing::Rig;

/* A job held in its poll: the submission and one empty history are answered, and nothing after — the clock stands
   still, so only the case lets it finish. */
void hold_in_poll(Rig& rig) {
    rig.transport->answer_post(http::HttpResponse{200, std::string{kSubmission}, {}});
    rig.transport->answer_get(http::HttpResponse{200, "{}", {}});
}

/* What lets a held job finish: the history that says it is done, and its file. */
void let_finish(Rig& rig) {
    rig.transport->answer_get(http::HttpResponse{200, history("success"), {}});
    rig.transport->answer_get(http::HttpResponse{200, png_header(1024, 1024), {}});
}

} // namespace

/* Pins docs/LLM.md § Drawing: the image generator, "one active job per chat": the client keeps one job for the whole
   process, which is one per chat and stricter. */
TEST_CASE("comfy: one job runs at a time; a request of another chat is submitted only once the first is done",
          "[comfy][e2e][E2E-PHOTO-05][RULE-RATE-10]") {
    Rig rig{std::chrono::milliseconds{0}, testing::brief_sleep};
    hold_in_poll(rig);
    auto first = rig.client->generate(request("portrait_v1", "0000000000000001"), {});
    testing::wait_until([&] { return rig.transport->calls_made() >= 3; });

    /* The second request, of another chat, arrives while the first is still being asked for. */
    auto second_request = request("portrait_v1", "0000000000000002");
    second_request.chat_id = 8;
    auto second = rig.client->generate(std::move(second_request), {});
    std::this_thread::sleep_for(std::chrono::milliseconds{40});
    CHECK(rig.transport->posts_made() == 1);

    /* The first job's answers, then the second's: the second POST can only pop its own. */
    let_finish(rig);
    rig.transport->answer_post(http::HttpResponse{200, std::string{kSubmission}, {}});
    rig.transport->answer_get(http::HttpResponse{200, "{}", {}});
    let_finish(rig);
    const auto first_picture = first.result();
    const auto second_picture = second.result();
    REQUIRE(first_picture);
    REQUIRE(second_picture);

    /* The order is the proof: the second submission comes after the first picture was taken. */
    const auto urls = rig.transport->urls();
    const auto view =
        std::ranges::find(urls, "http://comfyui:8188/view?filename=smlq_sfw_00001_.png&subfolder=&type=output");
    const auto second_post = std::ranges::find(std::next(urls.begin()), urls.end(), "http://comfyui:8188/prompt");
    REQUIRE(view != urls.end());
    REQUIRE(second_post != urls.end());
    CHECK(view < second_post);
    CHECK(rig.telemetry->generations ==
          std::vector<core::ImageGenerationStatus>{core::ImageGenerationStatus::ok, core::ImageGenerationStatus::ok});
    /* The queue was one deep while the second request waited, and is empty again. */
    CHECK(std::ranges::find(rig.telemetry->depths, std::size_t{1}) != rig.telemetry->depths.end());
    CHECK(rig.telemetry->depths.back() == 0);
}

/* Pins docs/LLM.md § Drawing: the image generator, "four jobs per hour": the fifth request inside the hour waits for
   its turn, and only the job deadline ends a wait — nothing is submitted for it. */
TEST_CASE("comfy: the fifth request inside the hour gets no turn and submits nothing",
          "[comfy][e2e][E2E-PHOTO-06][RULE-RATE-10]") {
    Rig rig;
    for (int job = 1; job <= 4; ++job) {
        rig.transport->script_job();
        REQUIRE(rig.run(request("portrait_v1", testing::trace(job))));
    }
    REQUIRE(rig.transport->calls().size() == 16);
    LogCapture logs;
    const auto fifth = rig.run(request("portrait_v1", testing::trace(5)));
    REQUIRE_FALSE(fifth);
    CHECK(fifth.error().code == core::ErrorCode::external_timeout);
    CHECK(fifth.error().message == "no turn before the job deadline");
    CHECK(rig.transport->calls().size() == 16);
    CHECK(rig.telemetry->generations.back() == core::ImageGenerationStatus::timeout);
    CHECK(rig.telemetry->depths.back() == 0);
    /* The queue said why, once, under the request's trace. */
    const auto line = logs.line_containing(spdlog::level::warn, "comfy: job timed out in the queue");
    CHECK_FALSE(line.empty());
    CHECK(line.contains("trace_id=0000000000000005"));
    CHECK(line.contains("nothing was submitted"));
}

TEST_CASE("comfy: a shutdown gives a job in flight up at ComfyUI and throws", "[comfy][RULE-RATE-10]") {
    Rig rig{std::chrono::milliseconds{0}, testing::brief_sleep};
    rig.transport->answer_post(http::HttpResponse{200, std::string{kSubmission}, {}});
    rig.transport->script_abandon();
    aw::tpl::threading::CancellationTokenSource source;
    auto job = rig.client->generate(request(), source.token());
    testing::wait_until([&] { return rig.transport->calls_made() >= 2; });
    source.cancel();
    REQUIRE(ends_cancelled(job));

    const auto urls = rig.transport->urls();
    REQUIRE(urls.size() >= 4);
    CHECK(urls.at(urls.size() - 2) == "http://comfyui:8188/queue");
    CHECK(urls.back() == "http://comfyui:8188/interrupt");
    CHECK(rig.transport->calls().at(urls.size() - 2).body == fmt::format(R"({{"delete":["{}"]}})", kPromptId));
    /* A request that shutdown ended moves no counter. */
    CHECK(rig.telemetry->generations.empty());
}

TEST_CASE("comfy: a request cancelled while it waits for its turn submits nothing and gives nothing up", "[comfy]") {
    Rig rig{std::chrono::milliseconds{0}, testing::brief_sleep};
    hold_in_poll(rig);
    auto first = rig.client->generate(request("portrait_v1", testing::trace(1)), {});
    testing::wait_until([&] { return rig.transport->calls_made() >= 3; });
    aw::tpl::threading::CancellationTokenSource source;
    auto waiting = rig.client->generate(request("portrait_v1", testing::trace(2)), source.token());
    std::this_thread::sleep_for(std::chrono::milliseconds{40});
    source.cancel();
    REQUIRE(ends_cancelled(waiting));
    CHECK(rig.transport->posts_made() == 1);

    let_finish(rig);
    REQUIRE(first.result());
    for (const auto& call : rig.transport->calls())
        CHECK_FALSE(call.url.ends_with("/queue"));
    CHECK(rig.telemetry->generations == std::vector<core::ImageGenerationStatus>{core::ImageGenerationStatus::ok});
}

} // namespace aw::smlq_sfw::infra::comfy
