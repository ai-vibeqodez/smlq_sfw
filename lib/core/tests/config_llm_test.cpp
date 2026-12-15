/** @file config_llm_test.cpp The llm section of config.json, the http_mock section it can switch to, and the
    switch itself. Every case goes through parse_config(), so the key names, their types and validate_config() are
    exercised together. */

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <string>
#include <utility>
#include <vector>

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

TEST_CASE("config: llm accepts ordered provider arrays and keeps a default embedding provider", "[core][config]") {
    auto parsed = parse_config(config_json(
        "llm",
        R"("providers":[{"name":"cloud-a","endpoint":"https://a.example","api_key":"key-a","model":"m-a"},)"
        R"({"name":"cloud-b","endpoint":"https://b.example","model":"m-b"}],)"
        R"("embedding_providers":[{"name":"embed-a","endpoint":"https://e.example","model":"e-a","dimension":1024}],)"
        R"("system_prompt":"Ты — тест.")"));
    REQUIRE(parsed);
    REQUIRE(parsed->llm.providers.size() == 2);
    CHECK(parsed->llm.providers.at(0).name == "cloud-a");
    CHECK(parsed->llm.providers.at(0).endpoint == "https://a.example");
    CHECK(parsed->llm.providers.at(0).api_key == "key-a");
    CHECK(parsed->llm.providers.at(0).model == "m-a");
    CHECK_FALSE(parsed->llm.providers.at(0).dimension.has_value());
    CHECK(parsed->llm.providers.at(1).name == "cloud-b");
    CHECK(parsed->llm.providers.at(1).api_key.empty());
    REQUIRE(parsed->llm.embedding_providers.size() == 1);
    CHECK(parsed->llm.embedding_providers.front().name == "embed-a");
    CHECK(parsed->llm.embedding_providers.front().model == "e-a");
    CHECK(parsed->llm.embedding_providers.front().dimension == 1024);
    CHECK(parsed->llm.system_prompt == "Ты — тест.");

    /* An omitted array keeps the one local provider the defaults name; a later array entry is a fallback, not a
       replacement for the first. */
    auto defaults = parse_config(config_json("llm", ""));
    REQUIRE(defaults);
    REQUIRE(defaults->llm.providers.size() == 1);
    CHECK(defaults->llm.providers.front().name == "local-qwen4");
    REQUIRE(defaults->llm.embedding_providers.size() == 1);
    CHECK(defaults->llm.embedding_providers.front().name == "local-nomic");
    CHECK(defaults->llm.min_timeout_sec == 0);
}

TEST_CASE("config: llm.min_timeout_sec keeps a dev cold-start floor", "[core][config]") {
    auto named = parse_config(config_json("llm", R"("min_timeout_sec":90)"));
    REQUIRE(named);
    CHECK(named->llm.min_timeout_sec == 90);
    auto negative = parse_config(config_json("llm", R"("min_timeout_sec":-1)"));
    REQUIRE(!negative);
    CHECK(negative.error().message.starts_with("llm.min_timeout_sec"));
}

