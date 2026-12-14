/** @file storage_test.cpp migration, newest window, dedupe, retention, the text form of a date */

#include "storage/memory_store_factory.hpp"

#include "migrator.hpp"
#include "sqlite_memory_store.hpp"
#include "storage_time.hpp"

#include "core/trace_id.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>

#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>
#include <string>
#include <string_view>
#include <utility>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;

namespace {

/* Counts what the store reports; the store itself is what must call these. */
struct RecordingTelemetry final : core::ITelemetry {
    std::atomic<int> saves_ok{0};
    std::atomic<int> saves_error{0};
    std::atomic<int> reads_ok{0};
    std::atomic<int> deletes_ok{0};
    std::atomic<int> sqlite_errors{0};

    void memory_save(core::MemoryStatus status) override {
        if (status == core::MemoryStatus::ok) {
            ++saves_ok;
        } else {
            ++saves_error;
        }
    }
    void memory_read(core::MemoryStatus status) override {
        if (status == core::MemoryStatus::ok) ++reads_ok;
    }
    void memory_delete(core::MemoryStatus status) override {
        if (status == core::MemoryStatus::ok) ++deletes_ok;
    }
    void sqlite_error(core::SqliteErrorKind) override { ++sqlite_errors; }
};

/* A scratch database that removes itself: one directory per case under TMPDIR, so the owner-only directory the
   factory creates is the case's own, never the shared /tmp. */
class ScratchDatabase {
public:
    explicit ScratchDatabase(std::string name = "default")
        : root_(std::filesystem::temp_directory_path() / ("smlq_storage_" + std::move(name))) {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        std::filesystem::create_directories(root_, error);
        REQUIRE(!error);
    }
    ~ScratchDatabase() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }
    ScratchDatabase(const ScratchDatabase&) = delete;
    ScratchDatabase& operator=(const ScratchDatabase&) = delete;

    [[nodiscard]] std::string path() const { return (root_ / "state.sqlite3").string(); }

private:
    std::filesystem::path root_;
};

core::Timestamp at(std::int64_t unix_seconds) {
    return core::Timestamp{std::chrono::seconds{unix_seconds}};
}

core::MemoryMessage message(core::MessageId id, std::string text, core::Timestamp created_at,
                            core::MessageDirection direction = core::MessageDirection::incoming) {
    core::MemoryMessage value;
    value.chat_id = 7;
    value.message_id = id;
    value.sender_user_id = 11;
    value.direction = direction;
    value.text = std::move(text);
    value.created_at = created_at;
    return value;
}

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* Opens the raw file, for the facts only the schema holds (user_version, a hand-written bad row). */
sqlite3* open_raw(const std::string& path) {
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    return db;
}

void exec_raw(sqlite3* db, const char* sql) {
    REQUIRE(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}

int user_version(sqlite3* db) {
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    const int version = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return version;
}

bool table_exists(sqlite3* db, std::string_view name) {
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, "SELECT count(*) FROM sqlite_master WHERE type='table' AND name=?", -1, &stmt,
                               nullptr) == SQLITE_OK);
    sqlite3_bind_text(stmt, 1, name.data(), static_cast<int>(name.size()), SQLITE_STATIC);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    const bool found = sqlite3_column_int(stmt, 0) > 0;
    sqlite3_finalize(stmt);
    return found;
}

} // namespace

