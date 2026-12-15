/** @file management_command.hpp What one management call is: the operation's vocabulary, the target it acts on, the
    status an answer carries, the second confirmation and the idempotency key */

#ifndef CORE_CHANNEL_MANAGEMENT_COMMAND_HPP
#define CORE_CHANNEL_MANAGEMENT_COMMAND_HPP

/* Split from management.hpp by the 500-line ceiling: the call's own vocabulary — what every operation is called and what
   it acts on — is one responsibility, and management.hpp is the seam that takes the call plus the typed commands.
   Nothing here names the channel or a TDLib type: an operation, a target, a status, a nonce and a key are all a caller
   or an audit row ever holds. */

#include "core/types.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::core {

/* Every operation a management command can carry, listed in the phase that ships it. The values are the `op` label of
   `management_ops_total`, `message_ops_total` or `group_ops_total` and the `operation` column of an audit row, so a later
   phase appends its own names and never reorders the ones already stored. A read (`get_user`, `get_chat`, `get_contacts`,
   `search_public_chats`) changes nothing, so it needs no confirmation and leaves no audit row: it is a method on the seam
   because it belongs to the same adapter, not because it is an operation. */
enum class ManagementOp : std::uint8_t {
    add_contact,
    delete_contacts,
    import_contacts,
    block,
    unblock,
    set_username,
    set_bio,
    set_profile_photo,
    pin_message,
    delete_messages,
    edit_message_text,
    forward_messages,
    send_message,
    upload_media,
    download_media,
    join_chat,
    leave_chat,
    create_basic_group_chat,
    create_supergroup_chat,
    set_chat_member_status,
};

/* Every operation this build has, in the enum's own order: the audit store reads a stored row's name back through this
   list and the metric families build their series from it, so a phase that appends an operation to the enum cannot leave
   one unreadable or unsampled. */
inline constexpr std::array kManagementOps{ManagementOp::add_contact,
                                           ManagementOp::delete_contacts,
                                           ManagementOp::import_contacts,
                                           ManagementOp::block,
                                           ManagementOp::unblock,
                                           ManagementOp::set_username,
                                           ManagementOp::set_bio,
                                           ManagementOp::set_profile_photo,
                                           ManagementOp::pin_message,
                                           ManagementOp::delete_messages,
                                           ManagementOp::edit_message_text,
                                           ManagementOp::forward_messages,
                                           ManagementOp::send_message,
                                           ManagementOp::upload_media,
                                           ManagementOp::download_media,
                                           ManagementOp::join_chat,
                                           ManagementOp::leave_chat,
                                           ManagementOp::create_basic_group_chat,
                                           ManagementOp::create_supergroup_chat,
                                           ManagementOp::set_chat_member_status};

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
    case ManagementOp::pin_message:
        return "pin_message";
    case ManagementOp::delete_messages:
        return "delete_messages";
    case ManagementOp::edit_message_text:
        return "edit_message_text";
    case ManagementOp::forward_messages:
        return "forward_messages";
    case ManagementOp::send_message:
        return "send_message";
    case ManagementOp::upload_media:
        return "upload_media";
    case ManagementOp::download_media:
        return "download_media";
    case ManagementOp::join_chat:
        return "join_chat";
    case ManagementOp::leave_chat:
        return "leave_chat";
    case ManagementOp::create_basic_group_chat:
        return "create_basic_group_chat";
    case ManagementOp::create_supergroup_chat:
        return "create_supergroup_chat";
    case ManagementOp::set_chat_member_status:
        return "set_chat_member_status";
    }
    return "unknown";
}

/* Whether an operation acts on a chat's messages rather than on the account's own lists, profile, files and memberships.
   The five are the Messages phase's message half, and the difference is a contract's: each names messages and the chat
   the owner's command came from, while the account's own operations — the two transfers and the Groups phase's four
   included — name a user, the profile, a file or a chat it joins and no message at all. */
[[nodiscard]] constexpr bool is_message_op(ManagementOp op) noexcept {
    switch (op) {
    case ManagementOp::pin_message:
    case ManagementOp::delete_messages:
    case ManagementOp::edit_message_text:
    case ManagementOp::forward_messages:
    case ManagementOp::send_message:
        return true;
    case ManagementOp::add_contact:
    case ManagementOp::delete_contacts:
    case ManagementOp::import_contacts:
    case ManagementOp::block:
    case ManagementOp::unblock:
    case ManagementOp::set_username:
    case ManagementOp::set_bio:
    case ManagementOp::set_profile_photo:
    case ManagementOp::upload_media:
    case ManagementOp::download_media:
    case ManagementOp::join_chat:
    case ManagementOp::leave_chat:
    case ManagementOp::create_basic_group_chat:
    case ManagementOp::create_supergroup_chat:
    case ManagementOp::set_chat_member_status:
        return false;
    }
    return false;
}

