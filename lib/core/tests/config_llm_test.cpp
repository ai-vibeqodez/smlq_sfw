/** @file config_llm_test.cpp The llm section of config.json, the http_mock section it can switch to, and the
    switch itself. Every case goes through parse_config(), so the key names, their types and validate_config() are
    exercised together. */

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <string>

namespace aw::smlq_sfw::core {

namespace {

/* REQUIRE(!x), never REQUIRE_FALSE(x), in this file: the latter ORs ResultDisposition::FalseTest into Normal, and
   clang-analyzer-optin.core.EnumCastOutOfRange reports the static_cast back to Flags inside Catch2's
   catch_result_type.hpp — a system header, which HeaderFilterRegex does not cover for analyzer diagnostics. */

constexpr const char* kCredentials = R"("api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1)";

/* A document whose `section` object holds exactly `fields` (for example `"use_mock":true`), over valid credentials. */
std::string config_json(const std::string& section, const std::string& fields) {
    return R"({")" + section + R"(":{)" + fields + R"(},"telegram":{)" + kCredentials + "}}";
}

} // namespace

TEST_CASE("config: llm accepts selected endpoint and model", "[core][config]") {
    auto parsed = parse_config(config_json(
        "llm", R"("endpoint":"http://llama-server-gpu:6969","model":"gemma-model.gguf","system_prompt":"Ты — тест.")"));
    REQUIRE(parsed);
    CHECK(parsed->llm.endpoint == "http://llama-server-gpu:6969");
    CHECK(parsed->llm.model == "gemma-model.gguf");
    CHECK(parsed->llm.system_prompt == "Ты — тест.");
}

/* The embedding server is named and sized independently of the reply server: a different model, a different endpoint,
   and the dimension the client pins every answer against. `embedding_model` is the name the request sends and the
   label a stored vector carries, so a change is one key and the old rows are skipped instead of compared. */
TEST_CASE("config: llm accepts a separate embedding endpoint, model and dimension", "[core][config]") {
    auto parsed = parse_config(config_json(
        "llm",
        R"("embedding_endpoint":"http://127.0.0.1:6970","embedding_model":"bge-m3","embedding_dimension":1024)"));
    REQUIRE(parsed);
    CHECK(parsed->llm.embedding_endpoint == "http://127.0.0.1:6970");
    CHECK(parsed->llm.embedding_model == "bge-m3");
    CHECK(parsed->llm.embedding_dimension == 1024);
    /* The reply server keeps its own defaults: the two are not the same setting. */
    CHECK(parsed->llm.endpoint == "http://llama-server-cpu:6969");
}

TEST_CASE("config: the embedding settings are rejected by name", "[core][config]") {
    auto cfg = parse_config(config_json("llm", R"("embedding_model":"")"));
    REQUIRE(!cfg);
    CHECK(cfg.error().code == ErrorCode::config_invalid);
    CHECK(cfg.error().message == "llm.embedding_model must be non-empty");

    /* The dimension is checked while the value is still JSON, so 0, a negative and a fractional one are named rather
       than truncated into a plausible number. */
    for (const char* dimension : {"0", "-1", "1.9"}) {
        INFO(dimension);
        auto bad = parse_config(config_json("llm", fmt::format(R"("embedding_dimension":{})", dimension)));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message.starts_with("llm.embedding_dimension"));
    }

    const std::string rule =
        "must be an HTTP(S) base URL without userinfo, query, fragment, whitespace, control bytes, or trailing slash";
    for (const char* url : {"", "llama-embed:6969", "http://embed/", "http://user:secret@embed:6969"}) {
        INFO(url);
        auto bad = parse_config(config_json("llm", fmt::format(R"("embedding_endpoint":"{}")", url)));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message == fmt::format("llm.embedding_endpoint {}", rule));
        CHECK(!bad.error().message.contains("secret"));
    }
}

/* The third server is optional: an empty endpoint is its off switch, and a URL that is written follows the same rule
   as the other two; an endpoint with no model is a request the service cannot answer. */
TEST_CASE("config: llm has an optional reranker endpoint and its model", "[core][config]") {
    auto parsed = parse_config(
        config_json("llm", R"("rerank_endpoint":"http://127.0.0.1:6971","rerank_model":"bge-reranker-v2-m3")"));
    REQUIRE(parsed);
    CHECK(parsed->llm.rerank_endpoint == "http://127.0.0.1:6971");
    CHECK(parsed->llm.rerank_model == "bge-reranker-v2-m3");

    auto off = parse_config(config_json("llm", R"("rerank_endpoint":"")"));
    REQUIRE(off);
    CHECK(off->llm.rerank_endpoint.empty());
    CHECK(off->llm.rerank_model == "bge-reranker-v2-m3"); /* a model with no endpoint is never sent */

    auto missing = parse_config(config_json("llm", R"("rerank_model":"")"));
    REQUIRE(!missing);
    CHECK(missing.error().code == ErrorCode::config_invalid);
    CHECK(missing.error().message == "llm.rerank_model must be non-empty");

    const std::string rule =
        "must be an HTTP(S) base URL without userinfo, query, fragment, whitespace, control bytes, or trailing slash";
    for (const char* url : {"llama-rerank:6969", "http://rerank/", "http://user:secret@rerank:6969"}) {
        INFO(url);
        auto bad = parse_config(config_json("llm", fmt::format(R"("rerank_endpoint":"{}")", url)));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message == fmt::format("llm.rerank_endpoint {}", rule));
        CHECK(!bad.error().message.contains("secret"));
    }
}

/* The switch behind the `integration` profile: use_mock routes the reply pipeline to the double and leaves `endpoint`
   naming the real server, so switching back is one boolean instead of a URL to remember. */
TEST_CASE("config: llm.use_mock is a boolean switch, off by default", "[core][config]") {
    auto off = parse_config(config_json("llm", ""));
    REQUIRE(off);
    CHECK(!off->llm.use_mock);
    CHECK(off->llm.endpoint == "http://llama-server-cpu:6969");
    CHECK(off->http_mock.endpoint == "http://http-mock:8080"); /* the Compose service name, by default */

    auto on = parse_config(config_json("llm", R"("use_mock":true)"));
    REQUIRE(on);
    CHECK(on->llm.use_mock);
    CHECK(on->llm.endpoint == "http://llama-server-cpu:6969"); /* the real server is still named */

    /* A bot run on the host reaches the double through the loopback port the development override publishes. Its
       address is the root section the image and voice features will share, not an llm key. */
    auto host = parse_config(config_json("http_mock", R"("endpoint":"http://127.0.0.1:8080")"));
    REQUIRE(host);
    CHECK(host->http_mock.endpoint == "http://127.0.0.1:8080");
    CHECK(!host->llm.use_mock); /* the address alone switches nothing */

    /* The switch is a boolean, not a truthy string: nlohmann rejects the type before validation runs. */
    auto mistyped = parse_config(config_json("llm", R"("use_mock":"yes")"));
    REQUIRE(!mistyped);
    REQUIRE(mistyped.error().code == ErrorCode::config_invalid);
}

/* Each rejection the type enforces at construction: the scheme, a host, userinfo, a query or fragment, whitespace
   and control bytes, a trailing slash. The reason never echoes the value, because a URL may carry a password. */
TEST_CASE("config: llm.endpoint and http_mock.endpoint are HTTP(S) base URLs; model and system_prompt are non-empty",
          "[core][config]") {
    const std::string rule =
        "must be an HTTP(S) base URL without userinfo, query, fragment, whitespace, control bytes, or trailing slash";
    for (const char* section : {"llm", "http_mock"}) {
        for (const std::string url : {"", "llama-server:6969", "HTTP://server:6969", "http://server/path?token=x",
                                      "http://server/#frag", "http://server/", "http://user:secret@server:6969",
                                      "http://server:6969/a b", "http://server\\t:6969", "http://", "http://:6969"}) {
            INFO(section << ".endpoint = " << url);
            auto cfg = parse_config(config_json(section, fmt::format(R"("endpoint":"{}")", url)));
            REQUIRE(!cfg);
            REQUIRE(cfg.error().code == ErrorCode::config_invalid);
            REQUIRE(cfg.error().message == fmt::format("{}.endpoint {}", section, rule));
            REQUIRE(!cfg.error().message.contains("secret")); /* userinfo is never echoed */
        }
    }
    /* What the client appends /v1/chat/completions to: a name, a port, an IPv6 literal, https. */
    for (const char* url : {"http://llama-server-cpu:6969", "https://llama.example.com", "http://[::1]:6969"}) {
        INFO(url);
        auto cfg = parse_config(config_json("llm", fmt::format(R"("endpoint":"{}")", url)));
        REQUIRE(cfg);
        REQUIRE(cfg->llm.endpoint == url);
        REQUIRE(cfg->llm.endpoint.view() == url);
        REQUIRE(cfg->http_mock.endpoint == "http://http-mock:8080"); /* the other section keeps its default */
    }
    auto cfg = parse_config(config_json("llm", R"("model":"")"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().message == "llm.model must be non-empty");
    cfg = parse_config(config_json("llm", R"("system_prompt":"")"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().message == "llm.system_prompt must be non-empty");
}

} // namespace aw::smlq_sfw::core
