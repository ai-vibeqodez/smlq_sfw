/** @file describer_test.cpp scripted transport: the image part of the request, the deadline and the one retry, the
    cache identity, the failed call, the code-point cut — and the one thing the logs must never carry: the image, its
    description or the prompt */

#include "llm/llama_describer.hpp"

#include "completion_fake.hpp"
#include "log_capture.hpp"
#include "transport_fake.hpp"

#include "telemetry/logger.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <utility>
#include <string>
#include <vector>

namespace aw::smlq_sfw::infra::llm {
namespace {

using testing::ok;
using testing::trace;

std::chrono::steady_clock::time_point now() {
    return std::chrono::steady_clock::now();
}

LlamaDescriberOptions options() {
    LlamaDescriberOptions o;
    o.endpoint = "http://llama-server-cpu:6969";
    o.model = "gemma-test";
    o.prompt = "What does this show?";
    /* The backoff is real time; keep the test instant. */
    o.retry_delay = std::chrono::milliseconds{1};
    return o;
}

/* One test's object graph: the scripted transport, the recorder and the describer under test. The describer is
   built last and destroyed first, so its worker thread is joined before anything it read goes away. */
struct Fixture {
    explicit Fixture(LlamaDescriberOptions describer_options = options())
        : transport(std::make_shared<testing::ScriptedTransport>()),
          telemetry(std::make_shared<Recorder>()),
          describer(transport, std::move(describer_options), telemetry, now) {}

    struct Recorder final : core::ITelemetry {
        std::vector<core::VisionStatus> requests;
        std::size_t latencies = 0;

        void vision_request(core::VisionStatus status) override { requests.push_back(status); }
        void observe_vision_latency(std::chrono::duration<double>) override { ++latencies; }
    };
    std::shared_ptr<testing::ScriptedTransport> transport;
    std::shared_ptr<Recorder> telemetry;
    LlamaDescriber describer;
};

core::media::ImageRequest request(std::string bytes, std::string mime = "image/jpeg") {
    return core::media::ImageRequest{
        .trace_id = trace(), .bytes = std::move(bytes), .mime = std::move(mime), .prompt = "ignored: the adapter's"};
}

/* The one message's two content parts, as the body carries them. */
nlohmann::json content_parts(const std::string& body) {
    return nlohmann::json::parse(body).at("messages").at(0).at("content");
}

} // namespace

/* RFC 4648 § 10's test vectors, in the alphabet the data URI carries: the encoder is pinned against the published
   values at the three paddings. */
TEST_CASE("llm: the image part carries the bytes as a padded base64 data URI", "[llm][describer]") {
    Fixture f;
    f.transport->replies.emplace_back(ok("a cat on a sofa"));
    REQUIRE(f.describer.describe(request("\xff\xd8\xff\xe0 sofa"), {}).result());
    REQUIRE(f.transport->calls.load() == 1);
    CHECK(f.transport->urls.front() == "http://llama-server-cpu:6969/v1/chat/completions");

    const auto body = nlohmann::json::parse(f.transport->bodies.front());
    CHECK(body.at("model") == "gemma-test");
    CHECK(body.at("stream") == false);
    CHECK(body.at("max_tokens") == 1024);
    CHECK(body.at("temperature") == 0.2);
    REQUIRE(body.at("messages").size() == 1);
    CHECK(body.at("messages").at(0).at("role") == "user");
    const auto parts = content_parts(f.transport->bodies.front());
    REQUIRE(parts.size() == 2);
    /* The text part first, the image second: the describer's prompt and then what it asks about. */
    CHECK(parts.at(0) == nlohmann::json{{"type", "text"}, {"text", "What does this show?"}});
    CHECK(parts.at(1).at("type") == "image_url");
    CHECK(parts.at(1).at("image_url").at("url") == "data:image/jpeg;base64,/9j/4CBzb2Zh");
    CHECK(body.size() == 5);
}

TEST_CASE("llm: a mime that could confuse the data URI is sent as the generic type", "[llm][describer]") {
    Fixture f;
    f.transport->replies.emplace_back(ok("x"));
    REQUIRE(f.describer.describe(request("ab", "image/png;x=\"y"), {}).result());
    const auto parts = content_parts(f.transport->bodies.front());
    CHECK(
        parts.at(1).at("image_url").at("url").get<std::string>().starts_with("data:application/octet-stream;base64,"));
}

/* The deadline the options and docs/LLM.md name, and the one retry: a transient failure is repeated once, a timeout
   or a bad request is not. */
TEST_CASE("llm: a description runs under thirty seconds and retries a transient failure once", "[llm][describer]") {
    SECTION("the deadline is the documented one") {
        Fixture f;
        f.transport->replies.emplace_back(ok("x"));
        REQUIRE(f.describer.describe(request("image-bytes"), {}).result());
        CHECK(f.transport->timeouts.at(0) == std::chrono::milliseconds{30000});
        CHECK(f.telemetry->requests == std::vector{core::VisionStatus::ok});
        CHECK(f.telemetry->latencies == 1);
    }
    SECTION("HTTP 500 then a success: one retry, the same body") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{500, "", {}});
        f.transport->replies.emplace_back(ok("second try"));
        auto result = f.describer.describe(request("image-bytes"), {}).result();
        REQUIRE(result);
        CHECK(result->text == "second try");
        REQUIRE(f.transport->calls.load() == 2);
        CHECK(f.transport->bodies.at(0) == f.transport->bodies.at(1));
        /* The retry is one request to the counter. */
        CHECK(f.telemetry->requests == std::vector{core::VisionStatus::ok});
    }
    SECTION("two transient failures: the one retry is all there is") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{503, "", {}});
        f.transport->replies.emplace_back(http::HttpResponse{503, "", {}});
        auto result = f.describer.describe(request("image-bytes"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::vision_fail);
        CHECK(f.transport->calls.load() == 2);
        CHECK(f.telemetry->requests == std::vector{core::VisionStatus::error});
    }
    SECTION("HTTP 400 is the client's bug and is not repeated") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{400, R"({"error":"bad"})", {}});
        auto result = f.describer.describe(request("image-bytes"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::vision_fail);
        CHECK(f.transport->calls.load() == 1);
    }
    SECTION("a deadline ends the call once and is counted apart") {
        Fixture f;
        f.transport->replies.emplace_back(
            std::unexpected(core::Error{core::ErrorCode::http_timeout, "curl: timeout", trace()}));
        auto result = f.describer.describe(request("image-bytes"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::vision_fail);
        CHECK(f.transport->calls.load() == 1);
        CHECK(f.telemetry->requests == std::vector{core::VisionStatus::timeout});
    }
}

