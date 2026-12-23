/** @file comfy_test.cpp The ComfyUI client over a scripted transport: the conversation of one job from the template on
    disk to the picture on it, and the ways a job fails — each one code, never a broken picture, never a retry */

#include "comfy/comfy_client.hpp"

#include "comfy_fake.hpp"
#include "job_api.hpp"
#include "log_capture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>

#include <fmt/format.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::comfy {

namespace {

namespace fs = std::filesystem;
namespace http = aw::smlq_sfw::infra::http;

using testing::Answer;
using testing::history;
using testing::kPrompt;
using testing::kPromptId;
using testing::kSubmission;
using testing::LogCapture;
using testing::png_header;
using testing::request;
using testing::Rig;

[[nodiscard]] std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/* Pins docs/LLM.md § Drawing: the image generator: "a 10-minute job deadline" and "the most one downloaded picture
   may weigh, the same 20 MiB as media.max_image_bytes". */
TEST_CASE("comfy: the job's bounds are the documented numbers", "[comfy]") {
    STATIC_REQUIRE(kJobDeadline == std::chrono::minutes{10});
    STATIC_REQUIRE(kMaxImageBytes == std::size_t{20} << 20);
}

} // namespace

TEST_CASE("comfy: a job yields a validated picture", "[comfy][e2e][E2E-PHOTO-01]") {
    Rig rig;
    rig.transport->script_job();
    LogCapture logs;
    const auto picture = rig.run(request());
    REQUIRE(picture);

    /* The picture is the file ComfyUI served, and the file is under the output directory, named for the trace. */
    CHECK(picture->bytes == png_header(1024, 1024));
    CHECK(picture->path == (rig.dirs.user() / "photo_0000000000000001.png").string());
    CHECK(read_file(picture->path) == png_header(1024, 1024));

    /* The conversation: one submission, the history asked until the job is done, one download. */
    const auto urls = rig.transport->urls();
    REQUIRE(urls.size() == 4);
    const auto history_url = fmt::format("http://comfyui:8188/history/{}", kPromptId);
    CHECK(urls ==
          std::vector<std::string>{"http://comfyui:8188/prompt", history_url, history_url,
                                   "http://comfyui:8188/view?filename=smlq_sfw_00001_.png&subfolder=&type=output"});
    const auto calls = rig.transport->calls();
    CHECK(calls.at(0).verb == "POST");
    CHECK(calls.at(0).content_type == "application/json");
    CHECK(calls.at(1).verb == "GET");
    /* A document is asked under the transport's own ceiling; only the picture under the image cap. */
    CHECK(calls.at(1).max_body_bytes == http::kMaxResponseBodyBytes);
    CHECK(calls.at(3).max_body_bytes == kMaxImageBytes);

    /* What was submitted: the template filled with the request — its prompt, and a seed the client drew — with
       nothing of the editor. */
    const auto body = nlohmann::json::parse(calls.at(0).body);
    CHECK(body.at("client_id") == "smlq_sfw");
    CHECK(body.at("prompt").at("107").at("inputs").at("text") == std::string(kPrompt));
    CHECK(body.at("prompt").at("133").at("inputs").at("seed") == 1);
    CHECK(body.at("prompt").at("105").at("inputs").at("width") == 1024);
    CHECK(rig.seeds->load() == 1);

    /* One request, one outcome, its time; the queue is empty again; nothing was sent into a chat by this task. */
    REQUIRE(rig.telemetry->generations.size() == 1);
    CHECK(rig.telemetry->generations.front() == core::ImageGenerationStatus::ok);
    REQUIRE(rig.telemetry->job_seconds.size() == 1);
    CHECK(rig.telemetry->job_seconds.front() >= 0.0);
    CHECK(rig.telemetry->depths.back() == 0);
    CHECK(rig.telemetry->image_bytes.empty());

    CHECK_FALSE(logs.line_containing(spdlog::level::debug, "comfy: picture taken").empty());
    /* No line carries the prompt, the picture's bytes or the graph. */
    for (const auto& line : logs.lines()) {
        CHECK_FALSE(line.contains(kPrompt));
        CHECK_FALSE(line.contains("class_type"));
        CHECK_FALSE(line.contains("flux-2-klein-9b-kv-fp8.safetensors"));
        CHECK_FALSE(line.contains("\x89PNG"));
    }
}

