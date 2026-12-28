/** @file config_test.cpp parse_config, the documented defaults, config.base.json and the mode templates */

#include "core/config.hpp"
#include "scratch_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace aw::smlq_sfw::core {

namespace {

constexpr const char* kValidHash = "abcdef0123456789abcdef0123456789";

/* Valid credentials only; every other field keeps its default. Tests flip one field and call validate_config(). */
Config valid_config() {
    Config cfg;
    cfg.telegram.api_id = 12345;
    cfg.telegram.api_hash = kValidHash;
    cfg.telegram.husband_user_id = 1;
    return cfg;
}

} // namespace

/* The per-field validation cases are in config_validation_test.cpp, the llm section in config_llm_test.cpp:
   this file keeps what the parser accepts and what the defaults are. */

TEST_CASE("config: valid full JSON is parsed", "[core][config]") {
    auto cfg = parse_config(R"({
        "logging": {"level": "DEBUG", "file": "/var/log/smlq/service.log", "max_size_mb": 8, "max_files": 5},
        "telegram": {
            "api_id": 12345,
            "api_hash": "abcdef0123456789abcdef0123456789",
            "phone": "+15551234567",
            "husband_user_id": 5000000000,
            "tdlib_db_path": "/db",
            "auth_max_attempts": 5,
            "contact_rate": {"burst": 5, "refill_per_sec": 0.5},
            "message_rate": {"burst": 4, "refill_per_sec": 2},
            "outbound_rate": {"burst": 9, "refill_per_sec": 3}
        },
        "metrics_bind": "0.0.0.0:1"
    })");
    REQUIRE(cfg);
    REQUIRE(cfg->logging.level == "DEBUG");
    REQUIRE(cfg->logging.file == "/var/log/smlq/service.log");
    REQUIRE(cfg->logging.max_size_mb == 8);
    REQUIRE(cfg->logging.max_files == 5);
    REQUIRE(cfg->telegram.api_id == 12345);
    REQUIRE(cfg->telegram.api_hash == kValidHash);
    REQUIRE(cfg->telegram.phone == "+15551234567");
    REQUIRE(cfg->telegram.husband_user_id == 5000000000);
    REQUIRE(cfg->telegram.tdlib_db_path == "/db");
    REQUIRE(cfg->telegram.auth_max_attempts == 5);
    REQUIRE(cfg->telegram.contact_rate.burst == 5.0);
    REQUIRE(cfg->telegram.contact_rate.refill_per_sec == 0.5);
    REQUIRE(cfg->telegram.message_rate.burst == 4.0);
    REQUIRE(cfg->telegram.message_rate.refill_per_sec == 2.0);
    REQUIRE(cfg->telegram.outbound_rate.burst == 9.0);
    REQUIRE(cfg->metrics_bind == "0.0.0.0:1");
}

/* Every default, against the literals README documents rather than against Config{} itself: this is the test that
   fails when a default changes without the README, config.base.json and this table changing with it. */
