/** @file media_store_test.cpp the media half of the message store: the kind a row was written with, the text that
    arrives for it later, and a row this store did not write */

#include "storage/memory_store_factory.hpp"

#include "migrator.hpp"
#include "testing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <sqlite3.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;
namespace testing = aw::smlq_sfw::infra::storage::testing;

namespace {

/* One case's database in its own directory under TMPDIR, removed when the case ends. */
class ScratchStore {
public:
    explicit ScratchStore(std::string name)
        : root_(std::filesystem::temp_directory_path() / ("smlq_media_" + std::move(name))) {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        std::filesystem::create_directories(root_, error);
        REQUIRE(!error);
    }
    ~ScratchStore() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }
    ScratchStore(const ScratchStore&) = delete;
    ScratchStore& operator=(const ScratchStore&) = delete;

    [[nodiscard]] std::string path() const { return (root_ / "state.sqlite3").string(); }

private:
    std::filesystem::path root_;
};

core::Timestamp at(std::int64_t unix_seconds) {
    return core::Timestamp{std::chrono::seconds{unix_seconds}};
}

/* The row the message subscription stores: a voice note's arrival, with no text yet. */
core::MemoryMessage placeholder(core::ChatId chat_id, core::MessageId id, std::int64_t unix_seconds) {
    core::MemoryMessage value;
    value.chat_id = chat_id;
    value.message_id = id;
    value.sender_user_id = 11;
    value.direction = core::MessageDirection::incoming;
    value.created_at = at(unix_seconds);
    return value;
}

/* The row the transcription publishes: the placeholder's ids, the event's text and kind. */
core::MemoryMessage media_text(core::ChatId chat_id, core::MessageId id, std::string text,
                               core::MessageKind kind = core::MessageKind::voice) {
    core::MemoryMessage value = placeholder(chat_id, id, 1000);
    value.text = std::move(text);
    value.kind = kind;
    return value;
}

bool column_exists(sqlite3* db, std::string_view table, std::string_view column) {
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, "SELECT count(*) FROM pragma_table_info(?) WHERE name = ?", -1, &stmt, nullptr) ==
            SQLITE_OK);
    sqlite3_bind_text(stmt, 1, table.data(), static_cast<int>(table.size()), SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, column.data(), static_cast<int>(column.size()), SQLITE_STATIC);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    const bool found = sqlite3_column_int(stmt, 0) > 0;
    sqlite3_finalize(stmt);
    return found;
}

} // namespace

/* The two writes are unordered: the message subscription may have stored the placeholder row before the transcript
   arrives, or the transcript may win the race. Either way one row exists afterwards, and it is the message's. */
