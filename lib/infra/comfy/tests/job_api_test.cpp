/** @file job_api_test.cpp What ComfyUI answers, read without a socket: the submission's prompt id, the history's
    three outcomes and the one output it may name, the view query, and the picture's own header held to the ceiling */

#include "job_api.hpp"

#include "comfy/comfy_client.hpp"

#include "comfy_fake.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>

#include <fmt/format.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::comfy {

namespace {

using testing::history;
using testing::kPromptId;
using testing::kSubmission;
using testing::png_header;
using testing::put;

[[nodiscard]] bool is_job_fail(const std::expected<Submission, WireRefusal>& answer) {
    return !answer && answer.error().code == core::ErrorCode::comfy_job_fail;
}

} // namespace

TEST_CASE("comfy: a submission is read by its prompt id", "[comfy]") {
    const auto submission = parse_submission(kSubmission);
    REQUIRE(submission);
    CHECK(submission->prompt_id == kPromptId);
    CHECK(submission->number == 7);

    /* A job this client cannot name is a job it cannot follow: a body that is not an object, one with no prompt id,
       and an id that would not be safe in a path are all job failures. */
    CHECK(is_job_fail(parse_submission("")));
    CHECK(is_job_fail(parse_submission("[]")));
    CHECK(is_job_fail(parse_submission(R"({"number":7})")));
    for (const char* id : {"", "7", "../history", "3f5a1c8e-0000-4000-8000-000000000001/x", "job?all=1", "job#x"}) {
        INFO(id);
        CHECK(is_job_fail(parse_submission(nlohmann::json{{"prompt_id", id}}.dump())));
    }
}

/* Pins docs/LLM.md § Drawing: the image generator, "The job": the queue number is taken only as a whole number that
   fits. The fuzzer found this: nlohmann keeps a digit run too long for uint64 as a double, and its conversion to int64
   is undefined out of range. The first body is the input `Fuzz smoke` found on PR #20 — the seed submission.json with
   its queue number's one 7 grown to 114: 193 bytes, sha1 4b8c57b0d7b752959d44c7c46c8c13c2107fe61c, committed as the
   seed huge_number.json. */
TEST_CASE("comfy: a submission's queue number is taken only as a whole number that fits", "[comfy]") {
    constexpr std::string_view kNotWhole = "the submission's queue number is not a whole number this client can read";
    /* The submission fixture with another queue number. */
    const auto with_number = [](std::string_view number) {
        return fmt::format(R"({{"prompt_id":"{}","number":{},"node_errors":{{}}}})", kPromptId, number);
    };
    struct Case {
        const char* what;
        std::string body;
        std::string_view reason;
    };
    const std::string artifact = with_number(std::string(114, '7'));
    REQUIRE(artifact.size() == 193);
    const std::array cases{
        Case{"114 sevens, the fuzz finding", artifact, kNotWhole},
        Case{"a fraction", with_number("7.5"), kNotWhole},
        /* A number too large for a double is refused by the parser itself, before any field is read. */
        Case{"a float no double holds", with_number("1e400"), "the submission was answered by no JSON object"},
        Case{"an unsigned past int64", with_number("18446744073709551615"), kNotWhole},
        Case{"text", with_number(R"("7")"), kNotWhole},
        Case{"null", with_number("null"), kNotWhole},
        Case{"a flag", with_number("true"), kNotWhole},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        auto read = parse_submission(entry.body);
        REQUIRE(!(read));
        CHECK(read.error().code == core::ErrorCode::comfy_job_fail);
        CHECK(read.error().message == entry.reason);
    }

    /* Taken: the last whole number that fits, a negative one, and no number at all — the place of a job ComfyUI did
       not report is 0. */
    auto last = parse_submission(with_number("9223372036854775807"));
    REQUIRE(last);
    CHECK(last->number == 9223372036854775807);
    auto negative = parse_submission(with_number("-1"));
    REQUIRE(negative);
    CHECK(negative->number == -1);
    auto unreported = parse_submission(fmt::format(R"({{"prompt_id":"{}"}})", kPromptId));
    REQUIRE(unreported);
    CHECK(unreported->number == 0);
}

