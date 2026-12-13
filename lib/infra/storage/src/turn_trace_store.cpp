/** @file turn_trace_store.cpp SqliteTurnTraceWriter (one queue, one worker, one connection), the aggregated reader, the
    per-turn reader and the retention delete */

#include "storage/turn_trace_store.hpp"

#include "database.hpp"
#include "sqlite_statement.hpp"
#include "storage_time.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <sqlite3.h>

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::storage {

namespace {

/* The queue's own bound: a stalled store must cost the debug journal rows, never the turn lane's memory. A step that
   arrives at the bound is dropped with one Warn, the same way every other trace failure is reported. */
constexpr std::size_t kMaxPendingSteps = 4096;

/* One shape for every failure here: logged at Error with its code, then returned. */
core::Error failure(core::ErrorCode code, std::string message) {
    const core::Error error{code, std::move(message)};
    tel::Error("trace: {} code={} ({})", error.message, static_cast<int>(code), error.code_name());
    return error;
}

/* One connection of a read or a prune, closed on every path. */
struct Connection {
    sqlite3* handle = nullptr;
    Connection() = default;
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection() {
        if (handle != nullptr) sqlite3_close(handle);
    }
};

std::expected<std::unique_ptr<Connection>, core::Error> open(std::string_view db_path, core::ITelemetry& telemetry) {
    auto db = open_database(db_path, telemetry);
    if (!db) return std::unexpected(std::move(db.error()));
    auto connection = std::make_unique<Connection>();
    connection->handle = *db;
    return connection;
}

std::string join_tool_calls(const std::vector<std::string>& names) {
    std::string text;
    for (const auto& name : names) {
        if (!text.empty()) text += ',';
        text += name;
    }
    return text;
}

/* The stored form is comma-separated, so the reader splits it back and drops the empty run an empty list leaves. */
std::vector<std::string> split_tool_calls(std::string_view text) {
    std::vector<std::string> names;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto comma = text.find(',', start);
        const auto end = comma == std::string_view::npos ? text.size() : comma;
        if (end > start) names.emplace_back(text.substr(start, end - start));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    std::ranges::sort(names);
    const auto tail = std::ranges::unique(names);
    names.erase(tail.begin(), tail.end());
    return names;
}

std::optional<core::TurnStepKind> parse_kind(std::string_view text) {
    if (text == "query_rewrite") return core::TurnStepKind::query_rewrite;
    if (text == "model_turn") return core::TurnStepKind::model_turn;
    if (text == "tool_exec") return core::TurnStepKind::tool_exec;
    if (text == "facts_extract") return core::TurnStepKind::facts_extract;
    if (text == "mood_proposal") return core::TurnStepKind::mood_proposal;
    if (text == "attitude_proposal") return core::TurnStepKind::attitude_proposal;
    if (text == "confirm_interrupt") return core::TurnStepKind::confirm_interrupt;
    return std::nullopt;
}

std::optional<core::TurnStepStatus> parse_status(std::string_view text) {
    if (text == "ok") return core::TurnStepStatus::ok;
    if (text == "error") return core::TurnStepStatus::error;
    if (text == "timeout") return core::TurnStepStatus::timeout;
    if (text == "fallback") return core::TurnStepStatus::fallback;
    return std::nullopt;
}

/* One insert, the step index assigned by the store from the trace's current maximum: the scalar subquery and the
   insert are one statement, and this connection has exactly one writer thread, so no transaction is needed. */
constexpr const char* kInsert =
    "INSERT INTO turn_traces (trace_id, step_index, node_name, tokens_in, tokens_out, latency_ms, tool_calls, status, "
    "created_at) VALUES (?, (SELECT COALESCE(MAX(step_index), 0) + 1 FROM turn_traces WHERE trace_id = ?), ?, ?, ?, ?, "
    "?, ?, strftime('%Y-%m-%dT%H:%M:%SZ','now'))";

constexpr const char* kSelectSummaries =
    "SELECT trace_id, COUNT(*), SUM(CASE WHEN status <> 'ok' THEN 1 ELSE 0 END), COALESCE(SUM(tokens_in), 0), "
    "COALESCE(SUM(tokens_out), 0), COALESCE(SUM(latency_ms), 0), COALESCE(GROUP_CONCAT(tool_calls), ''), "
    "COALESCE(MIN(created_at), ''), COALESCE(MAX(created_at), '') FROM turn_traces GROUP BY trace_id "
    "ORDER BY MAX(created_at) DESC, trace_id DESC LIMIT ?";

constexpr const char* kSelectSteps =
    "SELECT step_index, node_name, tokens_in, tokens_out, latency_ms, tool_calls, status, created_at "
    "FROM turn_traces WHERE trace_id = ? ORDER BY step_index";

constexpr const char* kPrune = "DELETE FROM turn_traces WHERE created_at < ?";

/* The asynchronous writer: `record` only enqueues, and the worker owns the connection for the object's whole life. */
class SqliteTurnTraceWriter final : public core::ITurnTraceWriter {
public:
    SqliteTurnTraceWriter(sqlite3* db, std::shared_ptr<core::ITelemetry> telemetry)
        : db_(db),
          telemetry_(std::move(telemetry)),
          worker_([this] { run(); }) {}

    ~SqliteTurnTraceWriter() override { stop(); }
    SqliteTurnTraceWriter(const SqliteTurnTraceWriter&) = delete;
    SqliteTurnTraceWriter& operator=(const SqliteTurnTraceWriter&) = delete;

    void record(core::TurnStep step) noexcept override {
        bool dropped = false;
        try {
            std::scoped_lock lock(queue_mutex_);
            if (stopping_) return;
            if (queue_.size() >= kMaxPendingSteps) {
                dropped = true;
            } else {
                queue_.push_back(std::move(step));
            }
        } catch (...) {
            /* An allocation failure here is a dropped debug row, never a failed turn. */
            dropped = true;
        }
        if (dropped) {
            tel::Warn("trace: step dropped — the journal's queue is full or unavailable");
            return;
        }
        queue_cv_.notify_one();
    }

    void stop() noexcept override {
        std::call_once(stop_once_, [this] {
            {
                std::scoped_lock lock(queue_mutex_);
                stopping_ = true;
            }
            queue_cv_.notify_all();
            if (worker_.joinable()) {
                try {
                    worker_.join();
                } catch (...) {
                    tel::Error("trace: writer join failed — a step may be lost");
                }
            }
            if (db_ != nullptr) {
                sqlite3_close(db_);
                db_ = nullptr;
            }
        });
    }

private:
    void run() noexcept {
        while (true) {
            core::TurnStep step;
            {
                std::unique_lock lock(queue_mutex_);
                queue_cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (stopping_) return;
                    continue;
                }
                step = std::move(queue_.front());
                queue_.pop_front();
            }
            write(step);
        }
    }

    /* The SQLite path is noexcept because the worker thread must not die on an allocation failure: an insert that
       cannot be built is the same one-Warn drop as an insert SQLite refused. */
    void write(const core::TurnStep& step) noexcept {
        try {
            Statement stmt(db_, kInsert);
            int rc = stmt.rc();
            if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 1, step.trace_id);
            if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, step.trace_id);
            if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 3, core::turn_step_kind_name(step.kind));
            if (rc == SQLITE_OK) rc = sqlite3_bind_int(stmt.get(), 4, step.tokens_in);
            if (rc == SQLITE_OK) rc = sqlite3_bind_int(stmt.get(), 5, step.tokens_out);
            if (rc == SQLITE_OK) rc = sqlite3_bind_int64(stmt.get(), 6, step.latency_ms);
            if (rc == SQLITE_OK) {
                const std::string tools = join_tool_calls(step.tool_calls);
                rc = bind_text(stmt.get(), 7, tools);
            }
            if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 8, core::turn_step_status_name(step.status));
            if (rc == SQLITE_OK) rc = sqlite3_step(stmt.get());
            if (rc == SQLITE_DONE) return;
            tel::Warn("trace: step not recorded trace={} kind={} code={}: {}", step.trace_id,
                      core::turn_step_kind_name(step.kind), rc, sqlite3_errmsg(db_));
            telemetry_->sqlite_error(core::SqliteErrorKind::query);
        } catch (...) {
            tel::Warn("trace: step not recorded trace={} kind={} — the write could not be built", step.trace_id,
                      core::turn_step_kind_name(step.kind));
            telemetry_->sqlite_error(core::SqliteErrorKind::query);
        }
    }

    sqlite3* db_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<core::TurnStep> queue_;
    bool stopping_ = false;
    std::once_flag stop_once_;
    std::thread worker_;
};

} // namespace