TEST_CASE("storage: an empty database migrates to the current schema and reopens with its rows", "[storage]") {
    ScratchDatabase scratch{"migrate"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto opened = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(opened);
    REQUIRE(telemetry->saves_ok.load() == 0);

    REQUIRE((*opened)->save(trace(), message(1, "hello", at(1765000000))).result().has_value());
    REQUIRE(telemetry->saves_ok.load() == 1);

    /* A second process: the rows are on disk, and the schema version is the number of migration files. */
    auto reopened = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(reopened);
    auto rows = (*reopened)->recent(trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 1);
    REQUIRE(rows->at(0).text == "hello");
    REQUIRE(rows->at(0).direction == core::MessageDirection::incoming);
    REQUIRE(rows->at(0).source == "live");
    REQUIRE(rows->at(0).created_at == at(1765000000));

    sqlite3* raw = open_raw(scratch.path());
    REQUIRE(user_version(raw) == storage::schema_version());
    sqlite3_close(raw);
}

/* Every migration carries the statements that undo it: a rollback leaves the schema of the previous version, and
   migrating again rebuilds the current one, so a `down` that no longer matches its `up` fails here instead of in a
   restore drill. */
TEST_CASE("storage: a migration's down statement undoes its up and the file migrates again", "[storage]") {
    ScratchDatabase scratch{"rollback"};
    sqlite3* raw = open_raw(scratch.path());
    REQUIRE(storage::migrate(raw));
    REQUIRE(user_version(raw) == storage::schema_version());
    REQUIRE(table_exists(raw, "conversation_messages"));
    REQUIRE(table_exists(raw, "embeddings"));
    REQUIRE(table_exists(raw, "mood_state"));

    REQUIRE(storage::rollback_to(raw, 1));
    REQUIRE(user_version(raw) == 1);
    CHECK(table_exists(raw, "conversation_messages"));
    CHECK_FALSE(table_exists(raw, "embeddings"));

    REQUIRE(storage::migrate(raw));
    REQUIRE(user_version(raw) == storage::schema_version());
    REQUIRE(table_exists(raw, "embeddings"));

    REQUIRE(storage::rollback_to(raw, 0));
    REQUIRE(user_version(raw) == 0);
    CHECK_FALSE(table_exists(raw, "conversation_messages"));
    CHECK_FALSE(table_exists(raw, "mood_state"));

    REQUIRE(storage::migrate(raw));
    REQUIRE(user_version(raw) == storage::schema_version());
    CHECK(table_exists(raw, "conversation_messages"));

    /* A target this file never reached is refused, and nothing is written. */
    auto beyond = storage::rollback_to(raw, storage::schema_version() + 1);
    REQUIRE_FALSE(beyond);
    CHECK(beyond.error().code == core::ErrorCode::memory_schema_error);
    CHECK(user_version(raw) == storage::schema_version());
    sqlite3_close(raw);
}

TEST_CASE("storage: the newest window is bounded and newest first, and a duplicate keeps one row", "[storage]") {
    ScratchDatabase scratch{"window"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    for (core::MessageId i = 0; i < 30; ++i) {
        REQUIRE((*store)->save(trace(), message(i, fmt::format("m{}", i), at(1765000000 + i))).result());
    }
    /* A redelivery of the same (chat, message) is not a second row. */
    REQUIRE((*store)->save(trace(), message(29, "again", at(1765000100))).result());
    auto rows = (*store)->recent(trace(), 7, 24).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 24);
    REQUIRE(rows->at(0).message_id == 29);
    REQUIRE(rows->at(0).text == "m29"); /* the first write wins */
    REQUIRE(rows->at(23).message_id == 6);
    REQUIRE(telemetry->reads_ok.load() == 1);
}

/* The semantic search is the store's, not a router's: application-side cosine over a bounded window, filtered to the
   query's model and dimension before a row is ever compared. */
TEST_CASE("storage: a semantic search is chat-scoped, ranked and bounded to the newest 32",
          "[storage][embedding][RULE-MEMORY-05]") {
    const std::string model = "nomic-embed-test";
    ScratchDatabase scratch{"embedding"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    const auto store_one = [&](core::ChatId chat_id, core::MessageId id, core::Timestamp created_at,
                               const std::vector<float>& vector, std::string row_model = {}) {
        const auto model_for_row = row_model.empty() ? model : row_model;
        REQUIRE((*store)->save(trace(), message(id, "m", created_at)).result());
        REQUIRE((*store)->save_embedding(trace(), chat_id, id, model_for_row, vector).result());
    };

    SECTION("cosine ranking returns the best first, up to the limit") {
        store_one(7, 1, at(1000), {1.0F, 0.0F, 0.0F, 0.0F}); /* identical to the query */
        store_one(7, 2, at(2000), {0.0F, 1.0F, 0.0F, 0.0F}); /* orthogonal */
        store_one(7, 3, at(3000), {0.9F, 0.1F, 0.0F, 0.0F}); /* close */
        auto hits = (*store)->similar_messages(trace(), 7, model, {1.0F, 0.0F, 0.0F, 0.0F}, 2).result();
        REQUIRE(hits);
        REQUIRE(hits->size() == 2);
        CHECK(hits->at(0).message.message_id == 1);
        CHECK(hits->at(0).score > hits->at(1).score);
        CHECK(hits->at(1).message.message_id == 3);
        CHECK(hits->at(1).message.text == "m");
        CHECK(hits->at(1).message.direction == core::MessageDirection::incoming);
        CHECK(hits->at(1).message.created_at == at(3000));
        CHECK(telemetry->reads_ok.load() == 1);
    }

    SECTION("the chat is the boundary: another chat's message never comes back") {
        store_one(7, 1, at(1000), {1.0F, 0.0F});
        auto other_chat = message(2, "other", at(2000));
        other_chat.chat_id = 8;
        REQUIRE((*store)->save(trace(), other_chat).result());
        REQUIRE((*store)->save_embedding(trace(), 8, 2, model, {1.0F, 0.0F}).result());
        auto hits = (*store)->similar_messages(trace(), 7, model, {1.0F, 0.0F}, 8).result();
        REQUIRE(hits);
        REQUIRE(hits->size() == 1);
        CHECK(hits->front().message.chat_id == 7);
    }

    SECTION("a vector from another model, or another dimension, is skipped, never compared") {
        store_one(7, 1, at(1000), {1.0F, 0.0F});
        store_one(7, 2, at(2000), {1.0F, 0.0F}, "some-other-model");
        store_one(7, 3, at(3000), {1.0F, 0.0F, 0.0F});
        auto hits = (*store)->similar_messages(trace(), 7, model, {1.0F, 0.0F}, 8).result();
        REQUIRE(hits);
        REQUIRE(hits->size() == 1);
        CHECK(hits->front().message.message_id == 1);
    }

    SECTION("the candidate window is the newest 32, so the oldest exact match is out") {
        for (core::MessageId id = 0; id < 33; ++id) {
            /* Message 0 is the perfect match; messages 1..32 are orthogonal to the query. */
            store_one(7, id + 1, at(1000 + id),
                      id == 0 ? std::vector<float>{1.0F, 0.0F} : std::vector<float>{0.0F, 1.0F});
        }
        auto hits = (*store)->similar_messages(trace(), 7, model, {1.0F, 0.0F}, 8).result();
        REQUIRE(hits);
        REQUIRE(hits->size() == 8);
        for (const auto& hit : *hits)
            CHECK(hit.message.message_id != 1); /* message_id 1 is the oldest row: id 0 + 1 */
    }

    SECTION("an empty store, an empty query and a limit of zero are empty answers, not errors") {
        auto hits = (*store)->similar_messages(trace(), 7, model, {1.0F, 0.0F}, 8).result();
        REQUIRE(hits);
        CHECK(hits->empty());
        auto empty_query = (*store)->similar_messages(trace(), 7, model, {}, 8).result();
        REQUIRE(empty_query);
        CHECK(empty_query->empty());
        auto zero_limit = (*store)->similar_messages(trace(), 7, model, {1.0F, 0.0F}, 0).result();
        REQUIRE(zero_limit);
        CHECK(zero_limit->empty());
    }
}

/* The row the vector hangs off may already be gone — retention can win the race between save and attach — and that is
   a no-op, not a failure; a vector that is not exactly dimension floats back is a row this store did not write. */
TEST_CASE("storage: an embedding attach is idempotent and a corrupt vector is skipped", "[storage][embedding]") {
    ScratchDatabase scratch{"embedding-edge"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    /* No message row: nothing to attach to, and the caller continues. */
    REQUIRE((*store)->save_embedding(trace(), 7, 404, "m", {1.0F, 0.0F}).result());

    REQUIRE((*store)->save(trace(), message(1, "hello", at(1000))).result());
    REQUIRE((*store)->save_embedding(trace(), 7, 1, "m", {1.0F, 0.0F}).result());
    /* A redelivery replaces the vector rather than growing a second row. */
    REQUIRE((*store)->save_embedding(trace(), 7, 1, "m", {0.0F, 1.0F}).result());
    auto hits = (*store)->similar_messages(trace(), 7, "m", {0.0F, 1.0F}, 8).result();
    REQUIRE(hits);
    REQUIRE(hits->size() == 1);
    CHECK(hits->front().score > 0.99F);

    /* A BLOB whose length is not the query's dimension is a row this store did not write. */
    sqlite3* raw = open_raw(scratch.path());
    exec_raw(raw, "UPDATE embeddings SET vector = x'0000' WHERE message_row_id = (SELECT id FROM "
                  "conversation_messages WHERE message_id = 1)");
    sqlite3_close(raw);
    auto corrupt = (*store)->similar_messages(trace(), 7, "m", {0.0F, 1.0F}, 8).result();
    REQUIRE(corrupt);
    CHECK(corrupt->empty());
}

TEST_CASE("storage: retention removes only messages older than the cutoff", "[storage]") {
    ScratchDatabase scratch{"retention"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    REQUIRE((*store)->save(trace(), message(1, "old", at(1000))).result());
    REQUIRE((*store)->save(trace(), message(2, "new", at(2000))).result());

    auto removed = (*store)->remove_older_than(trace(), at(1500)).result();
    REQUIRE(removed);
    REQUIRE(*removed == 1);
    REQUIRE(telemetry->deletes_ok.load() == 1);

    auto rows = (*store)->recent(trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 1);
    REQUIRE(rows->at(0).text == "new");
}

TEST_CASE("storage: a database from a newer build is refused, never written", "[storage]") {
    ScratchDatabase scratch{"newer"};
    {
        sqlite3* raw = open_raw(scratch.path());
        exec_raw(raw, "PRAGMA user_version = 99");
        sqlite3_close(raw);
    }
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto opened = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE_FALSE(opened);
    REQUIRE(opened.error().code == core::ErrorCode::memory_schema_error);
    REQUIRE(telemetry->sqlite_errors.load() == 1);
}

TEST_CASE("storage: a created_at this store did not write is a schema error, not a quiet default", "[storage]") {
    ScratchDatabase scratch{"corrupt-row"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);
    {
        sqlite3* raw = open_raw(scratch.path());
        exec_raw(raw, "INSERT INTO conversation_messages (chat_id, message_id, sender_user_id, direction, text, "
                      "created_at) VALUES (7, 1, 11, 'in', 'x', 'not-a-time')");
        sqlite3_close(raw);
    }
    auto rows = (*store)->recent(trace(), 7, 10).result();
    REQUIRE_FALSE(rows);
    REQUIRE(rows.error().code == core::ErrorCode::memory_schema_error);
}

TEST_CASE("storage: a message date is the fixed-width ISO-8601 text both ways", "[storage]") {
    const auto value = at(1765249200); /* 2025-12-09T03:00:00Z */
    REQUIRE(storage::format_timestamp(value) == "2025-12-09T03:00:00Z");
    REQUIRE(storage::parse_timestamp("2025-12-09T03:00:00Z") == value);
    /* Truncated to whole seconds, which is what the schema orders by. */
    const core::Timestamp with_millis{std::chrono::milliseconds{1765249200123}};
    REQUIRE(storage::format_timestamp(with_millis) == "2025-12-09T03:00:00Z");
    REQUIRE_FALSE(storage::parse_timestamp("2025-13-09T03:00:00Z"));
    REQUIRE_FALSE(storage::parse_timestamp("2025-12-09"));
}

/* A fact is one row per (chat, key): the upsert replaces it rather than appending, a lower-confidence write never
   overwrites a higher-confidence row, the read is floored and ordered by freshness, and a confidence off the 0..1
   scale is refused before any statement runs. */
TEST_CASE("storage: a fact is one row per chat and key", "[storage][facts]") {
    ScratchDatabase scratch{"facts"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    const auto fact = [](core::ChatId chat_id, std::string key, std::string value, double confidence) {
        core::UserFact row;
        row.chat_id = chat_id;
        row.key = std::move(key);
        row.value = std::move(value);
        row.confidence = confidence;
        return row;
    };

    SECTION("a second write to a key replaces the row, and a lower confidence does not") {
        REQUIRE((*store)->upsert_fact(trace(), fact(7, "coffee", "black", 0.8)).result());
        REQUIRE(telemetry->saves_ok.load() == 1);
        REQUIRE((*store)->upsert_fact(trace(), fact(7, "coffee", "with sugar", 0.9)).result());
        REQUIRE((*store)->upsert_fact(trace(), fact(7, "coffee", "with milk", 0.2)).result());
        auto sourced = fact(7, "city", "Riga", 0.8);
        sourced.source_message_id = 12;
        REQUIRE((*store)->upsert_fact(trace(), sourced).result());

        auto rows = (*store)->facts_for(trace(), 7, 0.0, 20).result();
        REQUIRE(rows);
        REQUIRE(rows->size() == 2); /* three writes to one key, one row */
        CHECK(rows->at(0).key == "city");
        CHECK(rows->at(0).source_message_id == 12);
        CHECK(rows->at(0).updated_at.time_since_epoch().count() > 0);
        CHECK(rows->at(1).key == "coffee");
        CHECK(rows->at(1).value == "with sugar");
        CHECK(rows->at(1).confidence == 0.9);
        CHECK_FALSE(rows->at(1).source_message_id);

        /* The key alone is not the identity: another chat's fact is a row of its own. */
        REQUIRE((*store)->upsert_fact(trace(), fact(8, "coffee", "latte", 0.5)).result());
        auto other = (*store)->facts_for(trace(), 8, 0.0, 20).result();
        REQUIRE(other);
        REQUIRE(other->size() == 1);
        CHECK(other->front().value == "latte");
    }

    SECTION("the read is floored, bounded and newest-updated first") {
        REQUIRE((*store)->upsert_fact(trace(), fact(7, "a", "1", 0.9)).result());
        REQUIRE((*store)->upsert_fact(trace(), fact(7, "b", "2", 0.4)).result());
        REQUIRE((*store)->upsert_fact(trace(), fact(7, "c", "3", 0.7)).result());
        /* Distinct freshness, because writes inside one clock second share `updated_at`. */
        {
            sqlite3* raw = open_raw(scratch.path());
            exec_raw(raw, "UPDATE facts SET updated_at = '2025-01-01T00:00:00Z' WHERE key = 'a'");
            exec_raw(raw, "UPDATE facts SET updated_at = '2025-01-02T00:00:00Z' WHERE key = 'b'");
            exec_raw(raw, "UPDATE facts SET updated_at = '2025-01-03T00:00:00Z' WHERE key = 'c'");
            sqlite3_close(raw);
        }
        auto rows = (*store)->facts_for(trace(), 7, 0.6, 20).result();
        REQUIRE(rows);
        REQUIRE(rows->size() == 2); /* b is below the floor */
        CHECK(rows->at(0).key == "c");
        CHECK(rows->at(1).key == "a");

        auto bounded = (*store)->facts_for(trace(), 7, 0.0, 1).result();
        REQUIRE(bounded);
        REQUIRE(bounded->size() == 1);
        CHECK(bounded->front().key == "c");
        auto none = (*store)->facts_for(trace(), 7, 0.0, 0).result();
        REQUIRE(none);
        CHECK(none->empty());
    }

    SECTION("a confidence outside 0..1 is refused, never clamped, and writes nothing") {
        auto write = (*store)->upsert_fact(trace(), fact(7, "bad", "x", 1.5)).result();
        REQUIRE_FALSE(write);
        CHECK(write.error().code == core::ErrorCode::fact_confidence_invalid);
        auto floor = (*store)->facts_for(trace(), 7, -0.5, 20).result();
        REQUIRE_FALSE(floor);
        CHECK(floor.error().code == core::ErrorCode::fact_confidence_invalid);
        auto rows = (*store)->facts_for(trace(), 7, 0.0, 20).result();
        REQUIRE(rows);
        CHECK(rows->empty());
    }
}

TEST_CASE("storage: a recall hit is read with its dialogue window", "[storage][embedding][RULE-MEMORY-05]") {
    ScratchDatabase scratch{"context"};
    auto store = storage::create_memory_store(scratch.path(), std::make_shared<RecordingTelemetry>());
    REQUIRE(store);
    REQUIRE((*store)->save(trace(), message(11, "old", at(1000))).result());
    REQUIRE((*store)->save(trace(), message(9, "tie a", at(2000))).result());
    REQUIRE((*store)->save(trace(), message(10, "tie b", at(2000))).result());
    REQUIRE((*store)->save(trace(), message(12, "new", at(3000))).result());
    auto other = message(13, "other chat", at(2000));
    other.chat_id = 8;
    REQUIRE((*store)->save(trace(), other).result());
    auto around = (*store)->context_around(trace(), 7, 10, 1, 1).result();
    REQUIRE(around);
    CHECK((around->size() == 3 && around->at(0).message_id == 9 && around->at(1).message_id == 10 &&
           around->at(2).message_id == 12 && around->at(0).chat_id == 7));
    auto oldest = (*store)->context_around(trace(), 7, 11, 2, 1).result();
    REQUIRE(oldest);
    CHECK((oldest->size() == 2 && oldest->at(0).message_id == 11 && oldest->at(1).message_id == 9));
    auto newest = (*store)->context_around(trace(), 7, 12, 1, 2).result();
    REQUIRE(newest);
    CHECK((newest->size() == 2 && newest->at(0).message_id == 10));
    auto gone = (*store)->context_around(trace(), 7, 404, 2, 2).result();
    REQUIRE(gone);
    CHECK(gone->empty());
}