TEST_CASE("storage: a media text attaches to the stored row or inserts it", "[storage][media][RULE-MEMORY-01]") {
    ScratchStore scratch{"attach"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    SECTION("the placeholder the arrival stored is updated, and its sender and date stay the arrival's") {
        REQUIRE((*store)->save(testing::trace(), placeholder(7, 1, 1000)).result());
        REQUIRE((*store)->attach_media_text(testing::trace(), media_text(7, 1, "his spoken words")).result());
        REQUIRE(telemetry->saves_ok.load() == 2);

        auto rows = (*store)->recent(testing::trace(), 7, 10).result();
        REQUIRE(rows);
        REQUIRE(rows->size() == 1); /* updated, never appended */
        CHECK(rows->front().text == "his spoken words");
        CHECK(rows->front().kind == core::MessageKind::voice);
        CHECK(rows->front().sender_user_id == 11);
        CHECK(rows->front().created_at == at(1000));
    }

    SECTION("a repeated attach writes the same row and changes nothing else") {
        REQUIRE((*store)->save(testing::trace(), placeholder(7, 4, 1000)).result());
        REQUIRE((*store)->attach_media_text(testing::trace(), media_text(7, 4, "spoken")).result());
        REQUIRE((*store)->attach_media_text(testing::trace(), media_text(7, 4, "spoken")).result());
        auto rows = (*store)->recent(testing::trace(), 7, 10).result();
        REQUIRE(rows);
        REQUIRE(rows->size() == 1);
        CHECK(rows->front().text == "spoken");
        CHECK(rows->front().kind == core::MessageKind::voice);
    }

    SECTION("an event that won the race inserts the row with everything it carries") {
        REQUIRE((*store)
                    ->attach_media_text(testing::trace(),
                                        media_text(7, 2, "the photo shows a dog", core::MessageKind::image))
                    .result());
        auto rows = (*store)->recent(testing::trace(), 7, 10).result();
        REQUIRE(rows);
        REQUIRE(rows->size() == 1);
        CHECK(rows->front().message_id == 2);
        CHECK(rows->front().text == "the photo shows a dog");
        CHECK(rows->front().kind == core::MessageKind::image);
        CHECK(rows->front().source == "live");
    }

    SECTION("the identity is the pair: the same message id in another chat is a row of its own") {
        REQUIRE((*store)->save(testing::trace(), placeholder(8, 1, 1000)).result());
        REQUIRE((*store)->attach_media_text(testing::trace(), media_text(7, 1, "hers")).result());
        auto ours = (*store)->recent(testing::trace(), 7, 10).result();
        REQUIRE(ours);
        REQUIRE(ours->size() == 1);
        CHECK(ours->front().text == "hers");
        auto theirs = (*store)->recent(testing::trace(), 8, 10).result();
        REQUIRE(theirs);
        REQUIRE(theirs->size() == 1);
        CHECK(theirs->front().text.empty()); /* the other chat's placeholder is untouched */
        CHECK(theirs->front().kind == core::MessageKind::text);
    }

    SECTION("retention removes an attached media row like any other") {
        REQUIRE((*store)->attach_media_text(testing::trace(), media_text(7, 3, "old words")).result());
        auto removed = (*store)->remove_older_than(testing::trace(), at(2000)).result();
        REQUIRE(removed);
        CHECK(*removed == 1);
        auto rows = (*store)->recent(testing::trace(), 7, 10).result();
        REQUIRE(rows);
        CHECK(rows->empty());
    }
}

/* Both reads carry the kind: the reply prompt renders a stored voice note's transcript with its provenance, and a
   recalled transcript is still a transcript. */
TEST_CASE("storage: a stored kind is read back by the window and by the search", "[storage][media]") {
    ScratchStore scratch{"kind"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    core::MemoryMessage spoken = media_text(7, 1, "spoken");
    REQUIRE((*store)->save(testing::trace(), spoken).result());
    REQUIRE((*store)->save_embedding(testing::trace(), 7, 1, "m", {1.0F, 0.0F}).result());

    auto rows = (*store)->recent(testing::trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 1);
    CHECK(rows->front().kind == core::MessageKind::voice);

    auto hits = (*store)->similar_messages(testing::trace(), 7, "m", {1.0F, 0.0F}, 8).result();
    REQUIRE(hits);
    REQUIRE(hits->size() == 1);
    CHECK(hits->front().message.kind == core::MessageKind::voice);
    CHECK(hits->front().message.text == "spoken");
}

/* A forwarded post's mark is its kind: the row a live message and an import both write is read back as `forwarded`,
   so the prompt can frame the words months later without the channel's flag. */
TEST_CASE("storage: a forwarded row is stored and read back with its kind", "[storage][media]") {
    ScratchStore scratch{"forwarded"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    core::MemoryMessage post = media_text(7, 2, "переслано", core::MessageKind::forwarded);
    REQUIRE((*store)->save(testing::trace(), post).result());
    REQUIRE((*store)->save_embedding(testing::trace(), 7, 2, "m", {1.0F, 0.0F}).result());

    auto rows = (*store)->recent(testing::trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 1);
    CHECK(rows->front().kind == core::MessageKind::forwarded);
    auto hits = (*store)->similar_messages(testing::trace(), 7, "m", {1.0F, 0.0F}, 8).result();
    REQUIRE(hits);
    REQUIRE(hits->size() == 1);
    CHECK(hits->front().message.kind == core::MessageKind::forwarded);
}

/* A kind this build does not know is a row this store did not write: named by the read, never read back as `text`. */
TEST_CASE("storage: a kind this build does not know is a schema error, not a quiet default", "[storage][media]") {
    ScratchStore scratch{"unknown-kind"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);
    REQUIRE((*store)->save(testing::trace(), placeholder(7, 1, 1000)).result());
    REQUIRE((*store)->save_embedding(testing::trace(), 7, 1, "m", {1.0F, 0.0F}).result());
    {
        sqlite3* raw = testing::open_raw(scratch.path());
        testing::exec_raw(raw, "UPDATE conversation_messages SET kind = 'gif'");
        sqlite3_close(raw);
    }
    auto rows = (*store)->recent(testing::trace(), 7, 10).result();
    REQUIRE_FALSE(rows);
    CHECK(rows.error().code == core::ErrorCode::memory_schema_error);
    auto hits = (*store)->similar_messages(testing::trace(), 7, "m", {1.0F, 0.0F}, 8).result();
    REQUIRE_FALSE(hits);
    CHECK(hits.error().code == core::ErrorCode::memory_schema_error);
}

/* The column arrives with its own step: a file rolled back one version loses it, and migrating again brings it back. */
TEST_CASE("storage: the kind is a column of the message row and its step drops it on the way back",
          "[storage][media]") {
    ScratchStore scratch{"kind-migration"};
    sqlite3* raw = testing::open_raw(scratch.path());
    REQUIRE(storage::migrate(raw));
    REQUIRE(column_exists(raw, "conversation_messages", "kind"));

    /* Back to the version before the step that adds it — 9, since the kind is migration 10. */
    REQUIRE(storage::rollback_to(raw, 9));
    CHECK_FALSE(column_exists(raw, "conversation_messages", "kind"));

    REQUIRE(storage::migrate(raw));
    CHECK(column_exists(raw, "conversation_messages", "kind"));
    sqlite3_close(raw);
}