TEST_CASE("config: omitted keys keep the documented defaults", "[core][config]") {
    auto cfg = parse_config(
        R"({"telegram": {"api_id": 1, "api_hash": "abcdef0123456789abcdef0123456789", "husband_user_id": 7}})");
    REQUIRE(cfg);
    const auto& tg = cfg->telegram;
    REQUIRE(tg.husband_user_id == 7);
    REQUIRE(tg.phone.empty());                             /* QR login */
    REQUIRE(tg.proxy.empty());                             /* a direct connection */
    REQUIRE(tg.tdlib_db_key.empty());                      /* TDLib's published default key, with a Warn at start */
    REQUIRE(tg.tdlib_db_path == "/var/lib/smlq/tdlib_db"); /* the example's container path, on the state volume */
    REQUIRE(tg.auth_max_attempts == 3);
    REQUIRE(tg.connect_timeout_sec == 60);
    REQUIRE(tg.connect_attempts == 5);
    REQUIRE(tg.receive_failure_limit == 3);
    /* A reply in a group is a broadcast: the default answers none of them (RULE-CHAT-12). */
    REQUIRE_FALSE(tg.answer_groups);

    /* The documented quotas: a contact 3 then one every 3 s, the husband 20 then 2 a second; one reply per chat every
       3 s with a burst of 2; 20 outbound requests a minute. */
    REQUIRE(tg.contact_rate.burst == 3.0);
    REQUIRE(tg.contact_rate.refill_per_sec == 1.0 / 3.0);
    REQUIRE(tg.husband_rate.burst == 20.0);
    REQUIRE(tg.husband_rate.refill_per_sec == 2.0);
    REQUIRE(tg.message_rate.burst == 2.0);
    REQUIRE(tg.message_rate.refill_per_sec == 1.0 / 3.0);
    REQUIRE(tg.outbound_rate.burst == 20.0);
    REQUIRE(tg.outbound_rate.refill_per_sec == 20.0 / 60.0);

    REQUIRE(cfg->llm.providers.size() == 1);
    REQUIRE(cfg->llm.providers.front().name == "local-chat");
    REQUIRE(cfg->llm.providers.front().endpoint == "http://llama-server-gpu:6969");
    REQUIRE(cfg->llm.providers.front().model == "qwen4-35b-a3b");
    REQUIRE(cfg->llm.providers.front().api_key.empty());
    REQUIRE_FALSE(cfg->llm.providers.front().dimension.has_value());
    REQUIRE_FALSE(cfg->llm.providers.front().daily_token_cap.has_value());
    REQUIRE_FALSE(cfg->llm.providers.front().daily_cost_micros.has_value());
    REQUIRE_FALSE(cfg->llm.providers.front().input_cost_micros_per_mtok.has_value());
    REQUIRE_FALSE(cfg->llm.providers.front().output_cost_micros_per_mtok.has_value());
    REQUIRE(cfg->llm.embedding_providers.size() == 1);
    REQUIRE(cfg->llm.embedding_providers.front().name == "local-embed");
    REQUIRE(cfg->llm.embedding_providers.front().endpoint == "http://llama-embed-cpu:6969");
    REQUIRE(cfg->llm.embedding_providers.front().model == "qwen3-embedding-0.6b");
    REQUIRE(cfg->llm.embedding_providers.front().api_key.empty());
    REQUIRE(cfg->llm.embedding_providers.front().dimension == 1024);
    REQUIRE(cfg->llm.rerank_endpoint == "http://llama-rerank-cpu:6969");
    REQUIRE(cfg->llm.rerank_model == "bge-reranker-v2-m3");
    /* The product's persona: the first and last lines as literals, and the full text against the constant the
       example is checked below to carry — so the C++ default, the example and this document cannot drift apart. */
    REQUIRE(cfg->llm.system_prompt.starts_with(
        "Ты — Саманта (Samantha Lambarquni), виртуальная жена пользователя в Telegram."));
    REQUIRE(cfg->llm.system_prompt.ends_with("и интима."));
    REQUIRE(!cfg->llm.system_prompt.ends_with('\n'));
    /* The reply's tool loop: one message may ask for work at most this many times. */
    REQUIRE(cfg->llm.tools.max_rounds == 4);
    REQUIRE(cfg->storage.path == "/var/lib/smlq/db/state.sqlite3"); /* the db_data volume, on the state root */
    REQUIRE(cfg->storage.retention_days == 365);
    REQUIRE(cfg->storage.trace_retention_days == 7);
    /* Facts are extracted after every reply, for the husband's chat only, and recalled at 0.6 confidence. */
    REQUIRE(cfg->facts.enabled);
    REQUIRE_FALSE(cfg->facts.extract_contacts);
    REQUIRE(cfg->facts.min_confidence == 0.6);
    /* The reply is written as a person types it: the two typos are on until the operator turns them off. */
    REQUIRE(cfg->brain.typos_enabled);
    /* And it arrives while it is written, as consecutive messages; off is the operator's one switch. */
    REQUIRE(cfg->brain.live_reply);
    /* Night is 22:00 to 08:00 local, as minutes after local midnight, and writing first is off until the owner says
       otherwise: two messages a chat a day at most, six hours apart, the quiet hours respected. */
    REQUIRE(cfg->quiet_hours.start_minute == 22 * 60);
    REQUIRE(cfg->quiet_hours.end_minute == 8 * 60);
    REQUIRE_FALSE(cfg->proactive.enabled);
    REQUIRE(cfg->proactive.cooldown_hours == 6);
    REQUIRE(cfg->proactive.daily_budget == 2);
    REQUIRE_FALSE(cfg->proactive.ignore_quiet_hours);
    /* A conversation is ten minutes: his message younger than that is `chatting`, and the turn's gate leaves the next
       word to the reply path. */
    REQUIRE(cfg->presence.chatting_window_min == 10);
    REQUIRE_FALSE(cfg->presence.defer_replies);
    REQUIRE(cfg->presence.deferred_max_age_hours == 12);
    /* Hearing is off until an operator names a transcriber; the caps are the documented 20 MiB and five minutes. */
    REQUIRE(cfg->media.transcription.endpoint.empty());
    REQUIRE(cfg->media.transcription.model.empty());
    REQUIRE(cfg->media.max_file_bytes == 20971520U);
    REQUIRE(cfg->media.voice_max_seconds == 300);
    REQUIRE(cfg->media.description_max_chars == 2000);
    REQUIRE(cfg->media.vision_model.empty());
    /* Seeing is on by default and a contact's image is not read; the image cap is the documented 20 MiB. */
    REQUIRE(cfg->media.vision_enabled);
    REQUIRE_FALSE(cfg->media.analyse_contacts);
    REQUIRE(cfg->media.max_image_bytes == 20971520U);
    /* The image generator calls the ComfyUI service by name, reads its templates from the shared workflow volume as
       the bot container mounts it, and writes a finished picture under the state root (docs/LLM.md § Drawing). */
    REQUIRE(cfg->image.endpoint == "http://comfyui:8188");
    REQUIRE(cfg->image.workflow_dir == "/var/lib/smlq/comfyui/workflows");
    REQUIRE(cfg->image.output_dir == "/var/lib/smlq/user");
    /* Speech is on, speaks to Piper where the Compose service listens, cuts a request at 1,000 characters and keeps
       what it synthesized in a directory of at most 2,000 notes and 2 GiB (docs/CONFIGURATION.md § Keys, the voice
       rows). */
    REQUIRE(cfg->voice.enabled);
    REQUIRE(cfg->voice.engine == "piper");
    REQUIRE(cfg->voice.endpoint == "tcp://tts:10200");
    REQUIRE(cfg->voice.max_chars == 1000);
    REQUIRE(cfg->voice.cache_dir == "/var/lib/smlq/tts-cache");
    REQUIRE(cfg->voice.cache_max_entries == 2000);
    REQUIRE(cfg->voice.cache_max_bytes == std::uint64_t{2} << 30U);
    /* The web is off and polls no feed until the operator turns it on; one fetch may take 10 s and read 1 MiB, and a
       document is remembered for 60 minutes (docs/CONFIGURATION.md § Keys, the web rows). */
    REQUIRE(!cfg->web.enabled);
    REQUIRE(cfg->web.feeds.empty());
    REQUIRE(cfg->web.fetch_timeout_sec == 10);
    REQUIRE(cfg->web.max_body_bytes == std::uint64_t{1} << 20U);
    REQUIRE(cfg->web.dedup_minutes == 60);
    /* MCP is off and names no server until the operator adds one (docs/CONFIGURATION.md § Keys, the mcp rows). */
    REQUIRE_FALSE(cfg->mcp.enabled);
    REQUIRE(cfg->mcp.servers.empty());
    REQUIRE(cfg->logging.level == "INFO");
    REQUIRE(cfg->logging.file == "smlq_sfw.log"); /* the working directory; the example moves it to the state volume */
    REQUIRE(cfg->logging.max_size_mb == 16);
    REQUIRE(cfg->logging.max_files == 3);
    REQUIRE(cfg->telemetry_enabled);
    REQUIRE(cfg->metrics_bind == "127.0.0.1:9090");
}

