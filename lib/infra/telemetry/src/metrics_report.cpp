/** @file metrics_report.cpp What a domain reports: one body per `ITelemetry` call, each moving the family it names */

/* Split from metrics.cpp when that file crossed the 500-line ceiling: the registry the process builds (the families
   and the server) is metrics.cpp's and the state is metrics_impl.hpp's; these are the calls a domain makes. */

#include "metrics_impl.hpp"

#include <prometheus/text_serializer.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace aw::smlq_sfw::telemetry {

void Telemetry::set_authorized(bool authorized) {
    impl_->health.set_authorized(authorized);
}

void Telemetry::set_connection_state(core::ConnectionState state) {
    impl_->health.set_connected(state == core::ConnectionState::ready);
}

void Telemetry::set_migrations_complete() {
    impl_->health.set_migrations_complete();
}

void Telemetry::message_received(core::ReceiveStatus status) {
    impl_->received.at(static_cast<std::size_t>(status))->Increment();
    if (status == core::ReceiveStatus::accepted) impl_->health.stamp_received();
}

void Telemetry::media_received(core::channel::MediaKind kind, core::MediaStatus status) {
    impl_->media_received.at(static_cast<std::size_t>(kind)).at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::transcription_request(core::TranscriptionStatus status) {
    impl_->transcriptions.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_transcription_latency(std::chrono::duration<double> elapsed) {
    impl_->transcription_latency->Observe(elapsed.count());
}

void Telemetry::vision_request(core::VisionStatus status) {
    impl_->vision.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_vision_latency(std::chrono::duration<double> elapsed) {
    impl_->vision_latency->Observe(elapsed.count());
}

void Telemetry::tts_request(core::TtsStatus status) {
    impl_->tts.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_tts_latency(std::chrono::duration<double> elapsed) {
    impl_->tts_latency->Observe(elapsed.count());
}

void Telemetry::tts_cache_hit() {
    impl_->tts_cache_hits->Increment();
}

void Telemetry::set_tts_cache_bytes(std::size_t bytes) {
    impl_->tts_cache_bytes->Set(static_cast<double>(bytes));
}

void Telemetry::image_generation(core::ImageGenerationStatus status) {
    impl_->image_generations.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_image_job(std::chrono::duration<double> elapsed) {
    impl_->image_job_latency->Observe(elapsed.count());
}

void Telemetry::set_image_queue_depth(std::size_t waiting) {
    impl_->image_queue_depth->Set(static_cast<double>(waiting));
}

void Telemetry::generated_media_bytes(core::GeneratedMediaKind kind, std::uint64_t bytes) {
    impl_->generated_media.at(static_cast<std::size_t>(kind))->Increment(static_cast<double>(bytes));
}

void Telemetry::web_fetch(core::WebFetchStatus status) {
    impl_->web_fetches.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_web_fetch_latency(std::chrono::duration<double> elapsed) {
    impl_->web_fetch_latency->Observe(elapsed.count());
}

void Telemetry::web_bytes(std::uint64_t bytes) {
    impl_->web_bytes->Increment(static_cast<double>(bytes));
}

void Telemetry::web_item(core::WebItemStatus status) {
    impl_->web_items.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::message_sent(core::SendStatus status) {
    impl_->sent.at(static_cast<std::size_t>(status))->Increment();
    if (status == core::SendStatus::ok) impl_->health.stamp_sent();
}

void Telemetry::observe_processing(std::chrono::duration<double> elapsed) {
    impl_->processing->Observe(elapsed.count());
}

void Telemetry::llm_request(core::LlmStatus status) {
    impl_->llm.at(static_cast<std::size_t>(status))->Increment();
    if (status == core::LlmStatus::ok) impl_->health.stamp_llm_ok();
}

void Telemetry::llm_provider_request(std::string_view provider, core::ProviderStatus status) {
    impl_->llm_providers->Add({{"provider", std::string{provider}}, {"status", label(status)}}).Increment();
}

void Telemetry::observe_llm_generation(std::chrono::duration<double> elapsed) {
    impl_->llm_generation->Observe(elapsed.count());
}

void Telemetry::observe_llm_first_token(std::chrono::duration<double> elapsed) {
    impl_->llm_first_token->Observe(elapsed.count());
}

void Telemetry::reply_stream_failure() {
    impl_->reply_stream_failures->Increment();
}

void Telemetry::reply_chunk(core::ReplyStatus status) {
    impl_->reply_chunks.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_tool_rounds(std::size_t rounds) {
    impl_->llm_tool_rounds->Observe(static_cast<double>(rounds));
}

void Telemetry::tool_call(core::ToolName tool, core::ToolStatus status) {
    impl_->tool_calls.at(static_cast<std::size_t>(tool)).at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_tool_execution(core::ToolName tool, std::chrono::duration<double> elapsed) {
    impl_->tool_latency.at(static_cast<std::size_t>(tool))->Observe(elapsed.count());
}

void Telemetry::tool_scope_refused(core::ToolName tool) {
    impl_->tool_scope_refused.at(static_cast<std::size_t>(tool))->Increment();
}

void Telemetry::tool_lookup(core::ToolLookupStatus status) {
    impl_->tool_lookups.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::management_op(core::ManagementOp op, core::ManagementStatus status) {
    /* One series per family: an operation is counted where its own dashboard reads it, never in two. */
    const auto op_index = static_cast<std::size_t>(op);
    const auto status_index = static_cast<std::size_t>(status);
    if (core::is_message_op(op)) {
        impl_->message_ops.at(op_index).at(status_index)->Increment();
    } else if (core::is_group_op(op)) {
        impl_->group_ops.at(op_index).at(status_index)->Increment();
    } else {
        impl_->management_ops.at(op_index).at(status_index)->Increment();
    }
}

void Telemetry::observe_management_op(core::ManagementOp op, std::chrono::duration<double> elapsed) {
    impl_->management_latency.at(static_cast<std::size_t>(op))->Observe(elapsed.count());
}

void Telemetry::permission_denied() {
    impl_->permission_denied->Increment();
}

void Telemetry::flood_wait() {
    impl_->flood_wait->Increment();
}

void Telemetry::confirmation_expired(std::size_t swept) {
    impl_->confirmation_expiry->Increment(static_cast<double>(swept));
}

void Telemetry::media_transfer(core::MediaTransferDirection direction, std::uint64_t bytes) {
    impl_->media_transfers.at(static_cast<std::size_t>(direction))->Increment(static_cast<double>(bytes));
}

void Telemetry::group_membership_change() {
    impl_->group_membership_changes->Increment();
}

void Telemetry::set_waiting_chats(std::size_t chats) {
    impl_->waiting_chats->Set(static_cast<double>(chats));
}

void Telemetry::brain_message_dropped(core::BrainDropReason reason) {
    impl_->brain_dropped.at(static_cast<std::size_t>(reason))->Increment();
}

void Telemetry::memory_save(core::MemoryStatus status) {
    impl_->memory_saved.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::memory_read(core::MemoryStatus status) {
    impl_->memory_read.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::memory_delete(core::MemoryStatus status) {
    impl_->memory_deleted.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::sqlite_error(core::SqliteErrorKind kind) {
    impl_->sqlite_errors.at(static_cast<std::size_t>(kind))->Increment();
}

void Telemetry::embedding_request(core::EmbeddingStatus status) {
    impl_->embeddings.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_memory_search(std::chrono::duration<double> elapsed) {
    impl_->memory_search->Observe(elapsed.count());
}

void Telemetry::memory_search_hits(std::size_t hits) {
    impl_->memory_search_hits->Observe(static_cast<double>(hits));
}

void Telemetry::recall_gate(core::RecallGateStatus status) {
    impl_->recall_gates.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::query_rewrite(core::QueryRewriteStatus status) {
    impl_->query_rewrites.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::rerank_request(core::RerankStatus status) {
    impl_->reranks.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_rerank_latency(std::chrono::duration<double> elapsed) {
    impl_->rerank_latency->Observe(elapsed.count());
}

void Telemetry::observe_memory_search_top_score(double score) {
    impl_->memory_search_top_score->Observe(score);
}

void Telemetry::observe_web_search(std::chrono::duration<double> elapsed) {
    impl_->web_search->Observe(elapsed.count());
}

void Telemetry::web_search_hits(std::size_t hits) {
    impl_->web_search_hits->Observe(static_cast<double>(hits));
}

void Telemetry::facts_written() {
    impl_->facts_written->Increment();
}

void Telemetry::facts_rejected() {
    impl_->facts_rejected->Increment();
}

void Telemetry::facts_used(std::size_t facts) {
    impl_->facts_used->Increment(static_cast<double>(facts));
}

void Telemetry::history_import_record(core::HistoryImportStatus status) {
    impl_->import_records.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::history_import_batch() {
    impl_->import_batches->Increment();
}

void Telemetry::personality_profile_load(std::int64_t version) {
    impl_->personality_loads->Add({{"version", std::to_string(version)}}).Increment();
}

void Telemetry::personality_redaction(std::size_t removed) {
    impl_->personality_redactions->Increment(static_cast<double>(removed));
}

void Telemetry::config_reload(core::ReloadResult result) {
    impl_->reloads.at(static_cast<std::size_t>(result))->Increment();
}

void Telemetry::set_config_watch(bool watching) {
    impl_->config_watch_ready->Set(watching ? 1.0 : 0.0);
}

void Telemetry::config_watch_change() {
    impl_->config_watch_changes->Increment();
    /* The watch reports when it saw a change, and the gauge keeps the instant: `system_clock` is what a dashboard's
       `time() - …` reads, so the quiet window's monotonic clock is not the one stored. */
    impl_->config_watch_last_change->Set(
        std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count());
}

void Telemetry::mood_update(core::MoodLabel label) {
    impl_->mood_updates.at(static_cast<std::size_t>(label))->Increment();
}

void Telemetry::mood_state_load() {
    impl_->mood_loads->Increment();
}

void Telemetry::mood_proposal(core::MoodProposal outcome) {
    impl_->mood_proposals.at(static_cast<std::size_t>(outcome))->Increment();
}

void Telemetry::attitude_update(core::AttitudeLabel label) {
    impl_->attitude_updates.at(static_cast<std::size_t>(label))->Increment();
}

void Telemetry::attitude_proposal(core::AttitudeProposal outcome) {
    impl_->attitude_proposals.at(static_cast<std::size_t>(outcome))->Increment();
}

void Telemetry::set_mood(core::MoodLabel band, double valence, double arousal, double energy) {
    impl_->mood_valence->Set(valence);
    impl_->mood_arousal->Set(arousal);
    impl_->mood_energy->Set(energy);
    /* One series per band, so the one the state is in is the only 1: a dashboard names the mood from the metric set
       instead of re-implementing the bands. */
    for (const auto mood : kMoodBands) {
        impl_->mood_bands.at(static_cast<std::size_t>(mood))->Set(mood == band ? 1.0 : 0.0);
    }
}

void Telemetry::set_personality_profile(std::int64_t version, std::size_t examples, core::Timestamp approved_at) {
    impl_->personality_version->Set(static_cast<double>(version));
    impl_->personality_examples->Set(static_cast<double>(examples));
    impl_->personality_approved->Set(std::chrono::duration<double>(approved_at.time_since_epoch()).count());
}

void Telemetry::proactive_attempt() {
    impl_->proactive_attempts->Increment();
}

void Telemetry::proactive_suppressed(core::ProactiveSuppression reason) {
    impl_->proactive_suppressed.at(static_cast<std::size_t>(reason))->Increment();
}

void Telemetry::proactive_sent() {
    impl_->proactive_sent->Increment();
}

void Telemetry::activity_state(core::ActivityState state) {
    impl_->activity_states.at(static_cast<std::size_t>(state))->Increment();
}

void Telemetry::turn_deferred(core::DeferredStatus status) {
    impl_->deferred.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::set_deferred_pending(std::size_t turns) {
    impl_->deferred_pending->Set(static_cast<double>(turns));
}

void Telemetry::set_mcp_servers(core::McpTransport transport, core::McpServerState state, std::size_t count) {
    impl_->mcp_servers.at(static_cast<std::size_t>(transport))
        .at(static_cast<std::size_t>(state))
        ->Set(static_cast<double>(count));
}

void Telemetry::mcp_tool_call(core::McpCallStatus status) {
    impl_->mcp_tool_calls.at(static_cast<std::size_t>(status))->Increment();
}

void Telemetry::observe_mcp_tool_latency(std::chrono::duration<double> elapsed) {
    impl_->mcp_tool_latency->Observe(elapsed.count());
}

void Telemetry::set_mcp_tools_discovered(std::size_t tools) {
    impl_->mcp_tools_discovered->Set(static_cast<double>(tools));
}

void Telemetry::mcp_tool_rejected(core::McpToolRejectReason reason) {
    impl_->mcp_tools_rejected.at(static_cast<std::size_t>(reason))->Increment();
}

std::string Telemetry::render() const {
    refresh_active_chats();
    auto families = impl_->registry->Collect();
    for (auto& family : impl_->health_collectable->Collect())
        families.push_back(std::move(family));
    return prometheus::TextSerializer().Serialize(families);
}

const HealthState& Telemetry::health() const noexcept {
    return impl_->health;
}

} // namespace aw::smlq_sfw::telemetry
