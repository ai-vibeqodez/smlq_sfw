/** @file attitude_store_test.cpp the contact-attitude half of the store: one row per chat, the round trip, and two
    chats never seeing each other's standing */

#include "storage/memory_store_factory.hpp"

#include "testing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;
namespace testing = aw::smlq_sfw::infra::storage::testing;

namespace {

/* One case's database in its own directory under TMPDIR, removed when the case ends: the factory restricts the
   parent to its owner, so it is never the shared /tmp. */
class ScratchStore {
public:
    explicit ScratchStore(std::string name)
        : root_(std::filesystem::temp_directory_path() / ("smlq_attitude_" + std::move(name))) {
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

core::AttitudeRecord attitude(core::ChatId chat_id, double closeness, double trust, std::int64_t updated_at) {
    return core::AttitudeRecord{
        .chat_id = chat_id, .closeness = closeness, .trust = trust, .updated_at = testing::at(updated_at)};
}

} // namespace

/* One row per chat, and a write replaces it: the engine's next step finds the standing the previous one left. */
TEST_CASE("storage: a standing round-trips per chat and a second write replaces it", "[storage]") {
    ScratchStore scratch{"round-trip"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    auto none = (*store)->attitude(testing::trace(), 7).result();
    REQUIRE(none);
    REQUIRE_FALSE(none->has_value());

    REQUIRE((*store)->save_attitude(testing::trace(), attitude(7, 0.15, 0.1, 1765000000)).result());
    auto loaded = (*store)->attitude(testing::trace(), 7).result();
    REQUIRE(loaded);
    REQUIRE(loaded->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — both REQUIREs above are the check; Catch2's macro is opaque
    const auto& row = loaded->value();
    REQUIRE(row.closeness == 0.15);
    REQUIRE(row.trust == 0.1);
    REQUIRE(row.updated_at == testing::at(1765000000));

    REQUIRE((*store)->save_attitude(testing::trace(), attitude(7, 0.3, -0.2, 1765000060)).result());
    auto replaced = (*store)->attitude(testing::trace(), 7).result();
    REQUIRE(replaced);
    REQUIRE(replaced->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — both REQUIREs above are the check; Catch2's macro is opaque
    const auto& moved = replaced->value();
    REQUIRE(moved.closeness == 0.3);
    REQUIRE(moved.trust == -0.2);
    REQUIRE(moved.updated_at == testing::at(1765000060));
}

/* One row per chat is the rule: another chat's write is another row, and a read of one never answers the other. */
TEST_CASE("storage: one chat's standing never moves another's", "[storage]") {
    ScratchStore scratch{"two-chats"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_memory_store(scratch.path(), telemetry);
    REQUIRE(store);

    REQUIRE((*store)->save_attitude(testing::trace(), attitude(7, 0.5, 0.4, 1765000000)).result());
    REQUIRE((*store)->save_attitude(testing::trace(), attitude(8, 0.15, -0.3, 1765000000)).result());

    auto seven = (*store)->attitude(testing::trace(), 7).result();
    auto eight = (*store)->attitude(testing::trace(), 8).result();
    REQUIRE(seven);
    REQUIRE(eight);
    REQUIRE(seven->has_value());
    REQUIRE(eight->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIREs above are the check; Catch2's macro is opaque
    const auto& left = seven->value();
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIREs above are the check; Catch2's macro is opaque
    const auto& right = eight->value();
    REQUIRE(left.closeness == 0.5);
    REQUIRE(left.trust == 0.4);
    REQUIRE(right.closeness == 0.15);
    REQUIRE(right.trust == -0.3);

    /* A second write of one chat leaves the other exactly as it was. */
    REQUIRE((*store)->save_attitude(testing::trace(), attitude(7, 0.65, 0.5, 1765000060)).result());
    auto after = (*store)->attitude(testing::trace(), 8).result();
    REQUIRE(after);
    REQUIRE(after->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — both REQUIREs above are the check; Catch2's macro is opaque
    const auto& unchanged = after->value();
    REQUIRE(unchanged.closeness == 0.15);
    REQUIRE(unchanged.trust == -0.3);
}