/* The one switch of the chunked delivery: off is read as off, so an operator who turns the live reply off gets the
   single message the setting promises and not the default. */
TEST_CASE("config: brain.live_reply off is read as off", "[core][config]") {
    auto cfg = parse_config(
        R"({"telegram": {"api_id": 1, "api_hash": "abcdef0123456789abcdef0123456789", "husband_user_id": 7},
            "brain": {"live_reply": false}})");
    REQUIRE(cfg);
    REQUIRE_FALSE(cfg->brain.live_reply);
    REQUIRE(cfg->brain.typos_enabled); /* the key beside it keeps its own default */
}

/* The one setting written as text: the loader decodes `HH:MM` into minutes after local midnight, so the two readers
   compare numbers and the file stays readable. */
TEST_CASE("config: the quiet-hours window is decoded from HH:MM", "[core][config]") {
    auto cfg = parse_config(
        R"({"telegram": {"api_id": 1, "api_hash": "abcdef0123456789abcdef0123456789", "husband_user_id": 7},
            "quiet_hours": {"start": "23:30", "end": "06:15"}})");
    REQUIRE(cfg);
    REQUIRE(cfg->quiet_hours.start_minute == (23 * 60) + 30);
    REQUIRE(cfg->quiet_hours.end_minute == (6 * 60) + 15);
    /* Midnight itself is a legal end of a window that wraps. */
    auto midnight = parse_config(
        R"({"telegram": {"api_id": 1, "api_hash": "abcdef0123456789abcdef0123456789", "husband_user_id": 7},
            "quiet_hours": {"start": "22:00", "end": "00:00"}})");
    REQUIRE(midnight);
    REQUIRE(midnight->quiet_hours.end_minute == 0);
}

