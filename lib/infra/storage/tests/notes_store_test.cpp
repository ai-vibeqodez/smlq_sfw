/** @file notes_store_test.cpp the note half of the store: its own migration, the chat's notes, the keyword scan and
    the vector ranking, the two bounds, the cascade and the promise that no note text is logged */

#include "storage/memory_store_factory.hpp"

#include "migrator.hpp"
#include "testing.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>
#include <spdlog/spdlog.h>

#include <sqlite3.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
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
        : root_(std::filesystem::temp_directory_path() / ("smlq_notes_" + std::move(name))) {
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

bool table_exists(sqlite3* db, std::string_view name) {
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, "SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name = ?", -1, &stmt,
                               nullptr) == SQLITE_OK);
    sqlite3_bind_text(stmt, 1, name.data(), static_cast<int>(name.size()), SQLITE_STATIC);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    const bool found = sqlite3_column_int(stmt, 0) > 0;
    sqlite3_finalize(stmt);
    return found;
}

/* Every text a keyword search answered, in the order the store answered it. */
std::vector<std::string> texts(const std::vector<core::Note>& notes) {
    std::vector<std::string> result;
    result.reserve(notes.size());
    for (const auto& note : notes) {
        result.push_back(note.text);
    }
    return result;
}

std::string repeated(std::string_view piece, std::size_t count) {
    std::string text;
    text.reserve(piece.size() * count);
    for (std::size_t index = 0; index < count; ++index) {
        text += piece;
    }
    return text;
}

} // namespace

/* The notes are their own step: the tables arrive with version 11 and the `down` drops the child first, because the
   embedding points at the note. */
TEST_CASE("storage: the notes are a migration of their own and the down undoes it", "[storage][notes]") {
    ScratchStore scratch{"migration"};
    sqlite3* raw = testing::open_raw(scratch.path());
    REQUIRE(storage::migrate(raw));
    REQUIRE(table_exists(raw, "notes"));
    REQUIRE(table_exists(raw, "note_embeddings"));

    REQUIRE(storage::rollback_to(raw, 10));
    CHECK_FALSE(table_exists(raw, "notes"));
    CHECK_FALSE(table_exists(raw, "note_embeddings"));

    REQUIRE(storage::migrate(raw));
    CHECK(table_exists(raw, "notes"));
    CHECK(table_exists(raw, "note_embeddings"));
    sqlite3_close(raw);
}