/* The reply's validator reads the envelope: a body that is not a completion with a text is a failure, never a
   description. */
TEST_CASE("llm: the answer must be one completion with a text", "[llm][describer]") {
    const std::vector<std::pair<std::string, http::HttpResponse>> answers{
        {"not json", http::HttpResponse{200, "not json", {}}},
        {"no choices", http::HttpResponse{200, R"({"choices":[]})", {}}},
        {"cut by max_tokens", http::HttpResponse{200, testing::envelope("a ca", "length"), {}}},
    };
    for (const auto& [name, answer] : answers) {
        INFO("answer: " << name);
        Fixture f;
        f.transport->replies.emplace_back(answer);
        auto result = f.describer.describe(request("image-bytes"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::vision_fail);
        CHECK(result.error().message.find("image-bytes") == std::string::npos);
        CHECK(f.telemetry->requests == std::vector{core::VisionStatus::error});
    }
}

/* The cache's whole purpose: the same sticker anywhere is described once. The key is the digest of the model, the
   prompt and the bytes, so a second call with the same three is a hit, and a changed one is not. The request's own
   `prompt` is not part of it — the adapter's prompt is what produced the answer. */
TEST_CASE("llm: the same image is described once and a changed model or prompt is a miss", "[llm][describer]") {
    SECTION("the same bytes, from another chat, are one request") {
        Fixture f;
        f.transport->replies.emplace_back(ok("a waving hand"));
        REQUIRE(f.describer.describe(request("sticker-bytes"), {}).result());
        auto second = f.describer.describe(request("sticker-bytes", "image/webp"), {}).result();
        REQUIRE(second);
        CHECK(second->text == "a waving hand");
        CHECK(f.transport->calls.load() == 1);
        /* A hit made no request, so it moved no counter. */
        CHECK(f.telemetry->requests.size() == 1);
        CHECK(f.telemetry->latencies == 1);
    }
    SECTION("other bytes are another request") {
        Fixture f;
        f.transport->replies.emplace_back(ok("one"));
        f.transport->replies.emplace_back(ok("two"));
        REQUIRE(f.describer.describe(request("sticker-bytes"), {}).result());
        auto second = f.describer.describe(request("other-bytes"), {}).result();
        REQUIRE(second);
        CHECK(second->text == "two");
        CHECK(f.transport->calls.load() == 2);
    }
    SECTION("a failure is not cached: the next call asks again") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{400, "", {}});
        f.transport->replies.emplace_back(ok("again"));
        REQUIRE_FALSE(f.describer.describe(request("image-bytes"), {}).result());
        auto second = f.describer.describe(request("image-bytes"), {}).result();
        REQUIRE(second);
        CHECK(second->text == "again");
        CHECK(f.transport->calls.load() == 2);
    }
}