std::expected<std::shared_ptr<core::ITurnTraceWriter>, core::Error>
create_turn_trace_writer(std::string_view db_path, std::shared_ptr<core::ITelemetry> telemetry) {
    auto db = open_database(db_path, *telemetry);
    if (!db) return std::unexpected(std::move(db.error()));
    return std::shared_ptr<core::ITurnTraceWriter>(new SqliteTurnTraceWriter(*db, std::move(telemetry)));
}

std::expected<std::vector<TurnTraceSummary>, core::Error> read_turn_traces(std::string_view db_path, std::size_t limit,
                                                                           core::ITelemetry& telemetry) {
    if (limit == 0) return std::vector<TurnTraceSummary>{};
    auto connection = open(db_path, telemetry);
    if (!connection) return std::unexpected(std::move(connection.error()));

    Statement stmt((*connection)->handle, kSelectSummaries);
    if (stmt.rc() != SQLITE_OK) {
        return std::unexpected(failure(
            core::ErrorCode::storage_query_fail,
            fmt::format("turn trace read failed: {} (sqlite {})", sqlite3_errmsg((*connection)->handle), stmt.rc())));
    }
    if (const int rc = sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(limit)); rc != SQLITE_OK) {
        return std::unexpected(
            failure(core::ErrorCode::storage_query_fail,
                    fmt::format("turn trace limit bind failed: {}", sqlite3_errmsg((*connection)->handle))));
    }
    std::vector<TurnTraceSummary> turns;
    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        TurnTraceSummary turn;
        turn.trace_id = column_text(stmt.get(), 0);
        turn.steps = static_cast<std::size_t>(sqlite3_column_int64(stmt.get(), 1));
        turn.errors = static_cast<std::size_t>(sqlite3_column_int64(stmt.get(), 2));
        turn.tokens_in = sqlite3_column_int64(stmt.get(), 3);
        turn.tokens_out = sqlite3_column_int64(stmt.get(), 4);
        turn.latency_ms = sqlite3_column_int64(stmt.get(), 5);
        turn.tools = split_tool_calls(column_text(stmt.get(), 6));
        turn.first_at = column_text(stmt.get(), 7);
        turn.last_at = column_text(stmt.get(), 8);
        turns.push_back(std::move(turn));
    }
    if (rc != SQLITE_DONE) {
        return std::unexpected(
            failure(core::ErrorCode::storage_query_fail,
                    fmt::format("turn trace read failed: {} (sqlite {})", sqlite3_errmsg((*connection)->handle), rc)));
    }
    return turns;
}