/* The base is the template every mode extends, so its values are the defaults, key for key — checked through the
   parser, so a value edited in the file without the struct (or the reverse) fails here. It carries no credentials:
   the six telegram fields the modes fill in are absent, not placeholders. */
TEST_CASE("config: config.base.json carries the defaults", "[core][config]") {
    const auto path = std::filesystem::path(SMLQ_SFW_ROOT) / "app" / "config.base.json";
    std::ifstream in(path);
    REQUIRE(in.is_open());
    nlohmann::json doc =
        nlohmann::json::parse(std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
    REQUIRE(!doc.contains("extends"));
    REQUIRE(!doc.at("telegram").contains("api_id"));
    REQUIRE(!doc.at("telegram").contains("api_hash"));
    REQUIRE(!doc.at("telegram").contains("phone"));
    REQUIRE(!doc.at("telegram").contains("husband_user_id"));
    REQUIRE(!doc.at("telegram").contains("tdlib_db_key"));
    REQUIRE(!doc.at("telegram").contains("proxy"));
    doc.update(nlohmann::json{{"telegram", {{"api_id", 12345}, {"api_hash", kValidHash}, {"husband_user_id", 1}}}},
               /*merge_objects=*/true);
    auto cfg = parse_config(doc.dump());
    REQUIRE(cfg);
    const auto filled = valid_config();
    REQUIRE(cfg->telegram.api_id == filled.telegram.api_id);
    REQUIRE(cfg->telegram.api_hash == filled.telegram.api_hash);
    REQUIRE(cfg->telegram.husband_user_id == filled.telegram.husband_user_id);
    REQUIRE(cfg->telegram.phone == filled.telegram.phone);
    REQUIRE(cfg->telegram.tdlib_db_path == filled.telegram.tdlib_db_path);
    REQUIRE(cfg->telegram.tdlib_db_key == filled.telegram.tdlib_db_key);
    REQUIRE(cfg->telegram.auth_max_attempts == filled.telegram.auth_max_attempts);
    REQUIRE(cfg->telegram.connect_timeout_sec == filled.telegram.connect_timeout_sec);
    REQUIRE(cfg->telegram.connect_attempts == filled.telegram.connect_attempts);
    REQUIRE(cfg->telegram.receive_failure_limit == filled.telegram.receive_failure_limit);
    REQUIRE(cfg->telegram.proxy == filled.telegram.proxy);
    REQUIRE(cfg->telegram.answer_groups == filled.telegram.answer_groups);
    REQUIRE(cfg->telegram.contact_rate.burst == filled.telegram.contact_rate.burst);
    REQUIRE(cfg->telegram.contact_rate.refill_per_sec == filled.telegram.contact_rate.refill_per_sec);
    REQUIRE(cfg->telegram.husband_rate.burst == filled.telegram.husband_rate.burst);
    REQUIRE(cfg->telegram.husband_rate.refill_per_sec == filled.telegram.husband_rate.refill_per_sec);
    REQUIRE(cfg->telegram.message_rate.burst == filled.telegram.message_rate.burst);
    REQUIRE(cfg->telegram.message_rate.refill_per_sec == filled.telegram.message_rate.refill_per_sec);
    REQUIRE(cfg->telegram.outbound_rate.burst == filled.telegram.outbound_rate.burst);
    REQUIRE(cfg->telegram.outbound_rate.refill_per_sec == filled.telegram.outbound_rate.refill_per_sec);
    CHECK(cfg->llm.providers == filled.llm.providers);
    CHECK(cfg->llm.embedding_providers == filled.llm.embedding_providers);
    CHECK(cfg->llm.use_mock == filled.llm.use_mock);
    CHECK(cfg->http_mock.endpoint == filled.http_mock.endpoint);
    CHECK(cfg->llm.rerank_endpoint == filled.llm.rerank_endpoint);
    CHECK(cfg->llm.rerank_model == filled.llm.rerank_model);
    /* The example carries the persona as one JSON string with \n escapes; parsed, it must be the default byte for
       byte — a typo in either copy fails here rather than silently changing the character. */
    CHECK(cfg->llm.system_prompt == filled.llm.system_prompt);
    CHECK(cfg->llm.tools.max_rounds == filled.llm.tools.max_rounds);
    REQUIRE(cfg->storage.path == filled.storage.path);
    REQUIRE(cfg->storage.retention_days == filled.storage.retention_days);
    REQUIRE(cfg->storage.trace_retention_days == filled.storage.trace_retention_days);
    REQUIRE(cfg->facts.enabled == filled.facts.enabled);
    REQUIRE(cfg->facts.extract_contacts == filled.facts.extract_contacts);
    REQUIRE(cfg->facts.min_confidence == filled.facts.min_confidence);
    REQUIRE(cfg->brain.typos_enabled == filled.brain.typos_enabled);
    REQUIRE(cfg->brain.live_reply == filled.brain.live_reply);
    REQUIRE(cfg->quiet_hours.start_minute == filled.quiet_hours.start_minute);
    REQUIRE(cfg->quiet_hours.end_minute == filled.quiet_hours.end_minute);
    REQUIRE(cfg->proactive.enabled == filled.proactive.enabled);
    REQUIRE(cfg->proactive.cooldown_hours == filled.proactive.cooldown_hours);
    REQUIRE(cfg->proactive.daily_budget == filled.proactive.daily_budget);
    REQUIRE(cfg->proactive.ignore_quiet_hours == filled.proactive.ignore_quiet_hours);
    REQUIRE(cfg->presence.chatting_window_min == filled.presence.chatting_window_min);
    REQUIRE(cfg->presence.defer_replies == filled.presence.defer_replies);
    REQUIRE(cfg->presence.deferred_max_age_hours == filled.presence.deferred_max_age_hours);
    REQUIRE(cfg->media.transcription.endpoint == filled.media.transcription.endpoint);
    REQUIRE(cfg->media.transcription.model == filled.media.transcription.model);
    REQUIRE(cfg->media.max_file_bytes == filled.media.max_file_bytes);
    REQUIRE(cfg->media.voice_max_seconds == filled.media.voice_max_seconds);
    REQUIRE(cfg->media.vision_enabled == filled.media.vision_enabled);
    REQUIRE(cfg->media.analyse_contacts == filled.media.analyse_contacts);
    REQUIRE(cfg->media.max_image_bytes == filled.media.max_image_bytes);
    REQUIRE(cfg->image.endpoint == filled.image.endpoint);
    REQUIRE(cfg->image.workflow_dir == filled.image.workflow_dir);
    REQUIRE(cfg->image.output_dir == filled.image.output_dir);
    REQUIRE(cfg->voice.enabled == filled.voice.enabled);
    REQUIRE(cfg->voice.engine == filled.voice.engine);
    REQUIRE(cfg->voice.endpoint == filled.voice.endpoint);
    REQUIRE(cfg->voice.max_chars == filled.voice.max_chars);
    REQUIRE(cfg->voice.cache_dir == filled.voice.cache_dir);
    REQUIRE(cfg->voice.cache_max_entries == filled.voice.cache_max_entries);
    REQUIRE(cfg->voice.cache_max_bytes == filled.voice.cache_max_bytes);
    REQUIRE(cfg->web.enabled == filled.web.enabled);
    REQUIRE(cfg->web.feeds == filled.web.feeds);
    REQUIRE(cfg->web.fetch_timeout_sec == filled.web.fetch_timeout_sec);
    REQUIRE(cfg->web.max_body_bytes == filled.web.max_body_bytes);
    REQUIRE(cfg->web.dedup_minutes == filled.web.dedup_minutes);
    REQUIRE(cfg->mcp.enabled == filled.mcp.enabled);
    REQUIRE(cfg->mcp.servers.empty());
    REQUIRE(cfg->logging.level == filled.logging.level);
    REQUIRE(cfg->logging.max_size_mb == filled.logging.max_size_mb);
    REQUIRE(cfg->logging.max_files == filled.logging.max_files);
    REQUIRE(cfg->telemetry_enabled == filled.telemetry_enabled);
    REQUIRE(cfg->metrics_bind == filled.metrics_bind);
}

TEST_CASE("config: tdlib_db_key is hex-decoded to the bytes TDLib takes, upper case included", "[core][config]") {
    /* 16 bytes: 0x00..0x0f, so every nibble and the NUL byte go through. */
    auto key = parse_tdlib_db_key("000102030405060708090a0b0c0d0e0f");
    REQUIRE(key);
    REQUIRE(key->size() == 16);
    REQUIRE(*key == std::string("\x00\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x0e\x0f", 16));
    auto upper = parse_tdlib_db_key("0A1B2C3D4E5F60718293A4B5C6D7E8F9");
    REQUIRE(upper);
    REQUIRE(*upper == std::string("\x0a\x1b\x2c\x3d\x4e\x5f\x60\x71\x82\x93\xa4\xb5\xc6\xd7\xe8\xf9", 16));

    /* The JSON carries the hex text as written; the channel decodes it. */
    auto cfg = parse_config(R"({"telegram": {"api_id": 1, "api_hash": "abcdef0123456789abcdef0123456789",
                                   "husband_user_id": 7, "tdlib_db_key": "000102030405060708090a0b0c0d0e0f"}})");
    REQUIRE(cfg);
    REQUIRE(cfg->telegram.tdlib_db_key == "000102030405060708090a0b0c0d0e0f");
}

