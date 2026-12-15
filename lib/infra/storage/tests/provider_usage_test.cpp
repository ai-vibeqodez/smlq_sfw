/** @file provider_usage_test.cpp The provider caps' durable counters: migration, one atomic add and the day key */

#include "migrator.hpp"
#include "storage/memory_store_factory.hpp"
#include "testing.hpp"

#include "core/trace_id.hpp"

#include <catch2/catch_test_macros.hpp>

#include <sqlite3.h>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;

namespace {

/* A scratch database that removes itself: one directory per case under TMPDIR. */
class ScratchDatabase {
public:
    explicit ScratchDatabase(std::string name)
        : root_(std::filesystem::temp_directory_path() / ("smlq_provider_usage_" + std::move(name))) {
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

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(7);
}

bool table_exists(sqlite3* db, const char* name) {
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", -1, &stmt, nullptr) ==
            SQLITE_OK);
    REQUIRE(sqlite3_bind_text(stmt, 1, name, -1, SQLITE_TRANSIENT) == SQLITE_OK);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

sqlite3* open_raw(const std::string& path) {
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    return db;
}

} // namespace

TEST_CASE("storage: provider_usage is the next migration and its down drops the table", "[storage][provider]") {
    ScratchDatabase scratch{"migration"};
    sqlite3* raw = open_raw(scratch.path());
    REQUIRE(storage::migrate(raw));
    REQUIRE(storage::schema_version() == 17);
    REQUIRE(table_exists(raw, "provider_usage"));
    REQUIRE(storage::rollback_to(raw, 15));
    CHECK_FALSE(table_exists(raw, "provider_usage"));
    REQUIRE(storage::migrate(raw));
    CHECK(table_exists(raw, "provider_usage"));
    sqlite3_close(raw);
}

TEST_CASE("storage: provider usage adds atomically and is read back by provider and day", "[storage][provider]") {
    ScratchDatabase scratch{"accumulate"};
    auto telemetry = std::make_shared<storage::testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    auto empty = (*store)->provider_usage(trace(), "cloud-a", "2025-12-09").result();
    REQUIRE(empty);
    CHECK_FALSE(empty->has_value());

    /* Two successful calls on the same day add, rather than replacing each other. */
    REQUIRE(
        (*store)->add_provider_usage(trace(), "cloud-a", "2025-12-09", core::ProviderUsage{10, 20, 30, 40}).result());
    REQUIRE((*store)->add_provider_usage(trace(), "cloud-a", "2025-12-09", core::ProviderUsage{1, 2, 3, 4}).result());
    auto summed = (*store)->provider_usage(trace(), "cloud-a", "2025-12-09").result();
    REQUIRE(summed);
    REQUIRE(summed->has_value());
    const auto totals = summed->value_or(core::ProviderUsage{});
    CHECK(totals.prompt_tokens == 11);
    CHECK(totals.completion_tokens == 22);
    CHECK(totals.embedding_tokens == 33);
    CHECK(totals.cost_micros == 44);

    /* The two key columns are the row's identity: another day and another provider are separate counters. */
    REQUIRE((*store)->add_provider_usage(trace(), "cloud-a", "2025-12-10", core::ProviderUsage{100, 0, 0, 0}).result());
    REQUIRE((*store)->add_provider_usage(trace(), "cloud-b", "2025-12-09", core::ProviderUsage{0, 0, 7, 0}).result());
    auto other_day = (*store)->provider_usage(trace(), "cloud-a", "2025-12-10").result();
    REQUIRE(other_day);
    REQUIRE(other_day->has_value());
    const auto day_totals = other_day->value_or(core::ProviderUsage{});
    CHECK(day_totals.prompt_tokens == 100);
    auto other_provider = (*store)->provider_usage(trace(), "cloud-b", "2025-12-09").result();
    REQUIRE(other_provider);
    REQUIRE(other_provider->has_value());
    const auto provider_totals = other_provider->value_or(core::ProviderUsage{});
    CHECK(provider_totals.embedding_tokens == 7);
    CHECK(provider_totals.prompt_tokens == 0);
}

TEST_CASE("storage: provider usage survives a restart", "[storage][provider]") {
    ScratchDatabase scratch{"restart"};
    auto telemetry = std::make_shared<storage::testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);
    REQUIRE((*store)->add_provider_usage(trace(), "cloud-a", "2025-12-09", core::ProviderUsage{5, 6, 0, 7}).result());
    store->reset();

    /* A second connection on the same file reads the same counter; a process restart resets nothing. */
    auto reopened = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(reopened);
    auto read = (*reopened)->provider_usage(trace(), "cloud-a", "2025-12-09").result();
    REQUIRE(read);
    REQUIRE(read->has_value());
    const auto reopened_totals = read->value_or(core::ProviderUsage{});
    CHECK(reopened_totals.prompt_tokens == 5);
    CHECK(reopened_totals.completion_tokens == 6);
    CHECK(reopened_totals.cost_micros == 7);
}
