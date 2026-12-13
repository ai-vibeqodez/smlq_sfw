/** @file web_store_test.cpp the web half of the store: its own migration, the insert that is its own dedup lookup —
    the window, the unchanged excerpt, the canonical address as the identity — and the newest-first read */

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

/* The identity is a hash of the canonical address, and the lookup is inside the insert: a row of that address fetched
   at or after the cutoff is the window, a row of that address with the same excerpt is the same document whatever its
   age, and either one refuses the write. The source address is provenance, not identity. */
TEST_CASE("storage: a document is stored once per address, window and excerpt", "[storage][web]") {
    ScratchStore scratch{"dedup"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    /* Stores, and says whether the store kept it: a refusal by the dedup rule is a `false`, never an error. */
    auto stored = [&store](core::web::ContentDocument doc, std::int64_t at) {
        auto kept = (*store)->save_web_document(testing::trace(), std::move(doc), cutoff_for(at)).result();
        REQUIRE(kept.has_value());
        return *kept;
    };

    CHECK(stored(document("a", "alpha", 0), 0));
    CHECK(telemetry->saves_ok.load() == 1);
    /* Inside the window: nothing is written. */
    CHECK(!stored(document("a", "alpha", 900), 900));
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