TEST_CASE("comfy: a job's history tells queued, failed and finished apart", "[comfy]") {
    /* ComfyUI answers an empty object until the job is done. */
    auto queued = parse_history("{}", kPromptId, "9");
    REQUIRE(queued);
    CHECK(queued->outcome == JobOutcome::queued);

    auto failed = parse_history(history("error"), kPromptId, "9");
    REQUIRE(failed);
    CHECK(failed->outcome == JobOutcome::failed);

    auto done = parse_history(history("success"), kPromptId, "9");
    REQUIRE(done);
    CHECK(done->outcome == JobOutcome::done);
    CHECK(done->output.filename == "smlq_sfw_00001_.png");
    CHECK(done->output.subfolder.empty());

    /* A history that is not this job's, or a status this client does not know, is not read as an outcome. */
    struct Case {
        const char* what;
        std::string body;
        std::string_view reason;
    };
    const std::array cases{
        Case{"not JSON", "hist", "the job's history is not a JSON object"},
        Case{"an array", "[]", "the job's history is not a JSON object"},
        Case{"another job's entry", R"({"00000000-0000-4000-8000-000000000001":{}})",
             "ComfyUI answered the history of another job"},
        Case{"an entry that is not an object", nlohmann::json{{kPromptId, 7}}.dump(),
             "the job's history entry is not an object"},
        Case{"no status", nlohmann::json{{kPromptId, {{"outputs", nlohmann::json::object()}}}}.dump(),
             "the job's history carries no status"},
        Case{"no status name", nlohmann::json{{kPromptId, {{"status", nlohmann::json::object()}}}}.dump(),
             "the job's history carries no status name"},
        Case{"a status this client does not read", history("running"),
             "the job's history carries a status this client does not read"},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        auto read = parse_history(entry.body, kPromptId, "9");
        REQUIRE(!(read));
        CHECK(read.error().code == core::ErrorCode::comfy_job_fail);
        CHECK(read.error().message == entry.reason);
    }
}

/* The output is what the download is asked for, so each of its fields is taken as it is safe to put in a query and
   nothing else: one image, of type `output`, a plain PNG name, a plain subfolder. */
TEST_CASE("comfy: an output is taken only as one image of type output with a plain name", "[comfy]") {
    const nlohmann::json image{{"filename", "smlq_sfw_00001_.png"}, {"subfolder", ""}, {"type", "output"}};
    /* The one image the saver node reports, with one member replaced. */
    const auto with = [image](const char* key, nlohmann::json value) {
        nlohmann::json mine = image;
        put(mine, key, std::move(value));
        return mine;
    };
    /* The saver node's output list holding `entries`. */
    const auto saver = [](nlohmann::json entries) { return nlohmann::json{{"9", {{"images", std::move(entries)}}}}; };
    struct Case {
        const char* what;
        nlohmann::json outputs;
        std::string_view reason;
    };
    const std::array cases{
        Case{"no outputs", nlohmann::json{}, "the finished job names no outputs"},
        Case{"no entry of the saver node", nlohmann::json{{"104", {{"images", nlohmann::json::array()}}}},
             "the finished job names no output of its saver node"},
        Case{"no images", nlohmann::json{{"9", nlohmann::json::object()}},
             "the saver node's output is not exactly one image"},
        Case{"two images", saver(nlohmann::json::array({image, image})),
             "the saver node's output is not exactly one image"},
        Case{"an entry that is not an object", saver(nlohmann::json::array({"x"})),
             "the saver node's output is not exactly one image"},
        Case{"a temporary preview", saver(nlohmann::json::array({with("type", "temp")})),
             "the output is not of type output"},
        Case{"an input file", saver(nlohmann::json::array({with("type", "input")})),
             "the output is not of type output"},
        Case{"no type", saver(nlohmann::json::array({with("type", nullptr)})), "the output is not of type output"},
        Case{"a file name that climbs", saver(nlohmann::json::array({with("filename", "../x.png")})),
             "the output's file name is not a plain PNG name"},
        Case{"a file name with a separator", saver(nlohmann::json::array({with("filename", "sub/x.png")})),
             "the output's file name is not a plain PNG name"},
        Case{"a file name with a backslash", saver(nlohmann::json::array({with("filename", "sub\\x.png")})),
             "the output's file name is not a plain PNG name"},
        Case{"no extension", saver(nlohmann::json::array({with("filename", "smlq_sfw_00001_")})),
             "the output's file name is not a plain PNG name"},
        Case{"another format", saver(nlohmann::json::array({with("filename", "smlq_sfw_00001_.exe")})),
             "the output's file name is not a plain PNG name"},
        Case{"only an extension", saver(nlohmann::json::array({with("filename", ".png")})),
             "the output's file name is not a plain PNG name"},
        Case{"no file name", saver(nlohmann::json::array({with("filename", 7)})),
             "the output's file name is not a plain PNG name"},
        Case{"a subfolder that climbs", saver(nlohmann::json::array({with("subfolder", "../x")})),
             "the output's subfolder is not a plain path"},
        Case{"an absolute subfolder", saver(nlohmann::json::array({with("subfolder", "/x")})),
             "the output's subfolder is not a plain path"},
        Case{"an empty segment", saver(nlohmann::json::array({with("subfolder", "a//b")})),
             "the output's subfolder is not a plain path"},
        Case{"a trailing slash", saver(nlohmann::json::array({with("subfolder", "a/")})),
             "the output's subfolder is not a plain path"},
        Case{"a subfolder that is not text", saver(nlohmann::json::array({with("subfolder", 7)})),
             "the output's subfolder is not text"},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        const std::string body =
            nlohmann::json{{kPromptId, {{"status", {{"status_str", "success"}}}, {"outputs", entry.outputs}}}}.dump();
        auto read = parse_history(body, kPromptId, "9");
        REQUIRE(!(read));
        CHECK(read.error().code == core::ErrorCode::comfy_output_invalid);
        CHECK(read.error().message == entry.reason);
    }

    /* A subfolder of plain segments is taken, and the default one is empty. */
    auto nested =
        parse_history(history("success", "output", "smlq_sfw_00001_.png", "portraits/2024 (June)"), kPromptId, "9");
    REQUIRE(nested);
    CHECK(nested->output.subfolder == "portraits/2024 (June)");
    auto unmentioned = parse_history(
        R"({"p":{"status":{"status_str":"success"},"outputs":{"9":{"images":[{"filename":"a.png","type":"output"}]}}}})",
        "p", "9");
    REQUIRE(unmentioned);
    CHECK(unmentioned->output.subfolder.empty());
}

