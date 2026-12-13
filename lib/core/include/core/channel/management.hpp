/** @file management.hpp IChannelManagement, the management command's types and the confirmation flow every
    destructive or privileged operation goes through */

#ifndef CORE_CHANNEL_MANAGEMENT_HPP
#define CORE_CHANNEL_MANAGEMENT_HPP

/* Telegram's state changes through this seam and no other: an operation is one typed command, it is audited, and a
   destructive or privileged one needs a second explicit confirmation — a nonce with a short expiry, consumed once and
   recorded (RULE-ACCESS-08, docs/DOMAIN_RULES.md). The channel that owns the session is the only implementer, and
   TDLib's own objects never appear here: a command handler, a tool or a test names an operation, a target and a key,
   never a `td_api` type. Brain never calls this seam directly instead of a tool's executor; the tool and the owner's
   command arrive at the same code. */

#include "core/types.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::core {

/* Every operation a management command can carry, listed in the phase that ships it. The values are the `op` label of
   `management_ops_total` and the `operation` column of an audit row, so a later phase appends its own names and never
   reorders the ones already stored. A read (`getUser`, `getChat`, `getContacts`) is a `core/channel/queries.hpp`
   method: it changes nothing, so it needs no confirmation and leaves no audit row. */
enum class ManagementOp : std::uint8_t {
    add_contact,
    delete_contacts,
    import_contacts,
    block,
    unblock,
    set_username,
    set_bio,
    set_profile_photo,
};

/* The one spelling of each operation, shared by the metric label, the audit row and a log line. */
[[nodiscard]] constexpr std::string_view management_op_name(ManagementOp op) noexcept {
    switch (op) {
    case ManagementOp::add_contact:
        return "add_contact";
    case ManagementOp::delete_contacts:
        return "delete_contacts";
    case ManagementOp::import_contacts:
        return "import_contacts";
    case ManagementOp::block:
        return "block";
    case ManagementOp::unblock:
        return "unblock";
    case ManagementOp::set_username:
        return "set_username";
    case ManagementOp::set_bio:
        return "set_bio";
    case ManagementOp::set_profile_photo:
        return "set_profile_photo";
    }
    return "unknown";
}

/* Whether an operation needs the second explicit confirmation: the destructive ones — a contact list's removal, an
   import that writes a whole list — and the privileged ones — the account's block list and its own profile. Adding a
   contact is neither: it is the owner's own reversible write, so the owner command alone is the confirmation. The
   default is the refusing one, so an operation a later phase adds without deciding here is confirmed rather than
   executed on one word. */
[[nodiscard]] constexpr bool requires_confirmation(ManagementOp op) noexcept {
    switch (op) {
    case ManagementOp::add_contact:
        return false;
    case ManagementOp::delete_contacts:
    case ManagementOp::import_contacts:
    case ManagementOp::block:
    case ManagementOp::unblock:
    case ManagementOp::set_username:
    case ManagementOp::set_bio:
    case ManagementOp::set_profile_photo:
        return true;
    }
    return true;
}

/* What an operation acts on: one contact, one chat, or the account's own profile, whose id is 0. The audit row and the
   metric keep this and no argument: a phone number, a name and a message's text have no field here. */
struct ManagementTarget {
    enum class Kind : std::uint8_t { user, chat, profile };
    Kind kind = Kind::user;
    std::int64_t id = 0;
};

/* The one spelling of each target kind, for the audit row and a log line. */
[[nodiscard]] constexpr std::string_view management_target_name(ManagementTarget::Kind kind) noexcept {
    switch (kind) {
    case ManagementTarget::Kind::user:
        return "user";
    case ManagementTarget::Kind::chat:
        return "chat";
    case ManagementTarget::Kind::profile:
        return "profile";
    }
    return "unknown";
}

/* What became of one management call, for `management_ops_total{op,status}` and the caller's answer: `applied` = the
   operation ran and Telegram took it; `refused` = the confirmation or another check stopped it before anything ran;
   `denied` = the sender is not the owner; `failed` = the operation or its audit row failed. A replay of a recorded
   key answers the recorded status and moves no counter again — the operation ran once. */
enum class ManagementStatus : std::uint8_t { applied, refused, denied, failed };

/* The one spelling of each status, shared by the metric label and a log line. */
[[nodiscard]] constexpr std::string_view management_status_name(ManagementStatus status) noexcept {
    switch (status) {
    case ManagementStatus::applied:
        return "applied";
    case ManagementStatus::refused:
        return "refused";
    case ManagementStatus::denied:
        return "denied";
    case ManagementStatus::failed:
        return "failed";
    }
    return "unknown";
}

/* How long a confirmation nonce stays usable. The owner types the second command minutes after the first, so five
   minutes is long enough for a person and short enough that a leaked nonce is stale by the next conversation; the
   expiry is measured on the channel's injected wall clock, never on the store's. */
inline constexpr std::chrono::seconds kConfirmationTtl{300};

/* The second step of a destructive or privileged operation: the nonce the first call answered with and the instant it
   stops being usable. One call consumes it, so the same command repeated cannot execute twice. */
struct Confirmation {
    std::string nonce;
    Timestamp expires_at;
};

/* One management call. `actor` is who asked — a management operation is the owner's alone. `target` is what it acts on,
   typed and bounded, and `idempotency_key` identifies one command from the owner: an at-least-once retry carrying the
   same key returns the recorded outcome instead of running the operation again. `confirmation_nonce` is empty on the
   first call of a destructive or privileged operation and carries the nonce that call answered with on the second; a
   call that needs none ignores it. */
struct ManagementCommand {
    TraceId trace_id;
    UserId actor{};
    ManagementOp op = ManagementOp::add_contact;
    ManagementTarget target;
    std::string idempotency_key;
    std::string confirmation_nonce;
};

/* What one call answers its caller: the status, the `ErrorCode` name a refusal or a failure carries (empty for an
   applied operation), and — when a second step is needed — the confirmation to repeat it with. Its fields are the typed
   ones, so no command's text, phone number or name can be in the answer either. */
struct ManagementResponse {
    ManagementStatus status = ManagementStatus::failed;
    std::string code;
    std::optional<Confirmation> confirmation;
};

/* The contract every management operation obeys, and the seam the owner's command handler and a tool hold. One method
   per operation arrives with the phase that ships it, each a typed command of its own, so a caller cannot name an
   operation the interface does not have and cannot forget the confirmation of one that needs it. The channel is the
   only implementer; a management operation is never a sequence of smaller calls a caller composes. */
class IChannelManagement {
public:
    IChannelManagement() = default;
    virtual ~IChannelManagement() = default;
    IChannelManagement(const IChannelManagement&) = delete;
    IChannelManagement& operator=(const IChannelManagement&) = delete;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CHANNEL_MANAGEMENT_HPP