/* A seed the request carries is the seed the job uses; the client draws one only for a request that has none. */
TEST_CASE("comfy: a seed the request carries is the seed the job uses", "[comfy]") {
    Rig rig;
    rig.transport->script_job();
    auto mine = request();
    mine.seed = 18446744073709551615U;
    const auto picture = rig.run(std::move(mine));
    REQUIRE(picture);
    const auto body = nlohmann::json::parse(rig.transport->calls().front().body);
    CHECK(body.at("prompt").at("133").at("inputs").at("seed") == 18446744073709551615U);
    CHECK(rig.seeds->load() == 0);
}

TEST_CASE("comfy: a job ComfyUI reports failed is one code, and nothing is downloaded", "[comfy][e2e][E2E-PHOTO-02]") {
    Rig rig;
    rig.transport->script_job({}, "error");
    LogCapture logs;
    const auto failed = rig.run(request());
    REQUIRE_FALSE(failed);
    CHECK(failed.error().code == core::ErrorCode::comfy_job_fail);
    CHECK(failed.error().message == "ComfyUI reported the job failed");
    CHECK(failed.error().trace_id == "0000000000000001");
    /* The submission and two history asks; no download, and no file. */
    CHECK(rig.transport->calls().size() == 3);
    /* No file was written: the directory was never made. */
    CHECK_FALSE(fs::exists(rig.dirs.user()));
    CHECK(rig.telemetry->generations ==
          std::vector<core::ImageGenerationStatus>{core::ImageGenerationStatus::job_fail});
    const auto line = logs.line_containing(spdlog::level::err, "comfy: job failed");
    CHECK_FALSE(line.empty());
    CHECK(line.contains("code=comfy_job_fail"));
    CHECK_FALSE(line.contains(kPrompt));
}

TEST_CASE("comfy: an output this client will not take is refused before it is written", "[comfy][e2e][E2E-PHOTO-03]") {
    Rig rig;

    /* The job names a temporary preview rather than its saved output: refused before the download. */
    SECTION("an output of another type") {
        rig.transport->answer_post(http::HttpResponse{200, std::string{kSubmission}, {}});
        rig.transport->answer_get(http::HttpResponse{200, history("success", "temp"), {}});
        const auto refused = rig.run(request());
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::comfy_output_invalid);
        CHECK(refused.error().message == "the output is not of type output");
        CHECK(rig.transport->calls().size() == 2);
    }

    /* The file came back, but it is not a picture inside the ceiling. */
    SECTION("a picture over the pixel ceiling") {
        rig.transport->script_job(png_header(2048, 1024));
        const auto refused = rig.run(request());
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::comfy_output_invalid);
        CHECK(refused.error().message == "the picture is 2048x1024: over the 1024x1024 ceiling");
    }

    SECTION("bytes that are not a PNG") {
        rig.transport->script_job("GIF89a" + std::string(64, '\0'));
        const auto refused = rig.run(request());
        REQUIRE_FALSE(refused);
        CHECK(refused.error().message == "the output is not a PNG");
    }

    /* The download itself: a status or a transport failure is the output's fault, not a reason to ask again. */
    SECTION("a download the server refuses") {
        rig.transport->script_job();
        rig.transport->reanswer_last_get(http::HttpResponse{404, {}, {}});
        const auto refused = rig.run(request());
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::comfy_output_invalid);
        CHECK(refused.error().message == "the output could not be downloaded: HTTP 404");
    }

    SECTION("a download that gets no answer") {
        rig.transport->script_job();
        rig.transport->reanswer_last_get(std::unexpected(
            core::Error{core::ErrorCode::http_timeout, "curl: Operation timed out", "0000000000000001"}));
        const auto refused = rig.run(request());
        REQUIRE_FALSE(refused);
        CHECK(refused.error().message == "the output could not be downloaded: curl: Operation timed out");
    }

    /* Every section: one more ask at most than the poll needed, no second download, nothing written. */
    const auto urls = rig.transport->urls();
    CHECK(std::ranges::count(urls, "http://comfyui:8188/prompt") == 1);
    CHECK(std::ranges::count(urls, "http://comfyui:8188/view?filename=smlq_sfw_00001_.png&subfolder=&type=output") <=
          1);
    CHECK_FALSE(fs::exists(rig.dirs.user() / "photo_0000000000000001.png"));
    CHECK(rig.telemetry->generations ==
          std::vector<core::ImageGenerationStatus>{core::ImageGenerationStatus::output_invalid});
}

