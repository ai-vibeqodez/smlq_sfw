/** @file backup_test.cpp the integrity check a backup must pass, and the copy of a live database VACUUM INTO makes */

#include "storage/backup.hpp"
#include "storage/memory_store_factory.hpp"

#include "core/trace_id.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;

namespace {

/* A scratch directory that removes itself: one per case under TMPDIR, so the owner-only directory the store restricts
   is the case's own and never the shared /tmp. */
class ScratchDirectory {
public:
    explicit ScratchDirectory(std::string name)
        : root_(std::filesystem::temp_directory_path() / ("smlq_backup_" + std::move(name))) {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        std::filesystem::create_directories(root_, error);
        REQUIRE(!error);
    }
    ~ScratchDirectory() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }
    ScratchDirectory(const ScratchDirectory&) = delete;
    ScratchDirectory& operator=(const ScratchDirectory&) = delete;

    [[nodiscard]] std::string at(std::string_view name) const { return (root_ / name).string(); }

private:
    std::filesystem::path root_;
};

core::MemoryMessage message(core::MessageId id, std::string text) {
    core::MemoryMessage value;
    value.chat_id = 7;
    value.message_id = id;
    value.sender_user_id = 11;
    value.text = std::move(text);
    value.created_at = core::Timestamp{std::chrono::seconds{1765000000}};
    return value;
}

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* A file that is not a database at all: what a truncated or foreign file looks like to SQLite. */
void write_garbage(const std::string& path) {
    std::ofstream file{path, std::ios::binary};
    REQUIRE(file.good());
    file << "this is not a database";
    REQUIRE(file.good());
}

} // namespace

TEST_CASE("storage: a copy of a live database carries the rows its write-ahead log still holds", "[storage][backup]") {
    ScratchDirectory scratch{"live"};
    const auto source = scratch.at("state.sqlite3");
    const auto destination = scratch.at("state-2025-12-09.sqlite3.part");
    auto telemetry = std::make_shared<core::ITelemetry>();

    /* The store stays open, so its one commit is still in the WAL and not in the database file: a byte copy of the file
       alone would be missing it, which is the reason the copy is SQLite's own. */
    auto opened = storage::create_memory_store(source, telemetry);
    REQUIRE(opened);
    REQUIRE((*opened)->save(trace(), message(1, "привет")).result().has_value());

    REQUIRE(storage::backup_database(source, destination).has_value());
    REQUIRE(std::filesystem::exists(destination));
    REQUIRE(storage::verify_database(destination).has_value());

    /* What a restore opens: the copy stands on its own, through the store, with no source beside it. */
    auto restored = storage::create_memory_store(destination, telemetry);
    REQUIRE(restored);
    auto rows = (*restored)->recent(trace(), 7, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 1);
    REQUIRE(rows->at(0).text == "привет");
}

TEST_CASE("storage: a file SQLite cannot read whole fails its integrity check", "[storage][backup]") {
    ScratchDirectory scratch{"garbage"};
    const auto file = scratch.at("state.sqlite3");
    write_garbage(file);

    const auto checked = storage::verify_database(file);
    REQUIRE_FALSE(checked.has_value());
    REQUIRE(checked.error().code == core::ErrorCode::memory_schema_error);
    /* The checker's own words, so an operator sees what is wrong with the file rather than that a check failed. */
    REQUIRE(checked.error().message.contains(file));
}

TEST_CASE("storage: a copy that cannot be made leaves nothing behind", "[storage][backup]") {
    ScratchDirectory scratch{"failed"};
    const auto destination = scratch.at("state-2025-12-09.sqlite3.part");

    SECTION("a source that is not a database") {
        const auto source = scratch.at("state.sqlite3");
        write_garbage(source);
        const auto copied = storage::backup_database(source, destination);
        REQUIRE_FALSE(copied.has_value());
        REQUIRE(copied.error().code == core::ErrorCode::storage_unavailable);
    }
    SECTION("a source that is not there") {
        const auto copied = storage::backup_database(scratch.at("missing.sqlite3"), destination);
        REQUIRE_FALSE(copied.has_value());
        REQUIRE(copied.error().code == core::ErrorCode::storage_unavailable);
    }
    /* A caller renames what a successful copy leaves; a failed one must not leave a half file for it to rename. */
    REQUIRE_FALSE(std::filesystem::exists(destination));
}