std::expected<std::vector<TurnTraceRow>, core::Error>
read_turn_trace_steps(std::string_view db_path, const core::TraceId& trace_id, core::ITelemetry& telemetry) {
    auto connection = open(db_path, telemetry);
    if (!connection) return std::unexpected(std::move(connection.error()));

    Statement stmt((*connection)->handle, kSelectSteps);
    if (stmt.rc() != SQLITE_OK) {
        return std::unexpected(failure(
            core::ErrorCode::storage_query_fail,
            fmt::format("turn step read failed: {} (sqlite {})", sqlite3_errmsg((*connection)->handle), stmt.rc())));
    }
    if (const int rc = bind_text(stmt.get(), 1, trace_id); rc != SQLITE_OK) {
        return std::unexpected(
            failure(core::ErrorCode::storage_query_fail,
                    fmt::format("turn step bind failed: {}", sqlite3_errmsg((*connection)->handle))));
    }
    std::vector<TurnTraceRow> rows;
    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        TurnTraceRow row;
        row.step_index = static_cast<std::uint32_t>(sqlite3_column_int64(stmt.get(), 0));
        const auto kind = parse_kind(column_text(stmt.get(), 1));
        if (!kind) {
            return std::unexpected(
                failure(core::ErrorCode::memory_schema_error,
                        fmt::format("turn_traces holds an unknown node '{}'", column_text(stmt.get(), 1))));
        }
        row.kind = *kind;
        row.tokens_in = sqlite3_column_int(stmt.get(), 2);
        row.tokens_out = sqlite3_column_int(stmt.get(), 3);
        row.latency_ms = sqlite3_column_int64(stmt.get(), 4);
        row.tool_calls = split_tool_calls(column_text(stmt.get(), 5));
        const auto status = parse_status(column_text(stmt.get(), 6));
        if (!status) {
            return std::unexpected(
                failure(core::ErrorCode::memory_schema_error,
                        fmt::format("turn_traces holds an unknown status '{}'", column_text(stmt.get(), 6))));
        }
        row.status = *status;
        row.created_at = column_text(stmt.get(), 7);
        rows.push_back(std::move(row));
    }
    if (rc != SQLITE_DONE) {
        return std::unexpected(
            failure(core::ErrorCode::storage_query_fail,
                    fmt::format("turn step read failed: {} (sqlite {})", sqlite3_errmsg((*connection)->handle), rc)));
    }
    return rows;
}

std::expected<std::size_t, core::Error> prune_turn_traces(std::string_view db_path, core::Timestamp cutoff,
                                                          core::ITelemetry& telemetry) {
    auto connection = open(db_path, telemetry);
    if (!connection) return std::unexpected(std::move(connection.error()));

    Statement stmt((*connection)->handle, kPrune);
    if (stmt.rc() != SQLITE_OK) {
        return std::unexpected(failure(
            core::ErrorCode::storage_query_fail,
            fmt::format("turn trace prune failed: {} (sqlite {})", sqlite3_errmsg((*connection)->handle), stmt.rc())));
    }
    const std::string text = format_timestamp(cutoff);
    if (const int rc = bind_text(stmt.get(), 1, text); rc != SQLITE_OK) {
        return std::unexpected(
            failure(core::ErrorCode::storage_query_fail,
                    fmt::format("turn trace prune bind failed: {}", sqlite3_errmsg((*connection)->handle))));
    }
    if (const int rc = sqlite3_step(stmt.get()); rc != SQLITE_DONE) {
        return std::unexpected(
            failure(core::ErrorCode::storage_query_fail,
                    fmt::format("turn trace prune failed: {} (sqlite {})", sqlite3_errmsg((*connection)->handle), rc)));
    }
    return static_cast<std::size_t>(sqlite3_changes((*connection)->handle));
}

} // namespace aw::smlq_sfw::infra::storage