TEST_CASE("llm: an empty image is refused before any request", "[llm][describer]") {
    Fixture f;
    auto result = f.describer.describe(request(""), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::media_unsupported);
    CHECK(f.transport->calls.load() == 0);
    CHECK(f.telemetry->requests.empty());
}

/* The bound is the adapter's, the last place it can be: an over-long answer is cut to `media.description_max_chars`
   code points, and never inside one — a two-byte Cyrillic letter and a four-byte emoji both survive whole or go
   whole. */
TEST_CASE("llm: an over-long description is cut at a code-point boundary", "[llm][describer]") {
    CHECK(truncate_at_code_point("abcdef", 3) == "abc");
    CHECK(truncate_at_code_point("abc", 10) == "abc");
    CHECK(truncate_at_code_point("", 3).empty());
    /* "Привет" is six letters of two bytes each: five letters is ten bytes, and the cut is not nine or eleven. */
    CHECK(truncate_at_code_point("Привет", 5) == "Приве");
    CHECK(truncate_at_code_point("Привет", 5).size() == 10);
    /* U+1F600 is four bytes: two emoji are eight, and a bound of two keeps both whole. */
    CHECK(truncate_at_code_point("\xF0\x9F\x98\x80\xF0\x9F\x98\x81", 2).size() == 8);
    CHECK(truncate_at_code_point("\xF0\x9F\x98\x80\xF0\x9F\x98\x81", 1) == "\xF0\x9F\x98\x80");

    SECTION("the adapter applies the configured bound to the answer") {
        auto bounded = options();
        bounded.description_max_chars = 7;
        Fixture f{bounded};
        f.transport->replies.emplace_back(ok("Привет, мир"));
        auto result = f.describer.describe(request("image-bytes"), {}).result();
        REQUIRE(result);
        CHECK(result->text == "Привет,");
        /* The cut text is what is cached, so a hit never hands out the uncut one. */
        CHECK(f.describer.describe(request("image-bytes"), {}).result()->text == "Привет,");
        CHECK(f.transport->calls.load() == 1);
    }
}

/* Never the image, never the description, never the prompt: a log line names the trace, the sizes and the code, and
   nothing else. This is the check AC6's no-content rule rests on. */
TEST_CASE("llm: a log line carries neither the image, nor its description, nor the prompt", "[llm][describer]") {
    testing::LogCapture logs;
    Fixture f;
    f.transport->replies.emplace_back(ok("секретный текст"));
    REQUIRE(f.describer.describe(request("secret-image-bytes"), {}).result());
    f.transport->replies.emplace_back(http::HttpResponse{400, "", {}});
    REQUIRE_FALSE(f.describer.describe(request("other-bytes"), {}).result());

    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "llm: described an image").empty());
    for (const auto& line : logs.lines()) {
        CHECK_FALSE(line.contains("секретный текст"));
        CHECK_FALSE(line.contains("secret-image-bytes"));
        CHECK_FALSE(line.contains("other-bytes"));
        CHECK_FALSE(line.contains("What does this show?"));
    }
}

} // namespace aw::smlq_sfw::infra::llm
