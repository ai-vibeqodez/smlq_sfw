/** @file history_import_test.cpp A Telegram JSON export into the store: UTC normalization, direction, the batch and
    its cursor, idempotent rerun, resume, quarantine, the embedding hook, and what the log may not name */

#include "storage/history_importer.hpp"
#include "storage/memory_store_factory.hpp"

#include "history_export_parser.hpp"

#include "testing.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>

#include <sqlite3.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;
namespace testing = aw::smlq_sfw::infra::storage::testing;

using testing::at;
using testing::cursor_key;
using testing::exec_raw;
using testing::export_text;
using testing::join;
using testing::LogCapture;
using testing::message_json;
using testing::open_raw;
using testing::RecordingTelemetry;
using testing::row_count;
using testing::ScratchExport;
using testing::trace;

/* An export's messages land with the export's absolute instant (never the local `date` beside it), the direction its
   sender implies, its text rebuilt from the entity array, and `source = "imported"`; a service message is passed over
   and the cursor still covers it. */
TEST_CASE("storage: an export imports with its UTC instant, text and direction", "[storage][history]") {
    ScratchExport scratch{"export"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);

    const auto messages = join({
        message_json(1, R"("hello")", 1577836800),
        message_json(2, R"([{"type":"bold","text":"I "},"said it"])", 1577836801, "user42"),
        R"({"id":3,"type":"service","date":"2020-01-01T07:00:02","date_unixtime":"1577836802"})",
    });
    const auto path = scratch.write(export_text(messages));

    auto importer = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(importer);
    auto summary = (*importer)->import(trace(), path, {}).result();
    REQUIRE(summary);
    CHECK(summary->imported == 2);
    CHECK(summary->skipped == 1);
    CHECK(summary->quarantined == 0);
    CHECK(summary->batches == 1);
    CHECK_FALSE(summary->already_applied);
    CHECK(summary->file_hash.size() == 64); /* lowercase hex SHA-256 */

    /* The store's own query: two rows, newest first, the export's UTC instant rather than its 07:00 local `date`. */
    auto rows = (*store)->recent(trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 2);
    CHECK(rows->at(0).message_id == 2);
    CHECK(rows->at(0).text == "I said it");
    CHECK(rows->at(0).direction == core::MessageDirection::outgoing); /* from_id user42 is the export's owner */
    CHECK(rows->at(0).source == "imported");
    CHECK(rows->at(1).message_id == 1);
    CHECK(rows->at(1).text == "hello");
    CHECK(rows->at(1).direction == core::MessageDirection::incoming);
    CHECK(rows->at(1).sender_user_id == 99);
    CHECK(rows->at(1).created_at == at(1577836800));
    CHECK(rows->at(1).source == "imported");
    CHECK(telemetry->imported.load() == 2);
    CHECK(telemetry->skipped.load() == 1);
    CHECK(telemetry->batches.load() == 1);

    /* The cursor is the last entry's key, the service message included, so a rerun recognises the whole file. */
    sqlite3* raw = open_raw(scratch.database());
    CHECK(cursor_key(raw) == "7:3");
    sqlite3_close(raw);
}

/* A forwarded post keeps its mark in the kind: the export's `forwarded_from` name is never stored, only the fact that
   the words are a third party's — so the prompt frames an imported forward exactly as it frames a live one. */
TEST_CASE("storage: an exported forward imports with the forwarded kind", "[storage][history]") {
    ScratchExport scratch{"forwarded"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);

    const auto messages = join({
        message_json(1, R"("his own words")", 1577836800),
        R"({"id":2,"type":"message","date":"2020-01-01T07:00:01","date_unixtime":"1577836801","from":"Channel",)"
        R"("from_id":"channel123","forwarded_from":"A public channel","text":"forwarded words"})",
    });
    const auto path = scratch.write(export_text(messages));

    auto importer = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(importer);
    auto summary = (*importer)->import(trace(), path, {}).result();
    REQUIRE(summary);
    CHECK(summary->imported == 2);

    auto rows = (*store)->recent(trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 2);
    CHECK(rows->at(0).message_id == 2);
    CHECK(rows->at(0).text == "forwarded words");
    CHECK(rows->at(0).kind == core::MessageKind::forwarded);
    CHECK(rows->at(1).message_id == 1);
    CHECK(rows->at(1).kind == core::MessageKind::text);
}

/* The file hash, not the path, is the import's identity: a second run of the same content writes nothing, under its
   own name or under a copy's. */
