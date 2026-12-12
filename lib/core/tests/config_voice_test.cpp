/** @file config_voice_test.cpp The voice section's own rules: the on switch, the one engine, the tcp address refused
    by key and never echoed, the text bound that is a whole number, and the cache directory and its two bounds */

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <cstdint>
#include <string>

namespace aw::smlq_sfw::core {

namespace {

/* A document whose `voice` key is exactly `section`, over valid credentials. */
std::string config_json(const std::string& section) {
    return R"({"voice":)" + section +
           R"(,"telegram":{"api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1}})";
}

} // namespace

/* docs/CONFIGURATION.md § Keys, the `voice.*` rows: on by default, `piper` the one engine, a tcp address the
    composition root splits into the host and port the socket needs, at most 1,000 characters a request, and a note
    cache of a directory and two bounds. Every refusal names the setting and never the value. */
TEST_CASE("config: the voice section is a switch, one engine, an address, a text bound and a cache", "[core][config]") {
    const auto* const section = R"({"enabled":false,"engine":"piper","endpoint":"tcp://127.0.0.1:10200","max_chars":400,
        "cache_dir":"data/tts-cache","cache_max_entries":500,"cache_max_bytes":1073741824})";
    auto named = parse_config(config_json(section));
    const auto why = named ? std::string{} : named.error().message;
    INFO(why);
    REQUIRE(named);
    REQUIRE(!named->voice.enabled);
    REQUIRE(named->voice.engine == "piper");
    REQUIRE(named->voice.endpoint == "tcp://127.0.0.1:10200");
    REQUIRE(named->voice.endpoint.host() == "127.0.0.1");
    REQUIRE(named->voice.endpoint.port() == 10200);
    REQUIRE(named->voice.max_chars == 400U);
    REQUIRE(named->voice.cache_dir == "data/tts-cache");
    REQUIRE(named->voice.cache_max_entries == 500U);
    REQUIRE(named->voice.cache_max_bytes == std::uint64_t{1} << 30U);
    /* An empty directory is the cache's off switch, not an error. */
    REQUIRE(parse_config(config_json(R"({"cache_dir":""})"))->voice.cache_dir.empty());

    /* The address is checked while the document is still JSON: it has nowhere to put a path, a userinfo or a
       query, and the reason never echoes the text. */
    const std::string rule = "must be tcp://host:port with a DNS name or IPv4 host and port 1-65535";
    for (const char* address :
         {"", "tts:10200", "http://tts:10200", "tcp://tts", "tcp://:10200", "tcp://tts:0", "tcp://tts:70000",
          "tcp://tts:x", "tcp://u:secret@tts:10200", "tcp://tts:10200/x", "tcp://[::1]:10200", "tcp://tts:10200 "}) {
        INFO(address);
        auto bad = parse_config(config_json(fmt::format(R"({{"endpoint":"{}"}})", address)));
        REQUIRE(!bad);
        REQUIRE(bad.error().code == ErrorCode::config_invalid);
        REQUIRE(bad.error().message == fmt::format("voice.endpoint {}", rule));
        REQUIRE(!bad.error().message.contains("secret"));
    }

    /* The bound is a whole number of at least one character: a cap of 0 is a typo, because voice's off switch is
       `enabled`. */
    for (const char* bound : {"0", "-5", "1.5", "4294967296"}) {
        INFO(bound);
        auto bad = parse_config(config_json(fmt::format(R"({{"max_chars":{}}})", bound)));
        REQUIRE(!bad);
        REQUIRE(bad.error().code == ErrorCode::config_invalid);
        REQUIRE(bad.error().message.starts_with("voice.max_chars"));
    }

    /* The cache's two bounds are whole numbers of at least one, each inside its own type. */
    for (const char* bound : {"0", "-1", "2.5", "4294967296"}) {
        INFO(bound);
        auto bad = parse_config(config_json(fmt::format(R"({{"cache_max_entries":{}}})", bound)));
        REQUIRE(!bad);
        REQUIRE(bad.error().message.starts_with("voice.cache_max_entries"));
    }
    for (const char* bound : {"0", "-1", "1e3", "9223372036854775808"}) {
        INFO(bound);
        auto bad = parse_config(config_json(fmt::format(R"({{"cache_max_bytes":{}}})", bound)));
        REQUIRE(!bad);
        REQUIRE(bad.error().message.starts_with("voice.cache_max_bytes"));
    }
    /* The directory is logged, so a control byte in it is refused — and the reason never carries it. */
    auto forged = parse_config(config_json(R"({"cache_dir":"data/tts\ncache"})"));
    REQUIRE(!forged);
    REQUIRE(forged.error().code == ErrorCode::config_invalid);
    REQUIRE(forged.error().message == "voice.cache_dir must carry no control bytes");

    /* The rules hold for a Config built in code as well, which a test or a future host may do. */
    Config cfg;
    cfg.telegram.api_id = 1;
    cfg.telegram.api_hash = "abcdef0123456789abcdef0123456789";
    cfg.telegram.husband_user_id = 1;
    cfg.voice.engine = "rhvoice";
    REQUIRE(validate_config(cfg) == "voice.engine must be piper");
    cfg.voice.engine = "piper";
    cfg.voice.max_chars = 0;
    REQUIRE(validate_config(cfg) == "voice.max_chars must be > 0");
    cfg.voice.max_chars = 1;
    cfg.voice.cache_dir = "data/tts\ncache";
    REQUIRE(validate_config(cfg) == "voice.cache_dir must carry no control bytes");
    cfg.voice.cache_dir.clear();
    REQUIRE(validate_config(cfg).empty());
    cfg.voice.cache_max_entries = 0;
    REQUIRE(validate_config(cfg) == "voice.cache_max_entries must be > 0");
    cfg.voice.cache_max_entries = 1;
    cfg.voice.cache_max_bytes = 0;
    REQUIRE(validate_config(cfg) == "voice.cache_max_bytes must be > 0");
    cfg.voice.cache_max_bytes = 1;
    REQUIRE(validate_config(cfg).empty());

    /* A key nobody reads is named by its dot path. */
    auto typo = parse_config(config_json(R"({"engien":"piper"})"));
    REQUIRE(!typo);
    REQUIRE(typo.error().message == "unknown key 'voice.engien'");
}

} // namespace aw::smlq_sfw::core