/* Pins docs/LLM.md § Drawing: the image generator, "a job that reaches its deadline is cancelled and purged at
   ComfyUI and answered external_timeout; nothing is retried". */
TEST_CASE("comfy: a job past its deadline is cancelled and purged, and nothing is retried",
          "[comfy][e2e][E2E-PHOTO-04][RULE-RATE-10]") {
    Rig rig;
    /* The submission is answered; no history ask ever is; the two calls that give the job up are. */
    rig.transport->answer_post(http::HttpResponse{200, std::string{kSubmission}, {}});
    rig.transport->script_abandon();
    LogCapture logs;
    const auto timed_out = rig.run(request());
    REQUIRE_FALSE(timed_out);
    CHECK(timed_out.error().code == core::ErrorCode::external_timeout);
    CHECK(timed_out.error().message == "ComfyUI did not finish the job within 10 minutes");

    const auto urls = rig.transport->urls();
    CHECK(urls.front() == "http://comfyui:8188/prompt");
    const auto asked = std::ranges::count(urls, fmt::format("http://comfyui:8188/history/{}", kPromptId));
    /* Asked about once a second of the job's ten minutes; the deadline is what ended the asking. */
    CHECK(asked > 500);
    CHECK(asked <= 600);
    /* ...and the job was given up: dropped from the pending queue, then interrupted. */
    REQUIRE(static_cast<std::ptrdiff_t>(urls.size()) == asked + 3);
    const auto calls = rig.transport->calls();
    CHECK(urls.at(urls.size() - 2) == "http://comfyui:8188/queue");
    CHECK(urls.back() == "http://comfyui:8188/interrupt");
    CHECK(calls.at(urls.size() - 2).body == fmt::format(R"({{"delete":["{}"]}})", kPromptId));
    CHECK(calls.back().body == fmt::format(R"({{"prompt_id":"{}"}})", kPromptId));
    CHECK(rig.telemetry->generations == std::vector<core::ImageGenerationStatus>{core::ImageGenerationStatus::timeout});
    CHECK_FALSE(logs.line_containing(spdlog::level::warn, "comfy: job timed out trace_id=0000000000000001").empty());
}

/* The ways a job never gets a picture — the request's own bounds, a template that cannot be read or is refused, a
   submission refused, unanswered or unnamed, a file that cannot be written — are one code, each logged once and
   never retried. */