TEST_CASE("storage: importing the same export twice adds nothing", "[storage][history]") {
    ScratchExport scratch{"rerun"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);
    const auto messages = join({message_json(1, R"("one")", 1000), message_json(2, R"("two")", 2000)});
    const auto path = scratch.write(export_text(messages));

    auto first = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(first);
    auto first_summary = (*first)->import(trace(), path, {}).result();
    REQUIRE(first_summary);
    REQUIRE(first_summary->imported == 2);
    const int saves = telemetry->saves_ok.load();

    auto again = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(again);
    auto second = (*again)->import(trace(), path, {}).result();
    REQUIRE(second);
    CHECK(second->already_applied);
    CHECK(second->imported == 0);
    CHECK(second->skipped == 0);
    CHECK(second->quarantined == 0);
    CHECK(second->batches == 0);
    CHECK(telemetry->saves_ok.load() == saves);

    /* The same content under another name is the same import. */
    const auto copy = scratch.write(export_text(messages), "copy.json");
    auto copied = (*again)->import(trace(), copy, {}).result();
    REQUIRE(copied);
    CHECK(copied->already_applied);
    CHECK(telemetry->saves_ok.load() == saves);

    sqlite3* raw = open_raw(scratch.database());
    CHECK(row_count(raw) == 2);
    sqlite3_close(raw);
}

/* An interrupted import is one whose last committed batch is behind the file: its cursor is that batch's last key and
   only the batches after it are missing. The rerun writes the tail and nothing before it. */
TEST_CASE("storage: an interrupted import resumes at its cursor", "[storage][history]") {
    ScratchExport scratch{"resume"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);
    std::vector<std::string> parts;
    for (std::int64_t id = 1; id <= 5; ++id)
        parts.push_back(message_json(id, R"("m")", 1000 + id));
    const auto path = scratch.write(export_text(join(parts)));

    auto first = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(first);
    auto summary = (*first)->import(trace(), path, {}).result();
    REQUIRE(summary);
    REQUIRE(summary->imported == 5);

    /* The state a crash leaves: rows 1..2 and the cursor of the batch that stored them, nothing after. */
    {
        sqlite3* raw = open_raw(scratch.database());
        exec_raw(raw, "DELETE FROM conversation_messages WHERE message_id > 2");
        exec_raw(raw, "UPDATE import_cursor SET last_record_key = '7:2'");
        sqlite3_close(raw);
    }

    auto resumed_telemetry = std::make_shared<RecordingTelemetry>();
    auto resumed = storage::create_history_importer(scratch.database(), resumed_telemetry);
    REQUIRE(resumed);
    auto tail = (*resumed)->import(trace(), path, {}).result();
    REQUIRE(tail);
    CHECK_FALSE(tail->already_applied);
    CHECK(tail->imported == 3);                     /* the tail only */
    CHECK(resumed_telemetry->saves_ok.load() == 3); /* the committed prefix was not written again */

    sqlite3* raw = open_raw(scratch.database());
    CHECK(row_count(raw) == 5);
    CHECK(cursor_key(raw) == "7:5");
    sqlite3_close(raw);
}

/* The fuzzer found this: `date_unixtime` is an arbitrary int64, and a seconds value past the millisecond range
   overflowed the conversion to Timestamp. The parser now refuses the record instead of wrapping the instant. */
TEST_CASE("storage: an export date outside the timestamp range is quarantined", "[storage][history]") {
    const std::string document = R"({"chats":{"list":[{"id":7,"messages":[
        {"id":1,"date_unixtime":9223372036854775807,"text":"CANARY high"},
        {"id":2,"date_unixtime":-9223372036854775808,"text":"CANARY low"}
    ]}]}})";
    auto parsed = storage::parse_export(document, trace());
    REQUIRE(parsed);
    REQUIRE(parsed->entries.size() == 2);
    CHECK(parsed->entries.at(0).key == "7:1");
    CHECK(parsed->entries.at(1).key == "7:2");
    for (const auto& entry : parsed->entries) {
        CHECK(entry.kind == storage::ExportEntryKind::quarantined);
        CHECK(entry.reason == "the message date is outside the supported range");
        CHECK(entry.message.text.empty());
    }
}

/* A record the export cannot describe is counted, logged with its key and its reason, and left out; the well-formed
   ones of the same batch are stored. Message text never reaches a line at any level. */
TEST_CASE("storage: a malformed record is quarantined and the rest still imports", "[storage][history]") {
    ScratchExport scratch{"quarantine"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);
    const auto messages = join({
        message_json(1, R"("CANARY good")", 1000),
        R"({"id":2,"type":"message","date":"2020-01-01T07:00:00","from":"x","from_id":"user99","text":"CANARY no date"})",
        R"({"type":"message","date_unixtime":"1003","text":"CANARY no id"})",
        R"("not an object")",
        message_json(5, R"("")", 1004),
        message_json(6, R"("CANARY last")", 1005),
    });
    const auto path = scratch.write(export_text(messages));

    LogCapture logs;
    auto importer = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(importer);
    auto summary = (*importer)->import(trace(), path, {}).result();
    REQUIRE(summary);
    CHECK(summary->imported == 2);
    CHECK(summary->quarantined == 3);
    CHECK(summary->skipped == 1);
    /* The run is not aborted, and its last committed batch is the file's last entry, a record it did read. */
    CHECK(summary->batches == 1);

    const auto line = logs.line_containing(spdlog::level::warn, "record=7:2 reason=the message has no date_unixtime");
    CHECK(!line.empty());
    CHECK(!line.contains("CANARY"));
    CHECK(!logs.any_line_contains("CANARY"));

    auto rows = (*store)->recent(trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 2);
    CHECK(rows->at(0).message_id == 6);
    CHECK(rows->at(1).message_id == 1);

    sqlite3* raw = open_raw(scratch.database());
    CHECK(cursor_key(raw) == "7:6");
    sqlite3_close(raw);
}