TEST_CASE("config: a malformed tdlib_db_key is rejected by name without echoing it", "[core][config]") {
    for (const char* key : {
             "leaky0a1b2c3d4e5f60718293a4b5c6d7e8", /* odd length */
             "leakyzz3d4e5f60718293a4b5c6d7e8f9",   /* not a digit */
             "leaky",                               /* too short */
             "0x0a1b2c3d4e5f60718293a4b5c6d7e8f9",  /* a prefix is not hex */
         }) {
        INFO(key);
        auto cfg = valid_config();
        cfg.telegram.tdlib_db_key = key;
        const auto message = validate_config(cfg);
        REQUIRE(message.starts_with("telegram.tdlib_db_key"));
        REQUIRE(!message.contains("leaky"));
    }

    auto cfg = valid_config();
    cfg.telegram.tdlib_db_key = ""; /* empty: TDLib's default key, the channel warns about it */
    REQUIRE(validate_config(cfg).empty());
    cfg.telegram.tdlib_db_key = "0a1b2c3d4e5f60718293a4b5c6d7e8f9"; /* exactly the floor */
    REQUIRE(validate_config(cfg).empty());
}

/* The validator checks the key's shape without building its bytes — core cannot wipe a string — so the predicate is
   held to the decoder's answer on every sample the cases above use, the decoder being the oracle, and the validator
   to the decoder's own message. CONFIGURATION § Keys, the tdlib_db_key row: "at least 16 bytes" — pinned on both
   sides of the boundary by the one-byte-under sample, the only input here that reaches the "at least" message, and
   by the floor. An empty key is not the predicate's to admit: it is TDLib's default key, which the validator passes
   and the channel warns about. */
