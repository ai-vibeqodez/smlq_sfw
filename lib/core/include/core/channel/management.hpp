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

#include "core/channel/management_transfer.hpp"
#include "core/channel/message.hpp"
#include "core/channel/queries.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::core {

/* Every operation a management command can carry, listed in the phase that ships it. The values are the `op` label of
   `management_ops_total` and the `operation` column of an audit row, so a later phase appends its own names and never
   reorders the ones already stored. A read (`get_user`, `get_chat`, `get_contacts`) changes nothing, so it needs no
   confirmation and leaves no audit row: it is a method here because it belongs to the same adapter, not because it is
   an operation. */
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
    }
    return "unknown";
}

/* Whether an operation acts on a chat's messages rather than on the account's own lists, profile and files. The five are
   the Messages phase's message half, and the difference is a contract's: each names messages and the chat the owner's
   command came from, while the account's own operations — the two transfers included — name a user, the profile or a
   file and no chat at all. */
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
        return false;
    }
    return false;
}

/* Whether an operation needs the second explicit confirmation: the destructive ones — a contact list's removal, an
   import that writes a whole list, a chat's message deleted, rewritten or forwarded elsewhere — and the privileged ones
   — the account's block list and its own profile. Adding a contact, pinning a message, sending one and the two file
   transfers are neither: each is the owner's own reversible write, and a download changes nothing at all, so the owner
   command alone is the confirmation. The default is the refusing one,
   so an operation a later phase adds without deciding here is confirmed rather than executed on one word. */
