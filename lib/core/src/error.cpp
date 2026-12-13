/** @file error.cpp The one spelling per core::ErrorCode, because a log grep and a metric label match the string
    rather than the enum: core_test.cpp pins the names, so a rename here is a compatibility change. */

#include "core/error.hpp"

#include <string_view>

namespace aw::smlq_sfw::core {

std::string_view Error::code_name() const noexcept {
    switch (code) {
    case ErrorCode::success:
        return "success";
    case ErrorCode::channel_auth_fail:
        return "channel_auth_fail";
    case ErrorCode::channel_connection_fail:
        return "channel_connection_fail";
    case ErrorCode::channel_filter_rejected:
        return "channel_filter_rejected";
    case ErrorCode::channel_rate_limit:
        return "channel_rate_limit";
    case ErrorCode::channel_send_fail:
        return "channel_send_fail";
    case ErrorCode::channel_query_fail:
        return "channel_query_fail";
    case ErrorCode::permission_denied:
        return "permission_denied";
    case ErrorCode::confirmation_required:
        return "confirmation_required";
    case ErrorCode::confirmation_expired:
        return "confirmation_expired";
    case ErrorCode::bus_handler_fail:
        return "bus_handler_fail";
    case ErrorCode::bus_publish_fail:
        return "bus_publish_fail";
    case ErrorCode::llm_unavailable:
        return "llm_unavailable";
    case ErrorCode::llm_timeout:
        return "llm_timeout";
    case ErrorCode::llm_invalid_response:
        return "llm_invalid_response";
    case ErrorCode::llm_rate_limited:
        return "llm_rate_limited";
    case ErrorCode::embedding_dimension_mismatch:
        return "embedding_dimension_mismatch";
    case ErrorCode::llm_stream_timeout:
        return "llm_stream_timeout";
    case ErrorCode::storage_unavailable:
        return "storage_unavailable";
    case ErrorCode::storage_query_fail:
        return "storage_query_fail";
    case ErrorCode::memory_db_busy:
        return "memory_db_busy";
    case ErrorCode::memory_schema_error:
        return "memory_schema_error";
    case ErrorCode::fact_confidence_invalid:
        return "fact_confidence_invalid";
    case ErrorCode::memory_import_invalid:
        return "memory_import_invalid";
    case ErrorCode::deferred_turn_store_failed:
        return "deferred_turn_store_failed";
    case ErrorCode::note_limit_reached:
        return "note_limit_reached";
    case ErrorCode::note_text_invalid:
        return "note_text_invalid";
    case ErrorCode::management_store_failed:
        return "management_store_failed";
    case ErrorCode::brain_processing_fail:
        return "brain_processing_fail";
    case ErrorCode::personality_data_unavailable:
        return "personality_data_unavailable";
    case ErrorCode::mood_state_invalid:
        return "mood_state_invalid";
    case ErrorCode::proactive_rate_limited:
        return "proactive_rate_limited";
    case ErrorCode::proactive_quiet_hours:
        return "proactive_quiet_hours";
    case ErrorCode::attitude_state_invalid:
        return "attitude_state_invalid";
    case ErrorCode::config_read_fail:
        return "config_read_fail";
    case ErrorCode::config_parse_fail:
        return "config_parse_fail";
    case ErrorCode::config_invalid:
        return "config_invalid";
    case ErrorCode::config_reload_failed:
        return "config_reload_failed";
    case ErrorCode::tool_unknown:
        return "tool_unknown";
    case ErrorCode::tool_arguments_invalid:
        return "tool_arguments_invalid";
    case ErrorCode::tool_timeout:
        return "tool_timeout";
    case ErrorCode::tool_unavailable:
        return "tool_unavailable";
    case ErrorCode::tool_rounds_exceeded:
        return "tool_rounds_exceeded";
    case ErrorCode::tool_calls_exceeded:
        return "tool_calls_exceeded";
    case ErrorCode::invalid_operation:
        return "invalid_operation";
    case ErrorCode::http_unavailable:
        return "http_unavailable";
    case ErrorCode::http_timeout:
        return "http_timeout";
    case ErrorCode::http_body_too_large:
        return "http_body_too_large";
    case ErrorCode::media_too_large:
        return "media_too_large";
    case ErrorCode::media_download_fail:
        return "media_download_fail";
    case ErrorCode::transcription_fail:
        return "transcription_fail";
    case ErrorCode::vision_fail:
        return "vision_fail";
    case ErrorCode::media_unsupported:
        return "media_unsupported";
    case ErrorCode::comfy_job_fail:
        return "comfy_job_fail";
    case ErrorCode::comfy_output_invalid:
        return "comfy_output_invalid";
    case ErrorCode::external_timeout:
        return "external_timeout";
    case ErrorCode::photo_rejected:
        return "photo_rejected";
    case ErrorCode::tts_synthesis_fail:
        return "tts_synthesis_fail";
    case ErrorCode::tts_cache_error:
        return "tts_cache_error";
    case ErrorCode::web_content_rejected:
        return "web_content_rejected";
    case ErrorCode::web_fetch_fail:
        return "web_fetch_fail";
    }
    return "unknown";
}

} // namespace aw::smlq_sfw::core