TEST_CASE("config: is_tdlib_db_key_hex agrees with the decoder, and the validator keeps the decoder's messages",
          "[core][config]") {
    for (const char* key : {
             "leaky0a1b2c3d4e5f60718293a4b5c6d7e8", /* odd length */
             "leakyzz3d4e5f60718293a4b5c6d7e8f9",   /* not a digit */
             "leaky",                               /* too short */
             "0x0a1b2c3d4e5f60718293a4b5c6d7e8f9",  /* a prefix is not hex */
             "0a1b2c3d4e5f60718293a4b5c6d7e8",      /* well-shaped, one byte under the floor */
             "0a1b2c3d4e5f60718293a4b5c6d7e8f9",    /* exactly the floor */
             "000102030405060708090a0b0c0d0e0f",    /* 16 bytes, the NUL byte included */
             "0A1B2C3D4E5F60718293A4B5C6D7E8F9",    /* upper case */
         }) {
        INFO(key);
        const auto decoded = parse_tdlib_db_key(key);
        CHECK(is_tdlib_db_key_hex(key) == decoded.has_value());

        auto cfg = valid_config();
        cfg.telegram.tdlib_db_key = key;
        CHECK(validate_config(cfg) == (decoded ? std::string{} : decoded.error()));
    }
    /* The decoder refuses the empty key too: only the validator's own guard admits it. */
    CHECK(is_tdlib_db_key_hex("") == parse_tdlib_db_key("").has_value());
}