[[nodiscard]] constexpr bool requires_confirmation(ManagementOp op) noexcept {
    switch (op) {
    case ManagementOp::add_contact:
    case ManagementOp::pin_message:
    case ManagementOp::send_message:
    case ManagementOp::upload_media:
    case ManagementOp::download_media:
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

/* Whether an operation names one user and so needs that user's id before it runs. A bulk import is the exception: it
   writes a list Telegram resolves, so the target it is asked with is the list itself and its id is 0 — the audit row's
   honest value, since the command carries no resolved user and the phone numbers in it are not recorded anywhere. */
[[nodiscard]] constexpr bool needs_target_id(ManagementOp op) noexcept {
    return op != ManagementOp::import_contacts;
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
   for every operation that is not about a chat's messages. */
struct ManagementCommand {
    TraceId trace_id;
    UserId actor{};
    ManagementOp op = ManagementOp::add_contact;
    ManagementTarget target;
    ChatId trigger_chat_id = 0;
    std::string idempotency_key;
    std::string confirmation_nonce;
};

/* What one call answers its caller: the status, the `ErrorCode` name a refusal or a failure carries (empty for an
   applied operation), and — when a second step is needed — the confirmation to repeat it with; a download also carries
   the file (`media`), and every other answer leaves it empty. Its fields are the typed ones, so no command's text, phone
   number, name, file path or file bytes can be in the answer either — a download's bytes are the operation's result and
   nothing a command carried. */
struct ManagementResponse {
    ManagementStatus status = ManagementStatus::failed;
    std::string code;
    std::optional<Confirmation> confirmation;
    std::optional<DownloadedMedia> media;
};

/* One contact as Telegram describes it, cut to what an answer may carry: the id and the names. A phone number is a fact
   the account holds and not one an answer or a log needs, so `has_phone_number` is the whole of it — the number itself
   never leaves the adapter. */
struct ContactInfo {
    UserId user_id{};
    std::string first_name;
    std::string last_name;
    /* Telegram's active username, empty when the contact has none: the one a command may name them by. */
    std::string username;
    bool has_phone_number = false;
};

/* What an add or an import files a contact under. The number is the command's argument and never its record: no audit
   column holds it and no log line names it. */
struct ContactDraft {
    std::string phone_number;
    std::string first_name;
    std::string last_name;
};

/* How many contacts one read answers and one import writes: the bound the other read answers respect, so a command
   cannot turn one call into an unbounded walk of the contact list or one unbounded write to it. */
inline constexpr std::size_t kMaxContacts = 50;

/* Telegram's own bounds on a username — 5 to 32 ASCII letters, digits and underscores, the first character not a
   digit — checked here before anything is built or sent, so a value Telegram would refuse is `invalid_operation` and
   never a request. */
inline constexpr std::size_t kMinUsernameLength = 5;
inline constexpr std::size_t kMaxUsernameLength = 32;

/* Telegram's bio bound (`bio_length_max`) and its one shape rule: at most this many characters and no line feed. An
   empty bio is valid — it clears the one the account has. */
inline constexpr std::size_t kMaxBioLength = 70;

/* How many of a chat's messages one command may name — a batch delete or a forward, never the whole history — and the
   length Telegram accepts for a message's text, counted in code points like every other cap of this build. */
inline constexpr std::size_t kMaxMessageIds = 100;
inline constexpr std::size_t kMaxMessageTextLength = 4096;

/* Adding names the user the owner already knows (`command.target`, a resolved user id) and the record Telegram files for
   them; the operation's own fields are the command's, and the method that owns it sets its operation. */
struct AddContactCommand {
    ManagementCommand command;
    ContactDraft contact;
};

/* An import writes a whole list at once, and names no user before Telegram resolves them: its target is the contact
   list, whose id is 0 (`needs_target_id`). */
struct ImportContactsCommand {
    ManagementCommand command;
    std::vector<ContactDraft> contacts;
};

/* A username the owner wants on the account. The value is the command's argument and nothing else: no audit column, no
   answer field and no log line holds it — the row names the profile, not the name. */
struct SetUsernameCommand {
    ManagementCommand command;
    std::string username;
};

/* The bio's text, likewise: the command's own words where a message's would be, kept out of the row and out of the
   log. */
struct SetBioCommand {
    ManagementCommand command;
    std::string bio;
};

/* The profile photo: one local file Telegram uploads, checked against `media.max_image_bytes` before anything is built.
   The path is no more recorded than the bytes are — a file of this process's own disk is not a fact an audit row
   needs. */
struct SetProfilePhotoCommand {
    ManagementCommand command;
    std::string path;
};

/* The chat's messages: each operation acts inside the chat the command came from (`command.trigger_chat_id`), never
   across chats, and names messages of it rather than people. Nothing here holds a message's text, its sender or its
   content — `id` is what a row and a line may carry — except an edit's or a send's new text, which is the command's own
   argument and is in neither. */

/* Pins one message of the trigger chat. Reversible — the next pin replaces it — so the owner command alone confirms it. */
struct PinMessageCommand {
    ManagementCommand command;
    MessageId message_id = 0;
};

/* A batch of the trigger chat's messages, deleted together for everyone: destructive, so the second confirmation. */
struct DeleteMessagesCommand {
    ManagementCommand command;
    std::vector<MessageId> message_ids;
};

/* One message's text of the trigger chat, rewritten: destructive, so the second confirmation, and the new text is the
   command's own words — never the row's and never a log line's. */
struct EditMessageTextCommand {
    ManagementCommand command;
    MessageId message_id = 0;
    std::string text;
};

/* The trigger chat's messages sent to another chat — the one divergence from "the trigger chat only": the messages are
   read from `command.trigger_chat_id` and land in `command.target`, whose kind is a chat and whose id is that
   destination. Destructive, because a forward puts the account's words into a chat the owner did not type in. */
struct ForwardMessagesCommand {
    ManagementCommand command;
    std::vector<MessageId> message_ids;
};

/* A message the account writes into the trigger chat, replying to `reply_to_message_id` when it names one (0 for none).
   Not destructive: sending is the account's own reversible write, so the owner command alone confirms it. */
struct SendMessageCommand {
    ManagementCommand command;
    std::string text;
    MessageId reply_to_message_id = 0;
};

/* ----- the account's own files: neither a chat's message nor a user's contact record ----- */

/* One local file of this process's disk put into Telegram's file store: the upload a later send of the same file
   resolves from the store instead of sending it again. `kind` is what the file is — it selects the cap the file is held
   to and the `FileType` TDLib stores it under, and `unknown` is refused — and `path` is the command's own argument: no
   audit column, no answer field and no log line holds it. Like the profile's three, the command's target is the account
   itself (`profile:0`), which the method fixes, and the answer is the command path's status; Telegram's handle of the
   stored file is not part of it. */
struct UploadMediaCommand {
    ManagementCommand command;
    std::string path;
    channel::MediaKind kind = channel::MediaKind::document;
};

/* One file Telegram holds, named by `file_id` — Telegram's handle, the command's own argument like a message's id —
   fetched into this process's memory under the kind's cap. The target is the account itself (`profile:0`), as an
   upload's is: the operation acts on the owner's Telegram session, and the file is its payload. */
struct DownloadMediaCommand {
    ManagementCommand command;
    FileId file_id = 0;
    channel::MediaKind kind = channel::MediaKind::document;
};

/* The contract every management operation obeys, and the seam the owner's command handler and a tool hold. One method
   per operation arrives with the phase that ships it, each a typed command of its own, so a caller cannot name an
   operation the interface does not have and cannot forget the confirmation of one that needs it. The channel is the
   only implementer; a management operation is never a sequence of smaller calls a caller composes.
   The reads answer bounded DTOs and change nothing; the writes answer one `ManagementResponse` — or, for a download,
   the file's own typed answer — and go through the one command path of RULE-ACCESS-08 — owner, idempotency key, the
   confirmation of a destructive or privileged operation, one audit row. A method sets its command's operation itself,
   so the typed command a caller passes cannot mean another operation than the method it called. */
class IChannelManagement {
public:
    IChannelManagement() = default;
    virtual ~IChannelManagement() = default;
    IChannelManagement(const IChannelManagement&) = delete;
    IChannelManagement& operator=(const IChannelManagement&) = delete;

    /* ----- the reads: no confirmation, no audit row, no counter ----- */

    /* One user, as the contact record Telegram holds for them. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<ContactInfo, Error>>
    get_user(TraceId trace_id, UserId user_id) = 0;

    /* One chat's title and metadata, for a command that names a chat before it acts on one of its messages. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<channel::ChatInfo, Error>>
    get_chat(TraceId trace_id, ChatId chat_id) = 0;

    /* The account's contact list as of now, at most kMaxContacts, in Telegram's order — rebuilt from this answer, never
       merged with an earlier one. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<ContactInfo>, Error>>
    get_contacts(TraceId trace_id) = 0;

    /* ----- the writes: the one command path ----- */

    /* Adds the user to the contact list, or edits the contact record they already have. Reversible, so the owner
       command alone confirms it. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> add_contact(AddContactCommand call) = 0;

    /* Removes one contact by the user id the command names. Destructive: it needs the second confirmation. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    delete_contacts(ManagementCommand call) = 0;

    /* Writes a whole list of contacts at once. Destructive — it writes what the owner's own phone book will hold — so it
       needs the second confirmation. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    import_contacts(ImportContactsCommand call) = 0;

    /* Blocks one user through the account's own block list, which is Telegram's and never a list this build keeps; the
       block is visible in every Telegram client at once. Privileged: it needs the second confirmation. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> block(ManagementCommand call) = 0;

    /* Removes one user from that block list. Privileged for the same reason. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> unblock(ManagementCommand call) = 0;

    /* Changes the account's own username, which everyone who looks the account up reads: privileged, so the second
       confirmation. Telegram's bounds are checked before anything is sent. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> set_username(SetUsernameCommand call) = 0;

    /* Changes the account's bio. Privileged for the same reason, and the text is never the row's. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> set_bio(SetBioCommand call) = 0;

    /* Sets the account's profile photo from one local file, which Telegram's one request uploads: the transfer is
       bounded like a photo send's, and the change is one operation with one answer, never an upload a caller then
       points something at. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    set_profile_photo(SetProfilePhotoCommand call) = 0;

    /* ----- the chat's messages: the same path, acting inside the chat the command came from ----- */

    /* Pins one message of the trigger chat. Reversible, so the owner command alone confirms it. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> pin_message(PinMessageCommand call) = 0;

    /* Deletes the trigger chat's messages for everyone. Destructive: it needs the second confirmation. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    delete_messages(DeleteMessagesCommand call) = 0;

    /* Rewrites one message's text in the trigger chat. Destructive: it needs the second confirmation, and the text is
       never the row's. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    edit_message_text(EditMessageTextCommand call) = 0;

    /* Forwards the trigger chat's messages to the chat the command names. Destructive for the same reason a delete is:
       the account's words would appear in another chat. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    forward_messages(ForwardMessagesCommand call) = 0;

    /* Writes a text into the trigger chat, replying to one of its messages when the command names one. Not destructive:
       the owner command alone confirms it. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> send_message(SendMessageCommand call) = 0;

    /* ----- the account's own files: the same path, no chat ----- */

    /* Puts one local file into Telegram's file store, under the kind's own type and cap. Not destructive: a stored file
       can be deleted or overwritten, so the owner command alone confirms it. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> upload_media(UploadMediaCommand call) = 0;

    /* Fetches one file Telegram holds, as bytes bounded by the operation's cap: a file over it is refused before the
       download starts, never cut after it. Not destructive — a download changes nothing at Telegram — so the owner
       command alone confirms it. The answer is the command path's own, carrying the file in `media`; a retry answers from
       the recorded row and reads the file Telegram holds again rather than transferring it into an answer nobody kept. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    download_media(DownloadMediaCommand call) = 0;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CHANNEL_MANAGEMENT_HPP
