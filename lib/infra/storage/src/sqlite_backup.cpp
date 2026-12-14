/** @file sqlite_backup.cpp verify_database / backup_database: one VACUUM INTO of the live file beside a running bot,
    then PRAGMA integrity_check on what it produced */

#include "storage/backup.hpp"

#include "sqlite_statement.hpp"

#include <fmt/format.h>

#include <sqlite3.h>

#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace aw::smlq_sfw::infra::storage {

namespace {

/* One connection, closed on every path, whichever way the function above leaves. */
using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

std::unexpected<core::Error> failure(core::ErrorCode code, std::string message) {
    return std::unexpected(core::Error{code, std::move(message)});
}

/* SQLite's string literal: the path between single quotes, a quote in the path doubled. */
std::string sql_string(const std::string& text) {
    std::string quoted{"'"};
    for (const char letter : text) {
        if (letter == '\'') quoted += '\'';
        quoted += letter;
    }
    quoted += '\'';
    return quoted;
}

/* The message SQLite gives for a connection it refused: it allocates the handle before it reads the file, so a
   failed open still has one to ask. */
std::string open_error(sqlite3* db) {
    return db == nullptr ? "out of memory" : sqlite3_errmsg(db);
}

/* A read-only connection with the writer's busy timeout: the bot writes the same file, so a copy waits for its
   transaction instead of failing on it. A caller names the code its own failure is. */
std::expected<Connection, core::Error> open_read_only(const std::string& file, core::ErrorCode code) {
    sqlite3* opened = nullptr;
    if (sqlite3_open_v2(file.c_str(), &opened, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        const std::string message = open_error(opened);
        if (opened != nullptr) sqlite3_close(opened);
        return failure(code, fmt::format("cannot open '{}': {}", file, message));
    }
    Connection db{opened, &sqlite3_close};
    sqlite3_busy_timeout(db.get(), 5000);
    return db;
}

std::string copy_failure(const std::string& source, const std::string& destination, const std::string& message) {
    return fmt::format("cannot copy '{}' to '{}': {}", source, destination, message);
}

} // namespace

std::expected<void, core::Error> verify_database(std::string_view path) {
    const std::string file{path};
    auto opened = open_read_only(file, core::ErrorCode::memory_schema_error);
    if (!opened) return std::unexpected(opened.error());
    const Connection db = std::move(*opened);

    const Statement check{db.get(), "PRAGMA integrity_check"};
    if (check.rc() != SQLITE_OK) {
        return failure(core::ErrorCode::memory_schema_error,
                       fmt::format("cannot check '{}': {}", file, sqlite3_errmsg(db.get())));
    }
    if (sqlite3_step(check.get()) != SQLITE_ROW) {
        return failure(core::ErrorCode::memory_schema_error,
                       fmt::format("cannot check '{}': {}", file, sqlite3_errmsg(db.get())));
    }
    /* `ok` is the one whole-file answer; every other row is one inconsistency, and the first is the one to report. */
    const std::string answer = column_text(check.get(), 0);
    if (answer == "ok") return {};
    return failure(core::ErrorCode::memory_schema_error,
                   fmt::format("'{}' does not pass its integrity check: {}", file, answer));
}

std::expected<void, core::Error> backup_database(std::string_view db_path, std::string_view destination) {
    const std::string source{db_path};
    const std::string target{destination};
    auto opened = open_read_only(source, core::ErrorCode::storage_unavailable);
    if (!opened) return std::unexpected(opened.error());
    const Connection db = std::move(*opened);

    /* VACUUM INTO refuses a destination that is already there, which is also what a copy a crash left behind is. */
    std::error_code ignored;
    std::filesystem::remove(target, ignored);
    if (sqlite3_exec(db.get(), fmt::format("VACUUM INTO {}", sql_string(target)).c_str(), nullptr, nullptr, nullptr) !=
        SQLITE_OK) {
        const std::string message = sqlite3_errmsg(db.get());
        std::filesystem::remove(target, ignored);
        return failure(core::ErrorCode::storage_unavailable, copy_failure(source, target, message));
    }

    /* A copy is a backup only once SQLite says it can play it back: the caller renames what this leaves in place. */
    if (auto verified = verify_database(target); !verified) {
        std::filesystem::remove(target, ignored);
        return verified;
    }
    return {};
}

} // namespace aw::smlq_sfw::infra::storage
