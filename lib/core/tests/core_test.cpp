/** @file core_test.cpp error-code names, enum discriminators, the HasTraceFirst concept and the int64 JSON reader */

#include "core/channel/message.hpp"
#include "core/channel/queries.hpp"
#include "core/error.hpp"
#include "core/events/envelope.hpp"
#include "core/json/read.hpp"
#include "core/types.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>

namespace aw::smlq_sfw::core {

TEST_CASE("core: error codes have names", "[core]") {
    Error err(ErrorCode::channel_auth_fail, "auth failed", "0123456789abcdef");
    REQUIRE(err.code_name() == "channel_auth_fail");
}

TEST_CASE("core: every error code has a stable name", "[core]") {
    const std::array<std::pair<ErrorCode, std::string_view>, 65> table{{
        {ErrorCode::success, "success"},
        {ErrorCode::channel_auth_fail, "channel_auth_fail"},
        {ErrorCode::channel_connection_fail, "channel_connection_fail"},
        {ErrorCode::channel_filter_rejected, "channel_filter_rejected"},
        {ErrorCode::channel_rate_limit, "channel_rate_limit"},
        {ErrorCode::channel_send_fail, "channel_send_fail"},
        {ErrorCode::channel_query_fail, "channel_query_fail"},
        {ErrorCode::permission_denied, "permission_denied"},
        {ErrorCode::confirmation_required, "confirmation_required"},
        {ErrorCode::confirmation_expired, "confirmation_expired"},
        {ErrorCode::bus_handler_fail, "bus_handler_fail"},
        {ErrorCode::bus_publish_fail, "bus_publish_fail"},
        {ErrorCode::llm_unavailable, "llm_unavailable"},
        {ErrorCode::llm_timeout, "llm_timeout"},
        {ErrorCode::llm_invalid_response, "llm_invalid_response"},
        {ErrorCode::llm_rate_limited, "llm_rate_limited"},
        {ErrorCode::embedding_dimension_mismatch, "embedding_dimension_mismatch"},
        {ErrorCode::llm_stream_timeout, "llm_stream_timeout"},
        {ErrorCode::storage_unavailable, "storage_unavailable"},
        {ErrorCode::storage_query_fail, "storage_query_fail"},
        {ErrorCode::memory_db_busy, "memory_db_busy"},
        {ErrorCode::memory_schema_error, "memory_schema_error"},
        {ErrorCode::fact_confidence_invalid, "fact_confidence_invalid"},
        {ErrorCode::memory_import_invalid, "memory_import_invalid"},
        {ErrorCode::deferred_turn_store_failed, "deferred_turn_store_failed"},
        {ErrorCode::note_limit_reached, "note_limit_reached"},
        {ErrorCode::note_text_invalid, "note_text_invalid"},
        {ErrorCode::management_store_failed, "management_store_failed"},
        {ErrorCode::brain_processing_fail, "brain_processing_fail"},
        {ErrorCode::personality_data_unavailable, "personality_data_unavailable"},
        {ErrorCode::mood_state_invalid, "mood_state_invalid"},
        {ErrorCode::proactive_rate_limited, "proactive_rate_limited"},
        {ErrorCode::proactive_quiet_hours, "proactive_quiet_hours"},
        {ErrorCode::config_read_fail, "config_read_fail"},
        {ErrorCode::config_parse_fail, "config_parse_fail"},
        {ErrorCode::config_invalid, "config_invalid"},
        {ErrorCode::config_reload_failed, "config_reload_failed"},
        {ErrorCode::tool_unknown, "tool_unknown"},
        {ErrorCode::tool_arguments_invalid, "tool_arguments_invalid"},
        {ErrorCode::tool_timeout, "tool_timeout"},
        {ErrorCode::tool_unavailable, "tool_unavailable"},
        {ErrorCode::tool_rounds_exceeded, "tool_rounds_exceeded"},
        {ErrorCode::tool_calls_exceeded, "tool_calls_exceeded"},
        {ErrorCode::invalid_operation, "invalid_operation"},
        {ErrorCode::http_unavailable, "http_unavailable"},
        {ErrorCode::http_timeout, "http_timeout"},
        {ErrorCode::http_body_too_large, "http_body_too_large"},
        {ErrorCode::media_too_large, "media_too_large"},
        {ErrorCode::media_download_fail, "media_download_fail"},
        {ErrorCode::transcription_fail, "transcription_fail"},
        {ErrorCode::vision_fail, "vision_fail"},
        {ErrorCode::media_unsupported, "media_unsupported"},
        {ErrorCode::comfy_job_fail, "comfy_job_fail"},
        {ErrorCode::comfy_output_invalid, "comfy_output_invalid"},
        {ErrorCode::external_timeout, "external_timeout"},
        {ErrorCode::photo_rejected, "photo_rejected"},
        {ErrorCode::tts_synthesis_fail, "tts_synthesis_fail"},
        {ErrorCode::tts_cache_error, "tts_cache_error"},
        {ErrorCode::web_content_rejected, "web_content_rejected"},
        {ErrorCode::web_fetch_fail, "web_fetch_fail"},
        {ErrorCode::media_transfer_fail, "media_transfer_fail"},
        {ErrorCode::mcp_unavailable, "mcp_unavailable"},
        {ErrorCode::mcp_timeout, "mcp_timeout"},
        {ErrorCode::mcp_protocol_error, "mcp_protocol_error"},
        {ErrorCode::mcp_tool_unknown, "mcp_tool_unknown"},
    }};
    for (const auto& [code, name] : table) {
        REQUIRE(Error(code, "m").code_name() == name);
    }
}

TEST_CASE("core: the channel query bounds are the contract, not each caller's choice", "[core]") {
    STATIC_REQUIRE(channel::kMaxMessages == 50);
    STATIC_REQUIRE(channel::kMaxChats == 50);
    STATIC_REQUIRE(channel::kMaxSearchedChats == 20);
    /* A query is an ordinary polymorphic contract: the tool executor above it owns one through the interface. */
    STATIC_REQUIRE(std::has_virtual_destructor_v<channel::IChannelQueries>);
    STATIC_REQUIRE(!std::is_copy_constructible_v<channel::IChannelQueries>);
}

TEST_CASE("core: unknown error code maps to 'unknown'", "[core]") {
    /* Value read at runtime so the analyzer does not flag a constant out-of-range enum cast. */
    volatile std::uint16_t raw = 9999;
    REQUIRE(Error(static_cast<ErrorCode>(static_cast<std::uint16_t>(raw)), "m").code_name() == "unknown");
}

TEST_CASE("core: Error keeps message and trace id", "[core]") {
    Error with_trace(ErrorCode::llm_timeout, "slow", "0123456789abcdef");
    REQUIRE(with_trace.message == "slow");
    REQUIRE(with_trace.trace_id == "0123456789abcdef");
    REQUIRE(Error(ErrorCode::success, "ok").trace_id.empty());
    /* The failure carries the same trace type as the event it belongs to, so it can be handed back unchanged. */
    STATIC_REQUIRE(std::same_as<decltype(Error::trace_id), TraceId>);
}

/* The discriminators a feature branches on are enums, not strings (AGENTS.md: no raw strings at boundaries).
   Their values are part of the contract — the channel's media kinds — so a rename is a deliberate change caught
   here, not a silent miss in a distant switch. */
TEST_CASE("core: message discriminators are enums with their documented values", "[core][types]") {
    using channel::Attachment;
    using channel::MediaKind;

    REQUIRE(std::uint8_t(MediaKind::photo) == 1);
    REQUIRE(std::uint8_t(MediaKind::voice) == 2);
    /* The seeing phase's two were appended, so the hearing values above are unchanged. */
    REQUIRE(std::uint8_t(MediaKind::sticker) == 5);
    REQUIRE(std::uint8_t(MediaKind::video_note) == 6);
    REQUIRE(Attachment{}.kind == MediaKind::unknown); /* an attachment is untyped until a channel says otherwise */
}

/* What the concept rejects, as far as every toolchain enforces it. The member check is unconditional. The
   position check runs only for a standard-layout message (envelope.hpp), which excludes any struct holding
   TraceId on MSVC Debug — so `Shifted` is asserted under exactly the concept's own condition, and a toolchain
   where it is standard-layout must reject it. */
TEST_CASE("core: HasTraceFirst rejects a message without a usable leading trace_id", "[core][events]") {
    struct Shifted {
        std::int64_t before{};
        TraceId trace_id;
    };
    struct Missing {
        std::string text;
    };
    struct WrongType {
        std::int64_t trace_id{};
    };
    struct Accessor {
        TraceId trace_id_;
        [[nodiscard]] const TraceId& trace_id() const { return trace_id_; }
    };

    STATIC_REQUIRE_FALSE(events::HasTraceFirst<Missing>);
    STATIC_REQUIRE_FALSE(events::HasTraceFirst<WrongType>);
    STATIC_REQUIRE_FALSE(events::HasTraceFirst<Accessor>);
    STATIC_REQUIRE(events::HasTraceFirst<Shifted> == !std::is_standard_layout_v<Shifted>);
}

/* Pins docs/CODING_CONVENTIONS.md § JSON integers: the one reader an integer that must fit int64 goes through.
   nlohmann's is_number_integer() is true of an unsigned too, so the unsigned test comes first, and an unsigned past
   the maximum is empty, never wrapped to a negative; a digit run too long for either integer type is a double. */
TEST_CASE("core: a JSON number is an int64 only when it fits", "[core][json]") {
    const auto read = [](std::string_view text) {
        return read_int64(nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false));
    };
    using Value = std::optional<std::int64_t>;

    CHECK(read("-1") == Value{-1});
    CHECK(read("9223372036854775807") == Value{9223372036854775807});
    /* The first signed integer there is: taken as it is, with its sign. */
    CHECK(read("-9223372036854775808") == Value{std::numeric_limits<std::int64_t>::min()});
    /* Past the maximum: the first unsigned that does not fit, the last one there is, and a digit run nlohmann keeps
       as a double. */
    CHECK(read("9223372036854775808") == std::nullopt);
    CHECK(read("18446744073709551615") == std::nullopt);
    CHECK(read("18446744073709551616") == std::nullopt);
    /* Not a whole number, or not a number. */
    CHECK(read("1.5") == std::nullopt);
    CHECK(read(R"("7")") == std::nullopt);
    CHECK(read("null") == std::nullopt);
    CHECK(read("true") == std::nullopt);
    CHECK(read("[]") == std::nullopt);
}

} // namespace aw::smlq_sfw::core