/* Batches are 500 records: the first transaction commits at the 500th, the tail's own covers the rest, and the
   cursor moves with each — never ahead of the rows it names. */
TEST_CASE("storage: an import commits in batches of 500 and the cursor follows", "[storage][history]") {
    ScratchExport scratch{"batches"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);
    std::vector<std::string> parts;
    for (std::int64_t id = 1; id <= 501; ++id)
        parts.push_back(message_json(id, R"("m")", 1000 + id));
    const auto path = scratch.write(export_text(join(parts)));

    auto importer = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(importer);
    auto summary = (*importer)->import(trace(), path, {}).result();
    REQUIRE(summary);
    CHECK(summary->imported == 501);
    CHECK(summary->batches == 2);
    CHECK(telemetry->batches.load() == 2);
    CHECK(telemetry->imported.load() == 501);

    sqlite3* raw = open_raw(scratch.database());
    CHECK(row_count(raw) == 501);
    CHECK(cursor_key(raw) == "7:501");
    sqlite3_close(raw);
}

/* A document that is not a Telegram export is refused before anything is written, and the refusal is the code the
   operator's CLI reports. */
TEST_CASE("storage: a document that is not an export is refused", "[storage][history]") {
    ScratchExport scratch{"invalid"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);
    auto importer = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(importer);

    LogCapture logs;
    SECTION("not JSON") {
        auto refused = (*importer)->import(trace(), scratch.write("this is not json"), {}).result();
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::memory_import_invalid);
        CHECK(!logs.line_containing(spdlog::level::err, "not JSON").empty());
    }
    SECTION("JSON without a chats list") {
        auto refused = (*importer)->import(trace(), scratch.write(R"({"about":"x"})"), {}).result();
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::memory_import_invalid);
    }
    SECTION("a path that cannot be read") {
        auto refused = (*importer)->import(trace(), scratch.file("absent.json"), {}).result();
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::memory_import_invalid);
    }

    sqlite3* raw = open_raw(scratch.database());
    CHECK(row_count(raw) == 0);
    CHECK(cursor_key(raw).empty());
    sqlite3_close(raw);
}

/* The embedding hook runs after the batch that stored its message committed — a read from another connection already
   sees the row — and a hook that fails costs only that message's embedding. */
TEST_CASE("storage: the embedding hook runs after the commit and its failure is ignored",
          "[storage][history][embedding]") {
    ScratchExport scratch{"embedding"};
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.database(), telemetry);
    REQUIRE(store);
    const auto messages = join({message_json(1, R"("one")", 1000), message_json(2, R"("two")", 2000)});
    const auto path = scratch.write(export_text(messages));

    struct Seen {
        std::vector<core::MessageId> ids;
        std::vector<bool> visible; /* the rows were already readable from another connection when the hook ran */
    };
    auto seen = std::make_shared<Seen>();
    auto reader = *store;
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — by value, and they outlive it
    auto hook = [reader, seen](
                    core::TraceId trace_id,
                    core::MemoryMessage message) -> aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> {
        auto rows = co_await reader->recent(trace_id, 7, 10);
        seen->ids.push_back(message.message_id);
        seen->visible.push_back(rows.has_value() && rows->size() == 2);
        if (message.message_id == 1)
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "embedding server is down"});
        co_return {};
    };

    LogCapture logs;
    auto importer = storage::create_history_importer(scratch.database(), telemetry);
    REQUIRE(importer);
    auto summary = (*importer)->import(trace(), path, hook).result();
    REQUIRE(summary);
    CHECK(summary->imported == 2);
    REQUIRE(seen->ids.size() == 2);
    CHECK(seen->ids.at(0) == 1);
    CHECK(seen->ids.at(1) == 2);
    CHECK(seen->visible.at(0));
    CHECK(seen->visible.at(1));
    CHECK(!logs.line_containing(spdlog::level::warn, "embedding skipped").empty());

    auto rows = (*store)->recent(trace(), 7, 10).result();
    REQUIRE(rows);
    CHECK(rows->size() == 2); /* the failed embedding never costs the message */
}
