/** @file sqlite_provider_usage.cpp The per-provider daily cap counters: one read and one atomic add over the
    provider_usage table */

/* Split from sqlite_memory_store.cpp for the 500-line ceiling, as the other single-table halves were: one row per
   (provider, UTC day), its four counters moved together, and the connection and mutex still the class's one. */

#include "sqlite_memory_store.hpp"

#include "sqlite_statement.hpp"

#include <sqlite3.h>

#include <optional>
#include <string>

namespace aw::smlq_sfw::infra::storage {

namespace {

constexpr const char* kSelectProviderUsage =
    "SELECT prompt_tokens, completion_tokens, embedding_tokens, cost_micros FROM provider_usage "
    "WHERE provider = ? AND day = ?";
/* One statement is the atomicity the cap check relies on: two callers adding to the same (provider, day) both
   land, and the row's values are always the sum of the successful calls. */
constexpr const char* kAddProviderUsage =
    "INSERT INTO provider_usage (provider, day, prompt_tokens, completion_tokens, embedding_tokens, cost_micros) "
    "VALUES (?, ?, ?, ?, ?, ?) ON CONFLICT(provider, day) DO UPDATE SET "
    "prompt_tokens = provider_usage.prompt_tokens + excluded.prompt_tokens, "
    "completion_tokens = provider_usage.completion_tokens + excluded.completion_tokens, "
    "embedding_tokens = provider_usage.embedding_tokens + excluded.embedding_tokens, "
    "cost_micros = provider_usage.cost_micros + excluded.cost_micros";

} // namespace

aw::tpl::threading::tasks::Task<std::expected<std::optional<core::ProviderUsage>, core::Error>>
SqliteMemoryStore::provider_usage(core::TraceId trace_id, std::string provider, std::string day) {
    auto result = provider_usage_now(trace_id, provider, day);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<std::optional<core::ProviderUsage>, core::Error>
SqliteMemoryStore::provider_usage_now(const core::TraceId& trace_id, const std::string& provider,
                                      const std::string& day) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectProviderUsage);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "provider_usage", trace_id));
    int rc = bind_text(stmt.get(), 1, provider);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, day);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "provider_usage", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) return std::optional<core::ProviderUsage>{};
    if (rc != SQLITE_ROW) return std::unexpected(failure(rc, "provider_usage", trace_id));
    core::ProviderUsage usage;
    usage.prompt_tokens = sqlite3_column_int64(stmt.get(), 0);
    usage.completion_tokens = sqlite3_column_int64(stmt.get(), 1);
    usage.embedding_tokens = sqlite3_column_int64(stmt.get(), 2);
    usage.cost_micros = sqlite3_column_int64(stmt.get(), 3);
    return usage;
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
SqliteMemoryStore::add_provider_usage(core::TraceId trace_id, std::string provider, std::string day,
                                      core::ProviderUsage usage) {
    auto result = add_provider_usage_now(trace_id, provider, day, usage);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::add_provider_usage_now(const core::TraceId& trace_id,
                                                                           const std::string& provider,
                                                                           const std::string& day,
                                                                           const core::ProviderUsage& usage) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kAddProviderUsage);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "add_provider_usage", trace_id));
    int rc = bind_text(stmt.get(), 1, provider);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, day);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, usage.prompt_tokens);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 4, usage.completion_tokens);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 5, usage.embedding_tokens);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 6, usage.cost_micros);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "add_provider_usage", trace_id));
    if (const int step = sqlite3_step(stmt.get()); step != SQLITE_DONE) {
        return std::unexpected(failure(step, "add_provider_usage", trace_id));
    }
    return {};
}

} // namespace aw::smlq_sfw::infra::storage