TEST_CASE("config: the embedding providers validate names, endpoints, models and dimensions by entry",
          "[core][config]") {
    const std::string rule =
        "must be an HTTP(S) base URL without userinfo, query, fragment, whitespace, control bytes, or trailing slash";
    for (const char* url : {"", "llama-embed:6969", "http://embed/", "http://user:secret@embed:6969"}) {
        INFO(url);
        auto bad = parse_config(config_json(
            "llm", fmt::format(R"("embedding_providers":[{{"name":"embed","endpoint":"{}","model":"m"}}])", url)));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message == fmt::format("llm.embedding_providers[0].endpoint {}", rule));
        CHECK(!bad.error().message.contains("secret"));
    }

    auto empty_model = parse_config(
        config_json("llm", R"("embedding_providers":[{"name":"embed","endpoint":"https://e.example","model":""}])"));
    REQUIRE(!empty_model);
    CHECK(empty_model.error().message == "llm.embedding_providers[0].model must be non-empty");

    /* The dimension is checked while the value is still JSON, so 0, a negative and a fractional one are named rather
       than truncated into a plausible number. */
    for (const char* dimension : {"0", "-1", "1.9"}) {
        INFO(dimension);
        auto bad = parse_config(
            config_json("llm", fmt::format(R"("embedding_providers":[{{"name":"embed","endpoint":"https://e.example",)"
                                           R"("model":"m","dimension":{}}}])",
                                           dimension)));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message.starts_with("llm.embedding_providers[0].dimension"));
    }

    auto chat_dimension = parse_config(config_json(
        "llm", R"("providers":[{"name":"chat","endpoint":"https://a.example","model":"m","dimension":3}])"));
    REQUIRE(!chat_dimension);
    CHECK(chat_dimension.error().message == "llm.providers[0].dimension is only for an embedding provider");
}

/* One array's names are its priority order and its provider label; a duplicate would make one budget and one metric
   series answer for two different servers, so both arrays must be globally unique. */
TEST_CASE("config: provider names are unique, bounded and lowercase", "[core][config]") {
    for (const char* name : {"", "UPPER", "with space", "under_score", "a234567890123456789012345678901234"}) {
        INFO(name);
        auto bad = parse_config(config_json(
            "llm", fmt::format(R"("providers":[{{"name":"{}","endpoint":"https://a.example","model":"m"}}])", name)));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message == "llm.providers[0].name must be 1..32 characters of lowercase [a-z0-9-]");
    }
    auto duplicate =
        parse_config(config_json("llm", R"("providers":[{"name":"same","endpoint":"https://a.example","model":"m"},)"
                                        R"({"name":"same","endpoint":"https://b.example","model":"m"}])"));
    REQUIRE(!duplicate);
    CHECK(duplicate.error().message == "llm.providers[1].name is not unique");
    auto cross = parse_config(
        config_json("llm", R"("providers":[{"name":"same","endpoint":"https://a.example","model":"m"}],)"
                           R"("embedding_providers":[{"name":"same","endpoint":"https://b.example","model":"m"}])"));
    REQUIRE(!cross);
    CHECK(cross.error().message == "llm.embedding_providers[0].name is not unique");
}

TEST_CASE("config: provider arrays hold one to eight entries", "[core][config]") {
    const auto empty = parse_config(config_json("llm", R"("providers":[])"));
    REQUIRE(!empty);
    CHECK(empty.error().message == "llm.providers must hold 1..8 entries");
    auto too_many =
        parse_config(config_json("llm", R"("providers":[{"name":"a","endpoint":"https://a.example","model":"m"},)"
                                        R"({"name":"b","endpoint":"https://b.example","model":"m"},)"
                                        R"({"name":"c","endpoint":"https://c.example","model":"m"},)"
                                        R"({"name":"d","endpoint":"https://d.example","model":"m"},)"
                                        R"({"name":"e","endpoint":"https://e.example","model":"m"},)"
                                        R"({"name":"f","endpoint":"https://f.example","model":"m"},)"
                                        R"({"name":"g","endpoint":"https://g.example","model":"m"},)"
                                        R"({"name":"h","endpoint":"https://h.example","model":"m"},)"
                                        R"({"name":"i","endpoint":"https://i.example","model":"m"}])"));
    REQUIRE(!too_many);
    CHECK(too_many.error().message == "llm.providers must hold 1..8 entries");
}

TEST_CASE("config: a legacy endpoint or model key names its array replacement", "[core][config]") {
    const std::vector<std::pair<std::string, std::string>> cases{
        {R"("endpoint":"http://old.example")", "llm.providers[].endpoint"},
        {R"("model":"old")", "llm.providers[].model"},
        {R"("embedding_endpoint":"http://old.example")", "llm.embedding_providers[].endpoint"},
        {R"("embedding_model":"old")", "llm.embedding_providers[].model"},
        {R"("embedding_dimension":768)", "llm.embedding_providers[].dimension"},
    };
    for (const auto& [fields, replacement] : cases) {
        INFO(fields);
        auto bad = parse_config(config_json("llm", fields));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message.ends_with(fmt::format("was replaced by {}", replacement)));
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

/* The switch behind the `integration` profile: use_mock routes the chat and embedding calls to the double and leaves
   the provider arrays naming the real servers, so switching back is one boolean instead of a URL to remember. */
TEST_CASE("config: llm.use_mock is a boolean switch, off by default", "[core][config]") {
    auto off = parse_config(config_json("llm", ""));
    REQUIRE(off);
    CHECK(!off->llm.use_mock);
    CHECK(off->llm.providers.front().endpoint == "http://llama-server-gpu:6969");
    CHECK(off->http_mock.endpoint == "http://http-mock:8080"); /* the Compose service name, by default */

    auto on = parse_config(config_json("llm", R"("use_mock":true)"));
    REQUIRE(on);
    CHECK(on->llm.use_mock);
    CHECK(on->llm.providers.front().endpoint == "http://llama-server-gpu:6969"); /* the real server is still named */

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
TEST_CASE("config: provider endpoints and http_mock.endpoint are HTTP(S) base URLs", "[core][config]") {
    const std::string rule =
        "must be an HTTP(S) base URL without userinfo, query, fragment, whitespace, control bytes, or trailing slash";
    for (const std::string url : {"", "llama-server:6969", "HTTP://server:6969", "http://server/path?token=x",
                                  "http://server/#frag", "http://server/", "http://user:secret@server:6969",
                                  "http://server:6969/a b", "http://server\\t:6969", "http://", "http://:6969"}) {
        INFO(url);
        auto mock = parse_config(config_json("http_mock", fmt::format(R"("endpoint":"{}")", url)));
        REQUIRE(!mock);
        REQUIRE(mock.error().code == ErrorCode::config_invalid);
        REQUIRE(mock.error().message == fmt::format("http_mock.endpoint {}", rule));
        REQUIRE(!mock.error().message.contains("secret")); /* userinfo is never echoed */

        auto provider = parse_config(
            config_json("llm", fmt::format(R"("providers":[{{"name":"p","endpoint":"{}","model":"m"}}])", url)));
        REQUIRE(!provider);
        REQUIRE(provider.error().code == ErrorCode::config_invalid);
        REQUIRE(provider.error().message == fmt::format("llm.providers[0].endpoint {}", rule));
        REQUIRE(!provider.error().message.contains("secret"));
    }
    /* What the client appends /v1/chat/completions to: a name, a port, an IPv6 literal, https. */
    for (const char* url : {"http://llama-server-cpu:6969", "https://llama.example.com", "http://[::1]:6969"}) {
        INFO(url);
        auto cfg = parse_config(
            config_json("llm", fmt::format(R"("providers":[{{"name":"p","endpoint":"{}","model":"m"}}])", url)));
        REQUIRE(cfg);
        REQUIRE(cfg->llm.providers.front().endpoint == url);
        REQUIRE(cfg->http_mock.endpoint == "http://http-mock:8080"); /* the other section keeps its default */
    }
    auto cfg =
        parse_config(config_json("llm", R"("providers":[{"name":"p","endpoint":"https://a.example","model":""}])"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().message == "llm.providers[0].model must be non-empty");
    cfg = parse_config(config_json("llm", R"("system_prompt":"")"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().message == "llm.system_prompt must be non-empty");
}

TEST_CASE("config: an api_key is optional and refuses a control byte", "[core][config]") {
    auto absent =
        parse_config(config_json("llm", R"("providers":[{"name":"p","endpoint":"https://a.example","model":"m"}])"));
    REQUIRE(absent);
    CHECK(absent->llm.providers.front().api_key.empty());
    auto present = parse_config(config_json(
        "llm", R"("providers":[{"name":"p","endpoint":"https://a.example","api_key":"secret","model":"m"}])"));
    REQUIRE(present);
    CHECK(present->llm.providers.front().api_key == "secret");
    auto bad = parse_config(config_json(
        "llm", R"("providers":[{"name":"p","endpoint":"https://a.example","api_key":"bad\nkey","model":"m"}])"));
    REQUIRE(!bad);
    CHECK(bad.error().message == "llm.providers[0].api_key must carry no control byte");
    CHECK(!bad.error().message.contains("bad"));
}

/* The optional daily budget is a non-negative integer on each provider entry; a fractional, negative or past-int64
   value is named while the document is JSON, and a zero is the cap already reached. */
TEST_CASE("config: provider entries accept optional daily caps and integer cost rates", "[core][config]") {
    auto parsed = parse_config(
        config_json("llm", R"("providers":[{"name":"chat","endpoint":"https://a.example","model":"m",)"
                           R"("daily_token_cap":123456,"daily_cost_micros":9000000,)"
                           R"("input_cost_micros_per_mtok":2500000,"output_cost_micros_per_mtok":10000000}],)"
                           R"("embedding_providers":[{"name":"embed","endpoint":"https://e.example","model":"e",)"
                           R"("daily_token_cap":0,"daily_cost_micros":0}])"));
    REQUIRE(parsed);
    const auto& chat = parsed->llm.providers.at(0);
    CHECK(chat.daily_token_cap == 123456);
    CHECK(chat.daily_cost_micros == 9000000);
    CHECK(chat.input_cost_micros_per_mtok == 2500000);
    CHECK(chat.output_cost_micros_per_mtok == 10000000);
    const auto& embed = parsed->llm.embedding_providers.at(0);
    CHECK(embed.daily_token_cap == 0);
    CHECK(embed.daily_cost_micros == 0);
    CHECK_FALSE(embed.input_cost_micros_per_mtok.has_value());
    CHECK_FALSE(embed.output_cost_micros_per_mtok.has_value());

    for (const auto& [field, value] :
         std::vector<std::pair<std::string, std::string>>{{"daily_token_cap", "-1"},
                                                          {"daily_token_cap", "1.9"},
                                                          {"daily_token_cap", "18446744073709551616"},
                                                          {"daily_cost_micros", "-1"},
                                                          {"daily_cost_micros", "1.5"},
                                                          {"input_cost_micros_per_mtok", "-1"},
                                                          {"input_cost_micros_per_mtok", "0.1"},
                                                          {"output_cost_micros_per_mtok", "-1"},
                                                          {"output_cost_micros_per_mtok", "1e100"}}) {
        INFO(field << "=" << value);
        auto bad = parse_config(config_json(
            "llm", fmt::format(R"("providers":[{{"name":"chat","endpoint":"https://a.example","model":"m","{}":{}}}])",
                               field, value)));
        REQUIRE(!bad);
        CHECK(bad.error().code == ErrorCode::config_invalid);
        CHECK(bad.error().message.starts_with("llm.providers[0]." + field));
    }

    /* The parser's bound is repeated for a Config built in code, which never went through the JSON walk. */
    auto code = parse_config(config_json("llm", ""));
    REQUIRE(code);
    code->llm.providers.front().daily_cost_micros = -1;
    CHECK(validate_config(*code) == "llm.providers[0].daily_cost_micros must be >= 0");
}

} // namespace aw::smlq_sfw::core
