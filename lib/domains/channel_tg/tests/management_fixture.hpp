/** @file management_fixture.hpp The gate tests' shared harness: the fake store, client, telemetry, clock and the
    commands they drive, never public */

/* Hand-written guard: llvm-header-guard derives guards from include/ paths, which a header outside include/ does not
   have. */
#ifndef CHANNEL_TG_TESTS_MANAGEMENT_FIXTURE_HPP
#define CHANNEL_TG_TESTS_MANAGEMENT_FIXTURE_HPP

#include "fixtures/telemetry.hpp"
#include "management/confirmation_gate.hpp"
#include "testing.hpp"

#include <spdlog/spdlog.h>
#include <td/telegram/td_api.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::channel_tg::management_test {

namespace core = aw::smlq_sfw::core;
namespace tg = aw::smlq_sfw::channel_tg;
namespace testing = aw::smlq_sfw::channel_tg::testing;

using OperationTask = aw::tpl::threading::tasks::Task<std::expected<tg::management_answer, core::Error>>;

constexpr core::UserId kOwner = 42;
constexpr core::UserId kStranger = 7;
constexpr std::int64_t kStart = 1765000000;
/* The turn's trace: the format is exactly 16 lowercase hex characters, and a 16-character std::string is not a constant
   expression in either standard library's small-string buffer, so it comes from the test source that produces one. */
inline core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

inline core::Timestamp at(std::int64_t seconds) {
    return core::Timestamp{std::chrono::seconds{seconds}};
}

/* One destructive contact removal: the operation's body sends its TDLib request through the fake client, so "nothing
   was sent" is a fact the client's own log states rather than a claim about a callback. */
inline core::ManagementTarget contact() {
    return core::ManagementTarget{.kind = core::ManagementTarget::Kind::user, .id = 555};
}

/* The operation's body: one removeContacts request for the target, and a count of how often it was handed to TDLib. A
   named callable rather than a capturing coroutine lambda, whose closure would outlive its frame only by accident. */
class RemoveContact {
public:
    RemoveContact(testing::FakeTdClient& client, std::int64_t& runs)
        : client_(client),
          runs_(runs) {}

    OperationTask operator()() const {
        td::td_api::array<td::td_api::int53> ids;
        ids.push_back(contact().id);
        client_.send(7, td::td_api::make_object<td::td_api::removeContacts>(std::move(ids)));
        ++runs_;
        co_return tg::management_answer{};
    }

private:
    testing::FakeTdClient& client_;
    std::int64_t& runs_;
};

/* The operation refusing: the channel's own failure, audited as a failed operation. */
class FailingOperation {
public:
    OperationTask operator()() const {
        co_return std::unexpected(core::Error{core::ErrorCode::channel_send_fail, "Telegram refused it", trace()});
    }
};

/* One management command: a destructive contact removal unless the case names another operation, and the profile
   operations carry the account's own target, the one with no id. */
inline core::ManagementCommand command(std::string key, std::string nonce = {},
                                       core::ManagementOp op = core::ManagementOp::delete_contacts) {
    const bool profile = op == core::ManagementOp::set_username || op == core::ManagementOp::set_bio ||
                         op == core::ManagementOp::set_profile_photo;
    return core::ManagementCommand{
        .trace_id = trace(),
        .actor = kOwner,
        .op = op,
        .target = profile ? core::ManagementTarget{.kind = core::ManagementTarget::Kind::profile, .id = 0} : contact(),
        .idempotency_key = std::move(key),
        .confirmation_nonce = std::move(nonce)};
}

/* A message operation's command: the chat it acts in and the chat the owner's command came from. The ids themselves
   are the typed command's, not the gate's, so a scope case needs only the two chat ids. */
constexpr core::ChatId kChat = 500;
constexpr core::ChatId kOtherChat = 501;

inline core::ManagementCommand message_command(std::string key,
                                               core::ManagementOp op = core::ManagementOp::delete_messages) {
    return core::ManagementCommand{.trace_id = trace(),
                                   .actor = kOwner,
                                   .op = op,
                                   .target =
                                       core::ManagementTarget{.kind = core::ManagementTarget::Kind::chat, .id = kChat},
                                   .trigger_chat_id = kChat,
                                   .idempotency_key = std::move(key),
                                   .confirmation_nonce = {}};
}

/* The operation refusing: the channel's own failure, audited as a failed operation. */
inline tg::management_action failing() {
    return FailingOperation{};
}

/* The gate over the fakes, the command it is handed and the instruction a case drives. The clock and the nonce's source
   are the test's: a case advances the clock past the expiry instead of waiting, and types back the nonce it read. The
   throttle is inert here — the channel's per-method budget is the limiter's own case, and these cases are about the gate
   that asks it. */
class Harness {
public:
    Harness()
        : store_(std::make_shared<testing::FakeAuditStore>()),
          telemetry_(std::make_shared<channel_tg_test::RecordingTelemetry>()),
          gate_(
              store_, kOwner, telemetry_, [this]() { return now_; },
              [this]() { return core::SequentialTraceIdSource::for_index(++nonces_); }, no_throttle) {}

    [[nodiscard]] tg::ConfirmationGate& gate() { return gate_; }
    [[nodiscard]] testing::FakeAuditStore& store() { return *store_; }
    [[nodiscard]] testing::FakeTdClient& client() { return client_; }
    [[nodiscard]] channel_tg_test::RecordingTelemetry& telemetry() { return *telemetry_; }

    void advance(std::int64_t seconds) { now_ = now_ + std::chrono::seconds{seconds}; }
    [[nodiscard]] std::int64_t runs() const { return runs_; }

    [[nodiscard]] tg::management_action remove_contact() { return RemoveContact{client_, runs_}; }

private:
    /* The gate always asks a throttle; this one always lets the operation through. */
    static std::optional<tg::Refusal> no_throttle(core::ManagementOp, core::ChatId) { return std::nullopt; }

    std::shared_ptr<testing::FakeAuditStore> store_;
    std::shared_ptr<channel_tg_test::RecordingTelemetry> telemetry_;
    testing::FakeTdClient client_;
    core::Timestamp now_ = at(kStart);
    std::uint64_t nonces_ = 0;
    std::int64_t runs_ = 0;
    tg::ConfirmationGate gate_;
};

} // namespace aw::smlq_sfw::channel_tg::management_test

#endif // CHANNEL_TG_TESTS_MANAGEMENT_FIXTURE_HPP
