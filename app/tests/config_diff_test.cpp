/** @file config_diff_test.cpp changed_keys: a change in every leaf of core::Config names every dotted key once — the
    four late sections and the three scattered leaves included — and a change in one leaf names that key alone */

#include "config_diff.hpp"

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace app = aw::smlq_sfw::app;
namespace core = aw::smlq_sfw::core;

namespace {

/* The leaves the diff grew by after the MCP, Web, Voice and Presence sections and the late leaves of three older
   sections: 79 keys in all, these 20 among them, each named once. */
constexpr auto kLateKeys = std::to_array<std::string_view>({
    "llm.min_timeout_sec",
    "llm.tools.max_rounds",
    "presence.chatting_window_min",
    "presence.defer_replies",
    "presence.deferred_max_age_hours",
    "image.submit_timeout_sec",
    "voice.enabled",
    "voice.engine",
    "voice.endpoint",
    "voice.max_chars",
    "voice.cache_dir",
    "voice.cache_max_entries",
    "voice.cache_max_bytes",
    "web.enabled",
    "web.feeds",
    "web.fetch_timeout_sec",
    "web.max_body_bytes",
    "web.dedup_minutes",
    "mcp.enabled",
    "mcp.servers",
});

/* The whole answer for a configuration that differs in every leaf, in the order the diff names them — core::Config's
   own: a leaf renamed while another is left out keeps the count and differs here. */
constexpr auto kEveryKey = std::to_array<std::string_view>({
    "telegram.api_id",
    "telegram.api_hash",
    "telegram.phone",
    "telegram.tdlib_db_path",
    "telegram.husband_user_id",
    "telegram.auth_max_attempts",
    "telegram.connect_timeout_sec",
    "telegram.connect_attempts",
    "telegram.receive_failure_limit",
    "telegram.proxy",
    "telegram.tdlib_db_key",
    "telegram.answer_groups",
    "telegram.contact_rate.burst",
    "telegram.contact_rate.refill_per_sec",
    "telegram.husband_rate.burst",
    "telegram.husband_rate.refill_per_sec",
    "telegram.message_rate.burst",
    "telegram.message_rate.refill_per_sec",
    "telegram.outbound_rate.burst",
    "telegram.outbound_rate.refill_per_sec",

    "llm.providers",
    "llm.embedding_providers",
    "llm.system_prompt",
    "llm.rerank_endpoint",
    "llm.rerank_model",
    "llm.use_mock",
    "llm.min_timeout_sec",
    "llm.tools.max_rounds",

    "http_mock.endpoint",

    "logging.level",
    "logging.file",
    "logging.max_size_mb",
    "logging.max_files",

    "storage.path",
    "storage.retention_days",
    "storage.trace_retention_days",

    "facts.enabled",
    "facts.extract_contacts",
    "facts.min_confidence",

    "brain.typos_enabled",
    "brain.live_reply",

    "quiet_hours.start",
    "quiet_hours.end",

    "proactive.enabled",
    "proactive.cooldown_hours",
    "proactive.daily_budget",
    "proactive.ignore_quiet_hours",

    "presence.chatting_window_min",
    "presence.defer_replies",
    "presence.deferred_max_age_hours",

    "media.transcription.endpoint",
    "media.transcription.model",
    "media.max_file_bytes",
    "media.voice_max_seconds",
    "media.vision_enabled",
    "media.analyse_contacts",
    "media.max_image_bytes",
    "media.description_max_chars",
    "media.vision_model",

    "image.endpoint",
    "image.workflow_dir",
    "image.output_dir",
    "image.submit_timeout_sec",

    "voice.enabled",
    "voice.engine",
    "voice.endpoint",
    "voice.max_chars",
    "voice.cache_dir",
    "voice.cache_max_entries",
    "voice.cache_max_bytes",

    "web.enabled",
    "web.feeds",
    "web.fetch_timeout_sec",
    "web.max_body_bytes",
    "web.dedup_minutes",

    "mcp.enabled",
    "mcp.servers",

    "telemetry_enabled",
    "metrics_bind",
});

/* One `http` MCP server with the struct's defaults everywhere but its name and endpoint: the loader's rules do not
   apply to a struct the diff reads. */
[[nodiscard]] core::McpServerSettings http_server(std::string_view name) {
    core::McpServerSettings server;
    server.name = name;
    server.endpoint = "http://127.0.0.1:9/mcp";
    return server;
}

/* A copy of `was` with every leaf changed, by hand, because core::Config has no reflection. The diff reads the struct
   and not a document, so a value the loader would refuse is legal here: `voice.engine` has the one legal name, and
   two valid documents cannot differ in it. */
[[nodiscard]] core::Config every_leaf_changed(const core::Config& was) {
    core::Config now = was;
    now.telegram.api_id += 1;
    now.telegram.api_hash = "other-api-hash";
    now.telegram.phone = "+15550001100";
    now.telegram.tdlib_db_path = "/tmp/other-tdlib";
    now.telegram.husband_user_id += 1;
    now.telegram.auth_max_attempts += 1;
    now.telegram.connect_timeout_sec += 1;
    now.telegram.connect_attempts += 1;
    now.telegram.receive_failure_limit += 1;
    now.telegram.proxy = "tg://proxy?server=example.test&port=443&secret=secret";
    now.telegram.tdlib_db_key = "00112233445566778899aabbccddeeff";
    now.telegram.answer_groups = true;
    now.telegram.contact_rate.burst += 1;
    now.telegram.contact_rate.refill_per_sec += 1;
    now.telegram.husband_rate.burst += 1;
    now.telegram.husband_rate.refill_per_sec += 1;
    now.telegram.message_rate.burst += 1;
    now.telegram.message_rate.refill_per_sec += 1;
    now.telegram.outbound_rate.burst += 1;
    now.telegram.outbound_rate.refill_per_sec += 1;
    now.llm.providers.at(0).model = "other-chat";
    now.llm.embedding_providers.at(0).model = "other-embed";
    now.llm.system_prompt = "other persona";
    now.llm.rerank_endpoint = "http://other-rerank:6969";
    now.llm.rerank_model = "other-rerank-model";
    now.llm.use_mock = true;
    now.llm.min_timeout_sec = 7;
    now.llm.tools.max_rounds = 9;
    now.http_mock.endpoint = core::Endpoint::parse("http://other-mock:8080").value();
    now.logging.level = "DEBUG";
    now.logging.file = "other.log";
    now.logging.max_size_mb += 1;
    now.logging.max_files += 1;
    now.storage.path = "/tmp/other-state.sqlite3";
    now.storage.retention_days += 1;
    now.storage.trace_retention_days += 1;
    now.facts.enabled = false;
    now.facts.extract_contacts = true;
    now.facts.min_confidence = 0.9;
    now.brain.typos_enabled = false;
    now.brain.live_reply = false;
    now.quiet_hours.start_minute += 1;
    now.quiet_hours.end_minute += 1;
    now.proactive.enabled = true;
    now.proactive.cooldown_hours += 1;
    now.proactive.daily_budget += 1;
    now.proactive.ignore_quiet_hours = true;
    now.presence.chatting_window_min += 1;
    now.presence.defer_replies = true;
    now.presence.deferred_max_age_hours += 1;
    now.media.transcription.endpoint = "http://other-whisper:9000";
    now.media.transcription.model = "other-whisper";
    now.media.max_file_bytes += 1;
    now.media.voice_max_seconds += 1;
    now.media.vision_enabled = false;
    now.media.analyse_contacts = true;
    now.media.max_image_bytes += 1;
    now.media.description_max_chars += 1;
    now.media.vision_model = "other-vision";
    now.image.endpoint = core::Endpoint::parse("http://other-comfy:8188").value();
    now.image.workflow_dir = "/tmp/other-workflows";
    now.image.output_dir = "/tmp/other-user";
    now.image.submit_timeout_sec = 234;
    now.voice.enabled = false;
    now.voice.engine = "other-engine";
    now.voice.endpoint = core::TcpEndpoint::parse("tcp://other-tts:10200").value();
    now.voice.max_chars += 1;
    now.voice.cache_dir = "/tmp/other-tts-cache";
    now.voice.cache_max_entries += 1;
    now.voice.cache_max_bytes += 1;
    now.web.enabled = true;
    now.web.feeds = {"https://example.test/other.xml"};
    now.web.fetch_timeout_sec += 1;
    now.web.max_body_bytes += 1;
    now.web.dedup_minutes += 1;
    now.mcp.enabled = true;
    now.mcp.servers = {http_server("srv")};
    now.telemetry_enabled = false;
    now.metrics_bind = core::MetricsBind::parse("127.0.0.1:9099").value();
    return now;
}

} // namespace

TEST_CASE("config_diff: a change in every leaf names every dotted key once", "[app][reload]") {
    const core::Config was;
    const auto keys = app::changed_keys(was, every_leaf_changed(was));

    /* The 59 leaves the diff always had and the 20 late ones; a leaf left out or named twice moves the count. */
    REQUIRE(keys.size() == 79);
    for (const auto& key : keys)
        CHECK(std::ranges::count(keys, key) == 1);
    /* By name as well, so a leaf left out is the one the failure prints. */
    for (const auto key : kLateKeys) {
        INFO(key);
        CHECK(std::ranges::count(keys, key) == 1);
    }
    /* And whole: the failure prints both lists, so a renamed leaf is seen next to the one it displaced. */
    REQUIRE(keys == std::vector<std::string>(kEveryKey.begin(), kEveryKey.end()));
}

/* The other side of the diff: a leaf that did not change is not named, which is what answers `unchanged` for a file
   rewritten with nothing in it changed. */
TEST_CASE("config_diff: one changed leaf is the one key named", "[app][reload]") {
    const core::Config was;
    core::Config now = was;
    now.mcp.servers = {http_server("srv")};

    CHECK(app::changed_keys(was, now) == std::vector<std::string>{"mcp.servers"});
}