TEST_CASE("comfy: a request that cannot run is a job failure before, at or after the submission", "[comfy]") {
    using OneCase = std::function<core::image::ImageGenerationRequest(Rig&)>;
    struct Case {
        const char* what;
        std::string_view expected;
        OneCase arrange;
    };
    const std::array cases{
        Case{"a template name that is not a plain name", "the request names no template this client can read",
             [](Rig&) { return request("../portrait_v1"); }},
        Case{"a prompt over the bound", "the prompt is over the 2000-character bound",
             [](Rig&) {
                 auto mine = request();
                 mine.prompt.assign(kMaxPromptChars + 1, 'x');
                 return mine;
             }},
        /* The template, read and admitted on every request. */
        Case{"a template that is not there",
             "the template 'nope_v1' cannot be read: ", [](Rig&) { return request("nope_v1"); }},
        Case{"a template that is not a graph", "the template 'broken_v1' is refused: the template is not a JSON object",
             [](Rig& rig) {
                 rig.dirs.write_template("broken_v1", "[]");
                 return request("broken_v1");
             }},
        Case{"a template with a node this client does not admit",
             "the template 'loaded_v1' is refused: node '151' is of a class this client does not admit",
             [](Rig& rig) {
                 rig.dirs.write_template("loaded_v1",
                                         std::string{testing::kTemplate}.substr(0, 1) +
                                             R"( "151": {"class_type": "LoadImage", "inputs": {"image": "x.png"}},
)" + std::string{testing::kTemplate}.substr(1));
                 return request("loaded_v1");
             }},
        /* The submission. */
        Case{"a submission ComfyUI refuses", "ComfyUI refused the submission: HTTP 400",
             [](Rig& rig) {
                 rig.transport->answer_post(
                     http::HttpResponse{400, R"({"error":{"type":"prompt_validation_failed"},"node_errors":{}})", {}});
                 return request();
             }},
        Case{"a submission that gets no answer",
             "ComfyUI could not be reached for the submission: curl: connection refused",
             [](Rig& rig) {
                 rig.transport->answer_post(std::unexpected(
                     core::Error{core::ErrorCode::http_unavailable, "curl: connection refused", "0000000000000001"}));
                 return request();
             }},
        Case{"a submission that names no job", "the submission named no prompt id this client can follow",
             [](Rig& rig) {
                 rig.transport->answer_post(http::HttpResponse{200, "{}", {}});
                 return request();
             }},
        /* The fuzz finding, as the seed huge_number.json holds it: a queue number of 114 sevens is a double to
           nlohmann, and out of int64's range. */
        Case{"a submission whose queue number is not a whole number that fits",
             "the submission's queue number is not a whole number this client can read",
             [](Rig& rig) {
                 rig.transport->answer_post(
                     http::HttpResponse{200,
                                        fmt::format(R"({{"prompt_id":"{}","number":{},"node_errors":{{}}}})", kPromptId,
                                                    std::string(114, '7')),
                                        {}});
                 return request();
             }},
        /* After the job: the file. */
        Case{"an output directory that is a file", "the picture could not be written under image.output_dir: ",
             [](Rig& rig) {
                 rig.transport->script_job();
                 std::ofstream(rig.dirs.user()) << "not a directory";
                 return request();
             }},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        Rig rig;
        auto mine = entry.arrange(rig);
        const bool nothing_asked = std::string_view{entry.expected}.starts_with("the request") ||
                                   std::string_view{entry.expected}.starts_with("the prompt") ||
                                   std::string_view{entry.expected}.starts_with("the template");
        LogCapture logs;
        const auto refused = rig.run(std::move(mine));
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::comfy_job_fail);
        CHECK(refused.error().message.starts_with(entry.expected));
        CHECK(refused.error().trace_id == "0000000000000001");
        CHECK(rig.telemetry->generations ==
              std::vector<core::ImageGenerationStatus>{core::ImageGenerationStatus::job_fail});
        CHECK_FALSE(logs.line_containing(spdlog::level::err, "comfy: job failed trace_id=0000000000000001").empty());
        /* Whatever was asked, it was asked once: nothing is retried. */
        const auto urls = rig.transport->urls();
        CHECK(std::ranges::count(urls, "http://comfyui:8188/prompt") <= 1);
        CHECK(urls.empty() == nothing_asked);
    }
}

} // namespace aw::smlq_sfw::infra::comfy
