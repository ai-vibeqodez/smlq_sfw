/** @file migrator.cpp The ordered migration list and the user_version runner that applies it up or down */

#include "migrator.hpp"

#include "migrations/001_conversation_messages.hpp"
#include "migrations/002_embeddings.hpp"
#include "migrations/003_facts.hpp"
#include "migrations/004_import_cursor.hpp"
#include "migrations/005_personality.hpp"
#include "migrations/006_mood_state.hpp"
#include "migrations/007_style_example_mood.hpp"
#include "migrations/008_turn_traces.hpp"
#include "migrations/009_deferred_turns.hpp"
#include "migrations/010_message_kind.hpp"
#include "migrations/011_notes.hpp"
#include "migrations/012_web_documents.hpp"
#include "migrations/013_web_chunks.hpp"
#include "migrations/014_contact_attitude.hpp"
#include "migrations/015_management_audit.hpp"
#include "migrations/016_provider_usage.hpp"
#include "migrations/017_confirmation_chat.hpp"
#include "migrations/migration.hpp"

#include <fmt/core.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::storage {

namespace {

/* The migration files, in the order `PRAGMA user_version` counts them. A phase appends its file to this list and never
   edits an earlier one: a shipped database already ran those. */
constexpr std::array kSteps{migrations::kConversationMessages,
                            migrations::kEmbeddings,
                            migrations::kFacts,
                            migrations::kImportCursor,
                            migrations::kPersonality,
                            migrations::kMoodState,
                            migrations::kStyleExampleMood,
                            migrations::kTurnTraces,
                            migrations::kDeferredTurns,
                            migrations::kMessageKind,
                            migrations::kNotes,
                            migrations::kWebDocuments,
                            migrations::kWebChunks,
                            migrations::kContactAttitude,
                            migrations::kManagementAudit,
                            migrations::kProviderUsage,
                            migrations::kConfirmationChat};

/* Runs one statement and reports SQLite's own message on failure. */
std::string exec(sqlite3* db, std::string_view sql, int& rc) {
    char* message = nullptr;
    rc = sqlite3_exec(db, std::string{sql}.c_str(), nullptr, nullptr, &message);
    if (rc == SQLITE_OK) return {};
    std::string text = message != nullptr ? message : sqlite3_errmsg(db);
    sqlite3_free(message);
    return text;
}

std::expected<int, core::Error> user_version(sqlite3* db) {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &raw, nullptr) != SQLITE_OK) {
        return std::unexpected(core::Error{core::ErrorCode::memory_schema_error,
                                           fmt::format("cannot read user_version: {}", sqlite3_errmsg(db))});
    }
    int version = 0;
    if (sqlite3_step(raw) == SQLITE_ROW) version = sqlite3_column_int(raw, 0);
    sqlite3_finalize(raw);
    return version;
}

/* One step in its own transaction: the statements, then the version the file carries afterwards. `action` names the
   direction in the error, so a failed rollback never reads like a failed start. */
std::expected<void, core::Error> apply(sqlite3* db, std::string_view action, const migrations::Migration& migration,
                                       int version, std::string_view sql) {
    const std::string label = fmt::format("{} {} ({})", action, version, migration.name);
    int rc = SQLITE_OK;
    if (auto message = exec(db, "BEGIN IMMEDIATE", rc); rc != SQLITE_OK) {
        return std::unexpected(
            core::Error{core::ErrorCode::memory_schema_error, fmt::format("{} could not begin: {}", label, message)});
    }
    if (auto message = exec(db, sql, rc); rc != SQLITE_OK) {
        (void)exec(db, "ROLLBACK", rc);
        return std::unexpected(
            core::Error{core::ErrorCode::memory_schema_error, fmt::format("{} failed: {}", label, message)});
    }
    if (auto message = exec(db, fmt::format("PRAGMA user_version = {}", version), rc); rc != SQLITE_OK) {
        (void)exec(db, "ROLLBACK", rc);
        return std::unexpected(core::Error{core::ErrorCode::memory_schema_error,
                                           fmt::format("{} could not record its version: {}", label, message)});
    }
    if (auto message = exec(db, "COMMIT", rc); rc != SQLITE_OK) {
        return std::unexpected(
            core::Error{core::ErrorCode::memory_schema_error, fmt::format("{} could not commit: {}", label, message)});
    }
    return {};
}

} // namespace

int schema_version() {
    return static_cast<int>(kSteps.size());
}

std::expected<void, core::Error> migrate(sqlite3* db) {
    const auto current = user_version(db);
    if (!current) return std::unexpected(current.error());
    if (*current > schema_version()) {
        return std::unexpected(core::Error{core::ErrorCode::memory_schema_error,
                                           fmt::format("database user_version={} is newer than this build's {} — "
                                                       "refusing to write",
                                                       *current, schema_version())});
    }
    for (auto index = static_cast<std::size_t>(*current); index < kSteps.size(); ++index) {
        const auto& step = kSteps.at(index);
        if (auto applied = apply(db, "migration", step, static_cast<int>(index) + 1, step.up); !applied) {
            return std::unexpected(applied.error());
        }
    }
    return {};
}

std::expected<void, core::Error> rollback_to(sqlite3* db, int target) {
    const auto current = user_version(db);
    if (!current) return std::unexpected(current.error());
    if (target < 0 || target > *current) {
        return std::unexpected(core::Error{
            core::ErrorCode::memory_schema_error,
            fmt::format("cannot roll back from user_version={} to {}: outside 0..{}", *current, target, *current)});
    }
    for (auto version = *current; version > target; --version) {
        const auto& step = kSteps.at(static_cast<std::size_t>(version) - 1);
        if (auto applied = apply(db, "rollback", step, version - 1, step.down); !applied) {
            return std::unexpected(applied.error());
        }
    }
    return {};
}

} // namespace aw::smlq_sfw::infra::storage