/* Every mode template resolves its own base and reaches the parser: the only failure is the placeholder credential,
   reported by name and never echoed. A broken `extends`, a syntax slip or a typo'd key left in a template fails
   here, by the test that reads the real files. The production template carries a second placeholder, the session
   key (DEPLOYMENT § Session at rest): with its three credentials filled it must fail on `telegram.tdlib_db_key`
   alone, so a first production start cannot run on TDLib's published default key. The local templates keep the
   empty key — a development session keeps the default and its Warn. */
TEST_CASE("config: every mode example is rejected by name without echoing the placeholder", "[core][config]") {
    const auto root = std::filesystem::path(SMLQ_SFW_ROOT);
    constexpr auto examples =
        std::to_array<const char*>({"app/config.local.json.example", "app/config.local-swap.json.example",
                                    "app/config.local-docker.json.example", "app/config.local-wiremock.json.example",
                                    "app/config.local-docker-wiremock.json.example", "app/config.prod.json.example"});
    for (const char* example : examples) {
        INFO(example);
        auto cfg = load_config_file(root / example);
        REQUIRE(!cfg);
        REQUIRE(cfg.error().code == ErrorCode::config_invalid);
        CHECK(cfg.error().message.contains("telegram.api_id must be > 0"));
        CHECK(!cfg.error().message.contains("YOUR_API_HASH"));
    }

    /* A scratch `app/`: `extends` is resolved beside the file that names it, so the base is copied next to the
       filled copy of the production template, read as JSON like the base above. */
    TempDir scratch("smlq_cfg_prod_placeholder");
    std::filesystem::copy_file(root / "app" / "config.base.json", scratch.file("config.base.json"));
    std::ifstream in(root / "app" / "config.prod.json.example");
    REQUIRE(in.is_open());
    nlohmann::json prod =
        nlohmann::json::parse(std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
    prod.at("telegram").at("api_id") = 12345;
    prod.at("telegram").at("api_hash") = kValidHash;
    prod.at("telegram").at("husband_user_id") = 1;
    /* Closed before it is checked: the last bytes leave the stream at the close, so a write that fails is named
       here and not as the read failure it would become below. */
    std::ofstream out(scratch.file("config.prod.json"), std::ios::binary);
    out << prod.dump();
    out.close();
    REQUIRE(out.good());
    auto filled = load_config_file(scratch.file("config.prod.json"));
    REQUIRE(!filled);
    REQUIRE(filled.error().code == ErrorCode::config_invalid);
    /* The key rule alone: the credentials pass, and the message names the setting without the placeholder. The help
       text it carries is not asserted on. */
    CHECK(filled.error().message.contains("telegram.tdlib_db_key"));
    CHECK(!filled.error().message.contains("GENERATE_WITH"));
    CHECK(!filled.error().message.contains("telegram.api_"));
    CHECK(!filled.error().message.contains("husband_user_id"));
}

/* CONFIGURATION § Validation: "The file is capped at 1 MiB". The literal, not the constant, so the document cannot
   drift from the ceiling; the boundary is exact, so a cap that moved in either direction fails here. */
TEST_CASE("config: a config file is capped at 1 MiB", "[core][config]") {
    REQUIRE(kMaxConfigFileBytes == 1U << 20U);
    /* A valid document of the requested size: without the cap both of these would parse, so the size is what the
       test discriminates on, not the syntax. */
    const std::string head = R"({"logging":{"file":")";
    const std::string tail =
        R"("},"telegram":{"api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1}})";
    REQUIRE(head.size() + tail.size() < kMaxConfigFileBytes);
    const auto write = [&](std::size_t total) {
        const auto path = std::filesystem::temp_directory_path() / fmt::format("smlq_cfg_cap_{}.json", total);
        std::ofstream(path, std::ios::binary) << head << std::string(total - head.size() - tail.size(), 'a') << tail;
        return path;
    };

    const auto at_cap = write(kMaxConfigFileBytes);
    auto parsed = load_config_file(at_cap);
    REQUIRE(parsed);
    REQUIRE(parsed->logging.file.size() == kMaxConfigFileBytes - head.size() - tail.size());
    std::filesystem::remove(at_cap);

    const auto over_cap = write(kMaxConfigFileBytes + 1);
    auto refused = load_config_file(over_cap);
    std::filesystem::remove(over_cap);
    REQUIRE(!refused);
    REQUIRE(refused.error().code == ErrorCode::config_read_fail);
    REQUIRE(refused.error().message.contains("1048576"));
}

TEST_CASE("config: missing file is config_read_fail", "[core][config]") {
    auto cfg = load_config_file(std::filesystem::path("/nonexistent/smlq_config.json"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_read_fail);
}

} // namespace aw::smlq_sfw::core