/* Whether an operation works on a group: the Groups phase's four membership changes and the member status. All of them
   have their own counter family (`group_ops_total`) and draw the named chat's quota, and the four memberships move the
   membership count once they apply. A join and a leave name one chat; a creation names none until Telegram has made it;
   a moderation names the chat it acts in. */
[[nodiscard]] constexpr bool is_group_op(ManagementOp op) noexcept {
    return op == ManagementOp::join_chat || op == ManagementOp::leave_chat ||
           op == ManagementOp::create_basic_group_chat || op == ManagementOp::create_supergroup_chat ||
           op == ManagementOp::set_chat_member_status;
}

/* Whether an operation needs the second explicit confirmation: the destructive ones — a contact list's removal, an
   import that writes a whole list, a chat's message deleted, rewritten or forwarded elsewhere, a group or a channel
   created with the owner as its head, a member muted or banned — and the privileged ones — the account's block list and
   its own profile. Adding a contact, pinning a message, sending one, the two file transfers and a join or a leave are
   neither: each is the owner's own reversible write — a membership Telegram lets the account leave again — so the owner
   command alone is the confirmation. The default is the refusing one, so an operation a later phase adds without
   deciding here is confirmed rather than executed on one word. */
[[nodiscard]] constexpr bool requires_confirmation(ManagementOp op) noexcept {
    switch (op) {
    case ManagementOp::add_contact:
    case ManagementOp::pin_message:
    case ManagementOp::send_message:
    case ManagementOp::upload_media:
    case ManagementOp::download_media:
    case ManagementOp::join_chat:
    case ManagementOp::leave_chat:
        return false;
    case ManagementOp::delete_contacts:
    case ManagementOp::import_contacts:
    case ManagementOp::block:
    case ManagementOp::unblock:
    case ManagementOp::set_username:
    case ManagementOp::set_bio:
    case ManagementOp::set_profile_photo:
    case ManagementOp::delete_messages:
    case ManagementOp::edit_message_text:
    case ManagementOp::forward_messages:
    case ManagementOp::create_basic_group_chat:
    case ManagementOp::create_supergroup_chat:
    case ManagementOp::set_chat_member_status:
        return true;
    }
    return true;
}

/* What an operation acts on: one contact, one chat, or the account's own profile, whose id is 0. The audit row and the
   metric keep this and no argument: a phone number, a name, a message's text, a file's path and its bytes have no field
   here. */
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

/* Whether an operation names one user and so needs that user's id before it runs. Two are the exception: a bulk import
   writes a list Telegram resolves, so its target is the list itself and its id is 0; and a creation makes the chat it
   acts on, so that id is Telegram's to assign when it answers — both the audit row's honest value, and neither operation
   carries a resolved id a caller could point elsewhere. */
[[nodiscard]] constexpr bool needs_target_id(ManagementOp op) noexcept {
    return op != ManagementOp::import_contacts && op != ManagementOp::create_basic_group_chat &&
           op != ManagementOp::create_supergroup_chat;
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
   call that needs none ignores it. `trigger_chat_id` is the chat the owner's command came from: a message operation may
   act inside that chat only (a forward, whose `target` is the chat its messages land in, reads them from there), and a
   command naming another chat as the one it acts in is `invalid_operation` before the store is asked anything. It is 0
   for every operation that is not about a chat's messages. `origin_chat_id` is the chat the asking turn came from for
   every operation, message or not: the pending confirmation is bound to that chat so only the same chat's owner can
   answer it. `owner_confirmed` is the tool path's explicit second step — the owner answered in that same chat — and
   resumes the pending row rather than opening another; the nonce never leaves the channel. */
struct ManagementCommand {
    TraceId trace_id;
    UserId actor{};
    ManagementOp op = ManagementOp::add_contact;
    ManagementTarget target;
    ChatId trigger_chat_id = 0;
    std::string idempotency_key;
    std::string confirmation_nonce;
    ChatId origin_chat_id = 0;
    bool owner_confirmed = false;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CHANNEL_MANAGEMENT_COMMAND_HPP
