/** @file audit_store_test.cpp The management audit half of the store: the claim and its one row, the confirmation's
    expiry and its single consumption, and the row's own redaction */

#include "storage/audit_store.hpp"

#include "testing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;
namespace testing = aw::smlq_sfw::infra::storage::testing;

namespace {

/* One case's database in its own directory under TMPDIR, removed when the case ends: the factory restricts the
   parent to its owner, so it is never the shared /tmp. */
class ScratchStore {
public:
    explicit ScratchStore(std::string name)
        : root_(std::filesystem::temp_directory_path() / ("smlq_audit_" + std::move(name))) {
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

/* One operation's claim: a destructive contact removal, the confirmation nonce consumed, pending until its outcome
   is written. */
core::AuditRecord draft(std::string key, core::ManagementOp op = core::ManagementOp::delete_contacts) {
    return core::AuditRecord{.trace_id = testing::trace(),
                             .actor = 42,
                             .op = op,
                             .target = {.kind = core::ManagementTarget::Kind::user, .id = 555},
                             .idempotency_key = std::move(key),
                             .confirmation_id = "0123456789abcdef",
                             .status = core::AuditStatus::pending,
                             .code = {},
                             .at = testing::at(1765000000)};
}

/* The one step `confirmation()` opens a nonce for: the target every consume in these cases names. */
[[nodiscard]] core::ManagementTarget remove_target() {
    return core::ManagementTarget{.kind = core::ManagementTarget::Kind::user, .id = 555};
}

/* One open confirmation, its expiry the fixed 300 s after the instant it was opened. */
core::PendingConfirmation confirmation(std::string nonce, std::int64_t created_at) {
    return core::PendingConfirmation{.nonce = std::move(nonce),
                                     .trace_id = testing::trace(),
                                     .actor = 42,
                                     .op = core::ManagementOp::delete_contacts,
                                     .target = {.kind = core::ManagementTarget::Kind::user, .id = 555},
                                     .expires_at = testing::at(created_at + 300),
                                     .created_at = testing::at(created_at),
                                     .chat_id = 0,
                                     .idempotency_key = "cmd:1"};
}

/* The table's rows in `order`, read through a second connection: the store's own statements are the code under test,
   and a case's count must not go through them. */
std::vector<std::string> column_names(sqlite3* db, const char* table) {
    std::vector<std::string> names;
    sqlite3_stmt* stmt = nullptr;
    const std::string pragma = std::string{"PRAGMA table_info("} + table + ")";
    REQUIRE(sqlite3_prepare_v2(db, pragma.c_str(), -1, &stmt, nullptr) == SQLITE_OK);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) — SQLite hands back the UTF-8 bytes as unsigned char
        names.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
    }
    sqlite3_finalize(stmt);
    return names;
}

std::int64_t row_count(sqlite3* db, const char* table) {
    sqlite3_stmt* stmt = nullptr;
    const std::string query = std::string{"SELECT count(*) FROM "} + table;
    REQUIRE(sqlite3_prepare_v2(db, query.c_str(), -1, &stmt, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    const auto count = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return count;
}

} // namespace

/* One operation is one row: the claim creates it, the finish writes its outcome into the same row, and a retry of the
   key answers the row instead of creating a second or running again. */
TEST_CASE("storage: a management operation is claimed once and its outcome written in place", "[storage]") {
    ScratchStore scratch{"claim"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_audit_store(scratch.path(), telemetry);
    REQUIRE(store);

    auto claimed = (*store)->claim(draft("cmd:1")).result();
    REQUIRE(claimed);
    REQUIRE_FALSE(claimed->has_value());

    auto waiting = (*store)->find(testing::trace(), "cmd:1").result();
    REQUIRE(waiting);
    REQUIRE(waiting->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — both REQUIREs above are the check; Catch2's macro is opaque
    const auto& claim = waiting->value();
    REQUIRE(claim.status == core::AuditStatus::pending);
    REQUIRE(claim.op == core::ManagementOp::delete_contacts);
    REQUIRE(claim.actor == 42);
    REQUIRE(claim.target.kind == core::ManagementTarget::Kind::user);
    REQUIRE(claim.target.id == 555);
    REQUIRE(claim.confirmation_id == "0123456789abcdef");
    REQUIRE(claim.at == testing::at(1765000000));

    REQUIRE((*store)->finish(testing::trace(), "cmd:1", core::AuditStatus::applied, "").result());
    auto recorded = (*store)->find(testing::trace(), "cmd:1").result();
    REQUIRE(recorded);
    REQUIRE(recorded->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — both REQUIREs above are the check; Catch2's macro is opaque
    const auto& applied = recorded->value();
    REQUIRE(applied.status == core::AuditStatus::applied);
    REQUIRE(applied.code.empty());

    /* The retry claims nothing and is answered with the recorded row: a second call for the same key never runs. */
    auto replayed = (*store)->claim(draft("cmd:1")).result();
    REQUIRE(replayed);
    REQUIRE(replayed->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — both REQUIREs above are the check; Catch2's macro is opaque
    REQUIRE(replayed->value().status == core::AuditStatus::applied);

    sqlite3* raw = testing::open_raw(scratch.path());
    REQUIRE(row_count(raw, "management_audit") == 1);
    sqlite3_close(raw);
}

/* Every operation a phase ships reads back as itself: the store's names are core's own list, so a row of an operation
   the enum has but the store's table forgot would be unreadable — and a retried key of it could not answer from its
   record at all. */
TEST_CASE("storage: a row of every operation reads back as that operation", "[storage]") {
    ScratchStore scratch{"operations"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_audit_store(scratch.path(), telemetry);
    REQUIRE(store);

    std::size_t index = 0;
    for (const auto op : core::kManagementOps) {
        const auto key = "cmd:" + std::to_string(index++);
        auto claimed = (*store)->claim(draft(key, op)).result();
        REQUIRE(claimed);
        REQUIRE_FALSE(claimed->has_value());
    }
    index = 0;
    for (const auto op : core::kManagementOps) {
        auto found = (*store)->find(testing::trace(), "cmd:" + std::to_string(index++)).result();
        REQUIRE(found);
        REQUIRE(found->has_value());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the two REQUIREs above are the check; Catch2's macro is opaque
        REQUIRE(found->value().op == op);
    }
}

/* A confirmation is open only inside its 300 s and only for the step it was opened for: the row is deleted by the call
   that consumes it, a second call is refused, another target or operation is refused, an expired nonce is refused, and
   the next confirmation opened sweeps the expired row away. */
TEST_CASE("storage: a confirmation is open until its expiry, for its own step, and consumed once", "[storage]") {
    ScratchStore scratch{"confirmation"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_audit_store(scratch.path(), telemetry);
    REQUIRE(store);

    auto first = (*store)->open(confirmation("aaaaaaaaaaaaaaa1", 1765000000)).result();
    REQUIRE(first);
    /* A sweep with nothing stale answers zero: the ordinary opening's count. */
    REQUIRE(*first == 0);
    /* A nonce confirms the step it was opened for: the same nonce with another target, or for another operation, is
       refused and leaves the row open for the call it does describe. */
    auto foreign = (*store)
                       ->consume(testing::trace(), "aaaaaaaaaaaaaaa1", 42, 0, core::ManagementOp::delete_contacts,
                                 core::ManagementTarget{.kind = core::ManagementTarget::Kind::user, .id = 999},
                                 testing::at(1765000001))
                       .result();
    REQUIRE(foreign);
    REQUIRE_FALSE(*foreign);
    auto wrong_op = (*store)
                        ->consume(testing::trace(), "aaaaaaaaaaaaaaa1", 42, 0, core::ManagementOp::block,
                                  remove_target(), testing::at(1765000001))
                        .result();
    REQUIRE(wrong_op);
    REQUIRE_FALSE(*wrong_op);

    auto consumed = (*store)
                        ->consume(testing::trace(), "aaaaaaaaaaaaaaa1", 42, 0, core::ManagementOp::delete_contacts,
                                  remove_target(), testing::at(1765000001))
                        .result();
    REQUIRE(consumed);
    REQUIRE(*consumed);
    auto again = (*store)
                     ->consume(testing::trace(), "aaaaaaaaaaaaaaa1", 42, 0, core::ManagementOp::delete_contacts,
                               remove_target(), testing::at(1765000002))
                     .result();
    REQUIRE(again);
    REQUIRE_FALSE(*again);

    /* The last second inside the window is usable and the expiry instant itself is not; the expired row stays until a
       later opening sweeps it, and the sweep compares the fixed-width text the row holds. */
    REQUIRE((*store)->open(confirmation("aaaaaaaaaaaaaaa2", 1765000000)).result());
    auto inside = (*store)
                      ->consume(testing::trace(), "aaaaaaaaaaaaaaa2", 42, 0, core::ManagementOp::delete_contacts,
                                remove_target(), testing::at(1765000299))
                      .result();
    REQUIRE(inside);
    REQUIRE(*inside);
    REQUIRE((*store)->open(confirmation("aaaaaaaaaaaaaaa3", 1765000000)).result());
    auto outside = (*store)
                       ->consume(testing::trace(), "aaaaaaaaaaaaaaa3", 42, 0, core::ManagementOp::delete_contacts,
                                 remove_target(), testing::at(1765000300))
                       .result();
    REQUIRE(outside);
    REQUIRE_FALSE(*outside);

    /* The sweep's answer is what it removed: the nonce nobody repeated is the one counted, and it is gone. */
    auto swept = (*store)->open(confirmation("aaaaaaaaaaaaaaa4", 1765000300)).result();
    REQUIRE(swept);
    REQUIRE(*swept == 1);
    sqlite3* raw = testing::open_raw(scratch.path());
    REQUIRE(row_count(raw, "pending_confirmations") == 1);
    sqlite3_close(raw);
    auto never = (*store)
                     ->consume(testing::trace(), "aaaaaaaaaaaaaaa9", 42, 0, core::ManagementOp::delete_contacts,
                               remove_target(), testing::at(1765000302))
                     .result();
    REQUIRE(never);
    REQUIRE_FALSE(*never);
}

/* The redaction is the schema: an audit row's columns are the operation, the ids, the confirmation and the bounded
   codes, so a phone number or a message's text has nowhere to be written. A phase that adds a free-text column fails
   this case and adds its redaction in the same commit (RULE-ACCESS-08). */
TEST_CASE("storage: an audit row has no column a phone number or a message text could reach", "[storage]") {
    ScratchStore scratch{"columns"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_audit_store(scratch.path(), telemetry);
    REQUIRE(store);

    sqlite3* raw = testing::open_raw(scratch.path());
    const std::vector<std::string> expected{"id",          "trace_id",  "actor_user_id",   "operation",
                                            "target_type", "target_id", "confirmation_id", "idempotency_key",
                                            "status",      "code",      "created_at"};
    REQUIRE(column_names(raw, "management_audit") == expected);
    const std::vector<std::string> pending{"nonce",     "trace_id",   "actor_user_id", "operation", "target_type",
                                           "target_id", "expires_at", "created_at",    "chat_id",   "idempotency_key"};
    REQUIRE(column_names(raw, "pending_confirmations") == pending);
    sqlite3_close(raw);
}

/* A timestamp this build did not write — a row edited outside the store — is one schema error, never a quiet row with
   a zero instant. */
TEST_CASE("storage: a row this build did not write is one schema error", "[storage]") {
    ScratchStore scratch{"unreadable"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_audit_store(scratch.path(), telemetry);
    REQUIRE(store);

    sqlite3* raw = testing::open_raw(scratch.path());
    testing::exec_raw(raw,
                      "INSERT INTO management_audit (trace_id, actor_user_id, operation, target_type, target_id, "
                      "confirmation_id, idempotency_key, status, code, created_at) VALUES "
                      "('0000000000000001', 7, 'add_contact', 'user', 9, '', 'cmd:9', 'pending', '', 'yesterday')");
    sqlite3_close(raw);

    auto found = (*store)->find(testing::trace(), "cmd:9").result();
    REQUIRE_FALSE(found);
    REQUIRE(found.error().code == core::ErrorCode::memory_schema_error);
}

/* The pending row binds the asking chat and the call's own key: another chat or owner neither reads nor consumes it,
   the lookup answers it that way, and cancellation removes it without running anything. */
TEST_CASE("storage: a pending confirmation is bound to its chat and key, and cancellable", "[storage]") {
    ScratchStore scratch{"pending_chat"};
    auto telemetry = std::make_shared<testing::RecordingTelemetry>();
    auto store = storage::create_audit_store(scratch.path(), telemetry);
    REQUIRE(store);

    constexpr core::ChatId chat = 500;
    constexpr core::ChatId other_chat = 501;
    core::PendingConfirmation row;
    row.nonce = "aaaaaaaaaaaaaaa1";
    row.trace_id = testing::trace();
    row.actor = 42;
    row.op = core::ManagementOp::delete_contacts;
    row.target = remove_target();
    row.expires_at = testing::at(1765000300);
    row.created_at = testing::at(1765000000);
    row.chat_id = chat;
    row.idempotency_key = "cmd:proposal";
    auto opened = (*store)->open(row).result();
    REQUIRE(opened);

    auto found = (*store)->pending(testing::trace(), 42, chat).result();
    REQUIRE(found);
    REQUIRE(found->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto& pending_row = found->value();
    REQUIRE(pending_row.chat_id == chat);
    REQUIRE(pending_row.idempotency_key == "cmd:proposal");
    const auto other = (*store)->pending(testing::trace(), 42, other_chat).result();
    REQUIRE(other);
    REQUIRE_FALSE(other->has_value());
    const auto stranger = (*store)->pending(testing::trace(), 7, chat).result();
    REQUIRE(stranger);
    REQUIRE_FALSE(stranger->has_value());

    /* The stored step is checked against the owner and chat it was issued for. */
    const auto wrong_actor = (*store)
                                 ->consume(testing::trace(), row.nonce, 7, chat, core::ManagementOp::delete_contacts,
                                           remove_target(), testing::at(1765000001))
                                 .result();
    REQUIRE(wrong_actor);
    REQUIRE_FALSE(*wrong_actor);
    const auto wrong_chat = (*store)
                                ->consume(testing::trace(), row.nonce, 42, other_chat,
                                          core::ManagementOp::delete_contacts, remove_target(), testing::at(1765000001))
                                .result();
    REQUIRE(wrong_chat);
    REQUIRE_FALSE(*wrong_chat);
    const auto consumed = (*store)
                              ->consume(testing::trace(), row.nonce, 42, chat, core::ManagementOp::delete_contacts,
                                        remove_target(), testing::at(1765000001))
                              .result();
    REQUIRE(consumed);
    REQUIRE(*consumed);

    /* Cancellation is the owner's one removal and leaves no row behind; another chat cancels nothing. */
    row.nonce = "aaaaaaaaaaaaaaa2";
    REQUIRE((*store)->open(row).result());
    const auto wrong_cancel = (*store)->cancel(testing::trace(), 42, other_chat).result();
    REQUIRE(wrong_cancel);
    REQUIRE_FALSE(*wrong_cancel);
    const auto cancelled = (*store)->cancel(testing::trace(), 42, chat).result();
    REQUIRE(cancelled);
    REQUIRE(*cancelled);
    const auto gone = (*store)->pending(testing::trace(), 42, chat).result();
    REQUIRE(gone);
    REQUIRE_FALSE(gone->has_value());
}