TEST_CASE("comfy: the view query is encoded and fixed to the output type", "[comfy]") {
    CHECK(view_query({.filename = "smlq_sfw_00001_.png", .subfolder = {}}) ==
          "?filename=smlq_sfw_00001_.png&subfolder=&type=output");
    /* A space, parentheses and a character outside ASCII travel percent-encoded; a server that named a file with an
       `&` or an `=` could not add a parameter of its own. */
    CHECK(percent_encode("a b&c=d/е") == "a%20b%26c%3Dd%2F%D0%B5");
    CHECK(view_query({.filename = "a b.png", .subfolder = "x&y"}) == "?filename=a%20b.png&subfolder=x%26y&type=output");
    CHECK(percent_encode("A.z-0_~") == "A.z-0_~");
}

/* Pins docs/LLM.md § Drawing: the image generator, "1024×1024 pixels": read from the file's own header, so the
   ceiling holds on what came back and not only on what the template asked for. */
TEST_CASE("comfy: a picture is a PNG with neither side over the ceiling", "[comfy][RULE-RATE-10]") {
    auto square = check_picture(png_header(1024, 1024));
    REQUIRE(square);
    CHECK(square->width == 1024);
    CHECK(square->height == 1024);
    REQUIRE(check_picture(png_header(64, 64)));

    struct Case {
        const char* what;
        std::string bytes;
        std::string_view reason;
    };
    const std::array cases{
        Case{"empty", "", "the output carries no bytes"},
        Case{"not a PNG", "GIF89a" + std::string(40, '\0'), "the output is not a PNG"},
        Case{"a signature with another first chunk", std::string("\x89PNG\x0d\x0a\x1a\x0a") + std::string(25, '\0'),
             "the output is not a PNG"},
        Case{"cut inside the header", png_header(1024, 1024).substr(0, 32), "the output is not a PNG"},
        Case{"a zero width", png_header(0, 1024), "the picture has no size"},
        Case{"a side over the ceiling", png_header(1025, 1024), "the picture is 1025x1024: over the 1024x1024 ceiling"},
        Case{"the other side over the ceiling", png_header(512, 2048),
             "the picture is 512x2048: over the 1024x1024 ceiling"},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        auto size = check_picture(entry.bytes);
        REQUIRE(!(size));
        CHECK(size.error().code == core::ErrorCode::comfy_output_invalid);
        CHECK(size.error().message == entry.reason);
    }
}

TEST_CASE("comfy: the bodies the client sends are the server's own shapes", "[comfy]") {
    /* A prompt that is not valid UTF-8 is written with the bad byte replaced rather than thrown out of the dump: a
       request's text is the caller's, and it must not be able to end the job with an exception. */
    const nlohmann::json graph{{"107",
                                {{"class_type", "CLIPTextEncode"},
                                 {"inputs",
                                  {{"text", "a\xFF"
                                            "b"}}}}}};
    const auto body = nlohmann::json::parse(submission_body(graph), nullptr, /*allow_exceptions=*/false);
    REQUIRE(body.is_object());
    CHECK(body.at("client_id") == "smlq_sfw");
    CHECK(body.at("prompt").at("107").at("inputs").at("text") == std::string("a\xEF\xBF\xBD"
                                                                             "b"));
    CHECK(abandon_queue_body("3f5a1c8e-0000-4000-8000-000000000001") ==
          R"({"delete":["3f5a1c8e-0000-4000-8000-000000000001"]})");
    CHECK(abandon_interrupt_body("3f5a1c8e-0000-4000-8000-000000000001") ==
          R"({"prompt_id":"3f5a1c8e-0000-4000-8000-000000000001"})");
}

} // namespace aw::smlq_sfw::infra::comfy