/* A note is stored, returns its row id, is read newest first, and is never visible from another chat. */
TEST_CASE("storage: a note is stored and read by its chat", "[storage][notes]") {
    ScratchStore scratch{"save"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    const auto first = (*store)->save_note(testing::trace(), 7, "the door code is 1234").result();
    REQUIRE(first);
    CHECK(*first > 0);
    const auto second = (*store)->save_note(testing::trace(), 7, "the wifi password is hunter2").result();
    REQUIRE(second);
    CHECK(*second > *first);
    REQUIRE((*store)->save_note(testing::trace(), 8, "the garage code is 9999").result());

    SECTION("the chat's own notes come back, newest first") {
        auto found = (*store)->notes_matching(testing::trace(), 7, "is", 10).result();
        REQUIRE(found);
        CHECK(texts(*found) == std::vector<std::string>{"the wifi password is hunter2", "the door code is 1234"});
        CHECK(telemetry->saves_ok.load() == 3);
    }

    SECTION("another chat's note is never answered") {
        auto found = (*store)->notes_matching(testing::trace(), 8, "code", 10).result();
        REQUIRE(found);
        CHECK(texts(*found) == std::vector<std::string>{"the garage code is 9999"});
        auto not_here = (*store)->notes_matching(testing::trace(), 7, "9999", 10).result();
        REQUIRE(not_here);
        CHECK(not_here->empty());
    }

    SECTION("an empty needle, a zero limit and an unknown word answer none") {
        auto empty = (*store)->notes_matching(testing::trace(), 7, "", 10).result();
        REQUIRE(empty);
        CHECK(empty->empty());
        auto zero = (*store)->notes_matching(testing::trace(), 7, "is", 0).result();
        REQUIRE(zero);
        CHECK(zero->empty());
        auto missed = (*store)->notes_matching(testing::trace(), 7, "no such word", 10).result();
        REQUIRE(missed);
        CHECK(missed->empty());
    }
}

/* The text is 1..2,000 code points — a Cyrillic letter is one — and the refusal is before any statement. */
TEST_CASE("storage: the note text is bounded in code points", "[storage][notes]") {
    ScratchStore scratch{"text"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    SECTION("an empty note is refused") {
        auto refused = (*store)->save_note(testing::trace(), 7, "").result();
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::note_text_invalid);
    }

    SECTION("2,000 Cyrillic letters are accepted, and 2,001 are not") {
        const std::string longest = repeated("я", core::kMaxNoteChars);
        REQUIRE((*store)->save_note(testing::trace(), 7, longest).result());
        auto found = (*store)->notes_matching(testing::trace(), 7, "я", 10).result();
        REQUIRE(found);
        CHECK(found->size() == 1);
        CHECK(found->front().text == longest);

        auto refused = (*store)->save_note(testing::trace(), 7, repeated("я", core::kMaxNoteChars + 1)).result();
        REQUIRE_FALSE(refused);
        CHECK(refused.error().code == core::ErrorCode::note_text_invalid);
    }
}

/* The per-chat ceiling is the store's, enforced by the insert itself, and the refusal names the chat and never the
   note. A second chat starts at its own zero. */
TEST_CASE("storage: a chat is bounded to 500 notes and the refusal never logs the text", "[storage][notes]") {
    ScratchStore scratch{"cap"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    for (std::size_t index = 0; index < core::kMaxNotesPerChat; ++index) {
        REQUIRE((*store)->save_note(testing::trace(), 7, fmt::format("note {}", index)).result());
    }
    auto all = (*store)->notes_matching(testing::trace(), 7, "note", core::kMaxNotesPerChat).result();
    REQUIRE(all);
    CHECK(all->size() == core::kMaxNotesPerChat);

    testing::LogCapture logs;
    const core::TraceId trace = testing::trace();
    auto refused = (*store)->save_note(trace, 7, "the one note past the ceiling").result();
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == core::ErrorCode::note_limit_reached);
    const std::string limit_line = logs.line_containing(spdlog::level::err, "note_limit_reached");
    REQUIRE_FALSE(limit_line.empty());
    CHECK(limit_line.find(trace) != std::string::npos);
    CHECK(limit_line.find(fmt::format("chat {}", 7)) != std::string::npos);
    CHECK_FALSE(logs.any_line_contains("the one note past the ceiling"));

    /* The ceiling is per chat, not per store. */
    REQUIRE((*store)->save_note(testing::trace(), 8, "its own first note").result());
}

/* The keyword scan treats the needle literally: a `%`, `_` or `\` in a code is not a wildcard. The `LIKE` default is
   ASCII case-insensitive, which is the documented ceiling for Russian case. */
TEST_CASE("storage: a keyword is matched literally and ASCII case is ignored", "[storage][notes]") {
    ScratchStore scratch{"keyword"};
    auto store = storage::create_memory_store(scratch.path(), std::make_shared<testing::RecordingTelemetry>());
    REQUIRE(store);

    for (const auto& note :
         {"50% off", "100 off", "a_b", "axb", "back\\slash", "backslash", "ABC", "abc", "Привет", "привет"}) {
        REQUIRE((*store)->save_note(testing::trace(), 7, note).result());
    }

    auto percent = (*store)->notes_matching(testing::trace(), 7, "50%", 10).result();
    REQUIRE(percent);
    CHECK(texts(*percent) == std::vector<std::string>{"50% off"});
    auto underscore = (*store)->notes_matching(testing::trace(), 7, "a_b", 10).result();
    REQUIRE(underscore);
    CHECK(texts(*underscore) == std::vector<std::string>{"a_b"});
    auto backslash = (*store)->notes_matching(testing::trace(), 7, "\\", 10).result();
    REQUIRE(backslash);
    CHECK(texts(*backslash) == std::vector<std::string>{"back\\slash"});
    auto ascii = (*store)->notes_matching(testing::trace(), 7, "abc", 10).result();
    REQUIRE(ascii);
    CHECK(ascii->size() == 2);
    auto cyrillic = (*store)->notes_matching(testing::trace(), 7, "привет", 10).result();
    REQUIRE(cyrillic);
    CHECK(texts(*cyrillic) == std::vector<std::string>{"привет"});
}

/* The semantic search ranks by cosine over the chat's embedded notes, skips a note of another model or dimension and
   a BLOB this store did not write, and answers the best `limit` of them. */
TEST_CASE("storage: a note is found by meaning inside its chat", "[storage][notes]") {
    ScratchStore scratch{"similar"};
    auto store = storage::create_memory_store(scratch.path(), std::make_shared<testing::RecordingTelemetry>());
    REQUIRE(store);

    const auto alpha = (*store)->save_note(testing::trace(), 7, "alpha").result();
    REQUIRE(alpha);
    REQUIRE((*store)->save_note_embedding(testing::trace(), *alpha, "m", {1.0F, 0.0F}).result());
    const auto beta = (*store)->save_note(testing::trace(), 7, "beta").result();
    REQUIRE(beta);
    REQUIRE((*store)->save_note_embedding(testing::trace(), *beta, "m", {0.0F, 1.0F}).result());
    const auto gamma = (*store)->save_note(testing::trace(), 7, "gamma").result();
    REQUIRE(gamma);
    REQUIRE((*store)->save_note_embedding(testing::trace(), *gamma, "other", {1.0F, 0.0F}).result());
    const auto delta = (*store)->save_note(testing::trace(), 7, "delta").result();
    REQUIRE(delta);
    REQUIRE((*store)->save_note_embedding(testing::trace(), *delta, "m", {1.0F, 0.0F, 0.0F}).result());
    const auto epsilon = (*store)->save_note(testing::trace(), 7, "epsilon").result();
    REQUIRE(epsilon);

    sqlite3* raw = testing::open_raw(scratch.path());
    testing::exec_raw(raw, "PRAGMA foreign_keys=ON");
    testing::exec_raw(raw, fmt::format("INSERT INTO note_embeddings (note_id, model, dimension, vector, created_at) "
                                       "VALUES ({}, 'm', 2, X'000000000000000000000000', '2026-01-01T00:00:00Z')",
                                       *epsilon)
                               .c_str());
    sqlite3_close(raw);

    SECTION("the two comparable notes come back best score first") {
        auto hits = (*store)->similar_notes(testing::trace(), 7, "m", {1.0F, 0.0F}, 8).result();
        REQUIRE(hits);
        REQUIRE(hits->size() == 2);
        CHECK(hits->at(0).note.text == "alpha");
        CHECK(hits->at(1).note.text == "beta");
    }

    SECTION("the limit truncates the best hits") {
        auto hits = (*store)->similar_notes(testing::trace(), 7, "m", {1.0F, 0.0F}, 1).result();
        REQUIRE(hits);
        REQUIRE(hits->size() == 1);
        CHECK(hits->front().note.text == "alpha");
    }

    SECTION("another chat's note is never ranked") {
        const auto other = (*store)->save_note(testing::trace(), 8, "the other chat").result();
        REQUIRE(other);
        REQUIRE((*store)->save_note_embedding(testing::trace(), *other, "m", {1.0F, 0.0F}).result());
        auto here = (*store)->similar_notes(testing::trace(), 7, "m", {1.0F, 0.0F}, 8).result();
        REQUIRE(here);
        for (const auto& hit : *here) {
            CHECK(hit.note.text != "the other chat");
        }
        auto there = (*store)->similar_notes(testing::trace(), 8, "m", {1.0F, 0.0F}, 8).result();
        REQUIRE(there);
        REQUIRE(there->size() == 1);
        CHECK(there->front().note.text == "the other chat");
    }

    SECTION("an empty query or a zero limit answers none") {
        auto no_query = (*store)->similar_notes(testing::trace(), 7, "m", {}, 8).result();
        REQUIRE(no_query);
        CHECK(no_query->empty());
        auto no_limit = (*store)->similar_notes(testing::trace(), 7, "m", {1.0F, 0.0F}, 0).result();
        REQUIRE(no_limit);
        CHECK(no_limit->empty());
    }
}

/* A note is not a message: deleting it is not a store call, but the schema keeps the vector honest — the foreign key
   removes the embedding with the row. */
TEST_CASE("storage: deleting a note cascades its vector", "[storage][notes]") {
    ScratchStore scratch{"cascade"};
    auto store = storage::create_memory_store(scratch.path(), std::make_shared<testing::RecordingTelemetry>());
    REQUIRE(store);

    const auto keep = (*store)->save_note(testing::trace(), 7, "keep").result();
    REQUIRE(keep);
    REQUIRE((*store)->save_note_embedding(testing::trace(), *keep, "m", {1.0F, 0.0F}).result());
    const auto drop = (*store)->save_note(testing::trace(), 7, "drop").result();
    REQUIRE(drop);
    REQUIRE((*store)->save_note_embedding(testing::trace(), *drop, "m", {0.0F, 1.0F}).result());

    sqlite3* raw = testing::open_raw(scratch.path());
    testing::exec_raw(raw, "PRAGMA foreign_keys=ON");
    testing::exec_raw(raw, fmt::format("DELETE FROM notes WHERE id = {}", *drop).c_str());

    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(raw, "SELECT count(*) FROM note_embeddings", -1, &stmt, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    CHECK(sqlite3_column_int(stmt, 0) == 1);
    sqlite3_finalize(stmt);

    auto hits = (*store)->similar_notes(testing::trace(), 7, "m", {1.0F, 0.0F}, 8).result();
    REQUIRE(hits);
    REQUIRE(hits->size() == 1);
    CHECK(hits->front().note.text == "keep");
    sqlite3_close(raw);
}
