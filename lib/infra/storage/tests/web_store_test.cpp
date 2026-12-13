/** @file web_store_test.cpp the web half of the store: its two migrations, the insert that is its own dedup lookup —
    the window, the unchanged excerpt, the canonical address as the identity — the newest-first read, and the chunks
    with their vectors: stored in order, ranked by cosine over the newest 2,000, gone with their document */

#include "storage/memory_store_factory.hpp"

#include "migrator.hpp"
#include "testing.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include <sqlite3.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;
namespace testing = aw::smlq_sfw::infra::storage::testing;

namespace {

/* One case's database in its own directory under TMPDIR, removed when the case ends. */
class ScratchStore {
public:
    explicit ScratchStore(std::string name)
        : root_(std::filesystem::temp_directory_path() / ("smlq_web_" + std::move(name))) {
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

/* What a `SELECT count(*)` answers, for the rows a case reads behind the store's back. */
int count(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    const int rows = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return rows;
}

constexpr std::int64_t kT0 = 1'700'000'000;
constexpr auto kWindow = std::chrono::minutes{60};

/* One document of the canonical address `path` under example.com, fetched at `offset` after kT0; the poll's cutoff
   for a document fetched then is the same instant less the window. */
core::web::ContentDocument document(std::string path, std::string excerpt, std::int64_t offset,
                                    std::string source = "https://example.com/feed") {
    core::web::ContentDocument doc;
    doc.title = "T";
    doc.source_url = std::move(source);
    doc.canonical_url = "https://example.com/" + std::move(path);
    doc.excerpt = std::move(excerpt);
    doc.fetched_at = testing::at(kT0 + offset);
    return doc;
}

core::Timestamp cutoff_for(std::int64_t offset) {
    return testing::at(kT0 + offset) - kWindow;
}

/* The row id a successful save answered, or 0: the guard is here so the access is a checked one wherever it is
   read. */
std::int64_t row_of(const std::expected<std::optional<std::int64_t>, core::Error>& saved) {
    if (saved.has_value() && saved->has_value()) return **saved;
    return 0;
}

std::vector<std::string> excerpts(const std::vector<core::web::ContentDocument>& rows) {
    std::vector<std::string> result;
    result.reserve(rows.size());
    for (const auto& row : rows) {
        result.push_back(row.excerpt);
    }
    return result;
}

} // namespace

/* The documents are their own step: the table arrives with version 12 and the `down` drops it. */
TEST_CASE("storage: web_documents is a migration of its own and the down undoes it", "[storage][web]") {
    ScratchStore scratch{"migration"};
    sqlite3* raw = testing::open_raw(scratch.path());
    REQUIRE(storage::migrate(raw));
    REQUIRE(table_exists(raw, "web_documents"));

    REQUIRE(storage::rollback_to(raw, 11));
    CHECK(!table_exists(raw, "web_documents"));

    REQUIRE(storage::migrate(raw));
    CHECK(table_exists(raw, "web_documents"));
    sqlite3_close(raw);
}

/* The chunks are the next step: version 13 brings the two tables, and the `down` drops both and leaves the
   documents' table to the step before it. */
TEST_CASE("storage: web_chunks and web_chunk_embeddings are a migration of their own and the down undoes it",
          "[storage][web]") {
    ScratchStore scratch{"chunks_migration"};
    sqlite3* raw = testing::open_raw(scratch.path());
    REQUIRE(storage::migrate(raw));
    REQUIRE(table_exists(raw, "web_chunks"));
    REQUIRE(table_exists(raw, "web_chunk_embeddings"));

    REQUIRE(storage::rollback_to(raw, 12));
    CHECK(!table_exists(raw, "web_chunks"));
    CHECK(!table_exists(raw, "web_chunk_embeddings"));
    CHECK(table_exists(raw, "web_documents"));

    REQUIRE(storage::migrate(raw));
    CHECK(table_exists(raw, "web_chunks"));
    sqlite3_close(raw);
}

/* The identity is a hash of the canonical address, and the lookup is inside the insert: a row of that address fetched
   at or after the cutoff is the window, a row of that address with the same excerpt is the same document whatever its
   age, and either one refuses the write. The source address is provenance, not identity. */
TEST_CASE("storage: a document is stored once per address, window and excerpt", "[storage][web]") {
    ScratchStore scratch{"dedup"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    /* Stores, and answers the row it kept or empty for a refusal by the dedup rule — never an error. */
    auto stored = [&store](core::web::ContentDocument doc, std::int64_t at) {
        auto kept = (*store)->save_web_document(testing::trace(), std::move(doc), cutoff_for(at)).result();
        REQUIRE(kept.has_value());
        return *kept;
    };

    CHECK(stored(document("a", "alpha", 0), 0) == 1);
    CHECK(telemetry->saves_ok.load() == 1);
    /* Inside the window: nothing is written, and the answer says so with an empty id. */
    CHECK_FALSE(stored(document("a", "alpha", 900), 900).has_value());
    /* Outside the window, an unchanged excerpt is still the same document. */
    CHECK(!stored(document("a", "alpha", 7'200), 7'200));
    /* Outside the window, a changed excerpt is a new document. */
    CHECK(stored(document("a", "beta", 18'000), 18'000));
    /* The first version again, every row of the address outside the window: the store already holds that text. */
    CHECK(!stored(document("a", "alpha", 36'000), 36'000));
    /* Another address with the same text is another document. */
    CHECK(stored(document("b", "alpha", 36'000), 36'000));
    /* The same canonical address through another feed is the same document, inside the window of its last row. */
    CHECK(!stored(document("a", "beta", 18'300, "https://other.example.org/rss"), 18'300));
    /* Seven calls, all answered: a repeat the rule refused is a successful call that wrote nothing. */
    CHECK(telemetry->saves_ok.load() == 7);

    auto recent = (*store)->recent_web_documents(testing::trace(), 10).result();
    REQUIRE(recent);
    REQUIRE(recent->size() == 3);
    CHECK(excerpts(*recent) == std::vector<std::string>{"alpha", "beta", "alpha"});
    for (const auto& row : *recent) {
        CHECK(row.canonical_url.empty());
    }
    CHECK(recent->at(0).source_url == "https://example.com/feed");
    CHECK(recent->at(1).fetched_at == testing::at(kT0 + 18'000));
    CHECK(recent->at(2).title == "T");

    auto two = (*store)->recent_web_documents(testing::trace(), 2).result();
    REQUIRE(two);
    CHECK(two->size() == 2);
    auto none = (*store)->recent_web_documents(testing::trace(), 0).result();
    REQUIRE(none);
    CHECK(none->empty());
    CHECK(telemetry->reads_ok.load() == 3);
}

/* A document's chunks are stored in order under its row and answer their ids; a search before any vector is a
   successful empty answer; the vectors follow one call each; the search ranks by cosine and skips what it cannot
   compare — another model, another dimension, a BLOB of the wrong length — and a deleted document takes its chunks
   and their vectors with it. */
TEST_CASE("storage: chunks are stored in order, ranked by cosine and go with their document", "[storage][web]") {
    ScratchStore scratch{"chunks"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);
    const auto trace = testing::trace();
    auto saved = (*store)->save_web_document(trace, document("a", "alpha", 0), cutoff_for(0)).result();
    REQUIRE(saved);
    REQUIRE(saved->has_value());
    const auto document_id = row_of(saved);

    const std::vector<std::string> texts{"one", "two", "three"};
    auto ids = (*store)->save_web_chunks(trace, document_id, texts).result();
    REQUIRE(ids);
    CHECK(*ids == std::vector<std::int64_t>{1, 2, 3});
    CHECK(telemetry->saves_ok.load() == 2);

    /* Nothing embedded yet: a successful search that answers nothing, and an empty query or limit that asks nothing. */
    const std::vector<float> query{1.0F, 0.0F};
    auto none = (*store)->search_web_chunks(trace, "m", query, core::kWebChunkHits).result();
    REQUIRE(none);
    CHECK(none->empty());
    CHECK((*store)->search_web_chunks(trace, "m", {}, 8).result().value().empty());
    CHECK((*store)->search_web_chunks(trace, "m", query, 0).result().value().empty());

    /* Three vectors of the query's model, one of another model and one of another dimension: orthogonal, diagonal
       and parallel to the query, so the order is the cosine's. */
    const std::vector<std::vector<float>> vectors{{0.0F, 1.0F}, {1.0F, 1.0F}, {1.0F, 0.0F}};
    for (std::size_t index = 0; index < ids->size(); ++index) {
        REQUIRE((*store)->save_web_chunk_embedding(trace, ids->at(index), "m", vectors.at(index)).result().has_value());
    }
    REQUIRE((*store)->save_web_document(trace, document("b", "beta", 60), cutoff_for(60)).result().value().has_value());
    auto other = (*store)->save_web_chunks(trace, 2, std::vector<std::string>{"other model"}).result().value();
    REQUIRE((*store)->save_web_chunk_embedding(trace, other.at(0), "other", {1.0F, 0.0F}).result().has_value());
    other = (*store)->save_web_chunks(trace, 2, std::vector<std::string>{"other dimension"}).result().value();
    REQUIRE((*store)->save_web_chunk_embedding(trace, other.at(0), "m", {1.0F, 0.0F, 0.0F}).result().has_value());
    /* A BLOB this store did not write: two bytes for a dimension of two. */
    other = (*store)->save_web_chunks(trace, 2, std::vector<std::string>{"bad blob"}).result().value();
    REQUIRE((*store)->save_web_chunk_embedding(trace, other.at(0), "m", query).result().has_value());
    {
        sqlite3* raw = testing::open_raw(scratch.path());
        testing::exec_raw(
            raw,
            fmt::format("UPDATE web_chunk_embeddings SET vector = X'0102' WHERE chunk_id = {}", other.at(0)).c_str());
        sqlite3_close(raw);
    }

    auto hits = (*store)->search_web_chunks(trace, "m", query, core::kWebChunkHits).result();
    REQUIRE(hits);
    REQUIRE(hits->size() == 3);
    CHECK(hits->at(0).text == "three");
    CHECK(hits->at(0).score == Catch::Approx(1.0F));
    CHECK(hits->at(0).source_url == "https://example.com/feed");
    CHECK(hits->at(0).title == "T");
    CHECK(hits->at(1).text == "two");
    CHECK(hits->at(1).score == Catch::Approx(0.7071F).margin(0.001F));
    CHECK(hits->at(2).text == "one");
    auto two = (*store)->search_web_chunks(trace, "m", query, 2).result();
    REQUIRE(two);
    CHECK(two->size() == 2);
    auto wrong_model = (*store)->search_web_chunks(trace, "nomodel", query, 8).result();
    REQUIRE(wrong_model);
    CHECK(wrong_model->empty());

    /* The cascade: the document's row takes its chunks and their vectors; the other document's stay. */
    {
        sqlite3* raw = testing::open_raw(scratch.path());
        testing::exec_raw(raw, "PRAGMA foreign_keys=ON");
        CHECK(count(raw, "SELECT count(*) FROM web_chunks") == 6);
        CHECK(count(raw, "SELECT count(*) FROM web_chunk_embeddings") == 6);
        testing::exec_raw(raw, fmt::format("DELETE FROM web_documents WHERE id = {}", document_id).c_str());
        CHECK(count(raw, "SELECT count(*) FROM web_chunks") == 3);
        CHECK(count(raw, "SELECT count(*) FROM web_chunk_embeddings") == 3);
        sqlite3_close(raw);
    }
}

/* The candidate window: the search ranks the newest kWebSearchCandidates embedded chunks and no more, so the three
   oldest — perfect matches, placed on purpose — are outside it whatever they score. */
TEST_CASE("storage: the chunk search ranks the newest 2,000 embedded chunks only", "[storage][web]") {
    ScratchStore scratch{"window"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);
    const auto trace = testing::trace();
    auto saved = (*store)->save_web_document(trace, document("a", "long", 0), cutoff_for(0)).result();
    REQUIRE(saved);
    REQUIRE(saved->has_value());
    const auto total = core::kWebSearchCandidates + 3;
    std::vector<std::string> texts;
    texts.reserve(total);
    for (std::size_t index = 0; index < total; ++index)
        texts.push_back(fmt::format("chunk {}", index));
    auto ids = (*store)->save_web_chunks(trace, row_of(saved), texts).result();
    REQUIRE(ids);
    REQUIRE(ids->size() == total);
    for (const auto id : *ids) {
        const std::vector<float> vector{1.0F, 1.0F};
        REQUIRE((*store)->save_web_chunk_embedding(trace, id, "m", vector).result().has_value());
    }
    /* The three oldest are parallel to the query; everything newer is a diagonal. */
    for (std::size_t index = 0; index < 3; ++index) {
        REQUIRE((*store)->save_web_chunk_embedding(trace, ids->at(index), "m", {1.0F, 0.0F}).result().has_value());
    }

    auto hits = (*store)->search_web_chunks(trace, "m", {1.0F, 0.0F}, core::kWebChunkHits).result();
    REQUIRE(hits);
    REQUIRE(hits->size() == core::kWebChunkHits);
    for (const auto& hit : *hits) {
        CHECK(hit.score == Catch::Approx(0.7071F).margin(0.001F));
        CHECK(hit.text != "chunk 0");
        CHECK(hit.text != "chunk 1");
        CHECK(hit.text != "chunk 2");
    }
}
