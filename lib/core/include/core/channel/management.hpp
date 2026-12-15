/** @file management.hpp IChannelManagement, the typed commands every operation takes and the confirmation flow a
    destructive or privileged one goes through — over the call's own vocabulary, management_command.hpp */

#ifndef CORE_CHANNEL_MANAGEMENT_HPP
#define CORE_CHANNEL_MANAGEMENT_HPP

/* Telegram's state changes through this seam and no other: an operation is one typed command, it is audited, and a
   destructive or privileged one needs a second explicit confirmation — a nonce with a short expiry, consumed once and
   recorded (RULE-ACCESS-08, docs/DOMAIN_RULES.md). The channel that owns the session is the only implementer, and
   TDLib's own objects never appear here: a command handler, a tool or a test names an operation, a target and a key,
   never a `td_api` type. Brain never calls this seam directly instead of a tool's executor; the tool and the owner's
   command arrive at the same code. */

#include "core/channel/management_command.hpp"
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

/* ----- the account's membership of a chat: the Groups phase's four, neither a message nor a file ----- */

/* A chat's title as a command gives it — the new group's or channel's, never a message's — checked before anything is
   built and in no audit row and no log line: the row names the chat Telegram is about to make, and its id is Telegram's
   to assign. */
inline constexpr std::size_t kMaxChatTitleLength = 128;

/* How many users one creation may name to start in the new group. Telegram's own groups hold many more, but a command
   that writes a roster is refused before one TDLib object is built: the members are added one by one, never in hundreds
   of one call. */
inline constexpr std::size_t kMaxGroupInvitees = 50;

/* A basic group Telegram makes with the account as its head, and the users who start in it (none for a group of the
   account's own). Destructive — it creates a chat and puts the owner's name on it — so the second confirmation. The
   target is the chat Telegram will make, whose id is 0 until it answers (`needs_target_id`). */
struct CreateBasicGroupCommand {
    ManagementCommand command;
    std::string title;
    std::vector<UserId> user_ids;
};

/* A supergroup, or the channel a supergroup is: `is_channel` is Telegram's own distinction, and both are one request.
   Destructive and targetless for the same reason a basic group is. */
struct CreateSupergroupCommand {
    ManagementCommand command;
    std::string title;
    bool is_channel = false;
};

/* ----- a chat's members: the status one person holds there, muted or banned, and never a message ----- */

/* What a moderation does to one member of a chat: a mute is a restricted membership that keeps them in the chat and bars
   them from writing, and a ban removes them and bars them from coming back. Telegram's own two status objects, both
   permanent until the owner lifts them — the command carries no clock. */
enum class MemberModeration : std::uint8_t { mute, ban };

/* The one spelling of each moderation, for a log line: it is never a metric label, because `group_ops_total` already has
   the operation. */
[[nodiscard]] constexpr std::string_view member_moderation_name(MemberModeration moderation) noexcept {
    switch (moderation) {
    case MemberModeration::mute:
        return "mute";
    case MemberModeration::ban:
        return "ban";
    }
    return "unknown";
}

/* Mutes or bans one member of the chat the command names. Destructive — it takes a person out of a chat, or out of
   writing in one — so the second confirmation. The chat is the target, whose id is the row's and the scope the account
   must administer; the member is the command's own argument, named by a user id, and their name, username or a message
   of theirs is in no row and no line. */
struct SetChatMemberStatusCommand {
    ManagementCommand command;
    UserId user_id{};
    MemberModeration moderation = MemberModeration::mute;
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

    /* The public chats whose title or username matches the query, at most channel::kMaxSearchedChats of them: titles and
       Telegram's metadata, never a message and never a TDLib object. This is how the chat a `join_chat` names is found. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<channel::ChatInfo>, Error>>
    search_public_chats(TraceId trace_id, std::string query) = 0;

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

    /* ----- the account's membership of a chat: the same path, one chat or one new group ----- */

    /* Joins the chat the command names — one Telegram already knows, found through `search_public_chats` first.
       Reversible, so the owner command alone confirms it; a chat whose administration wants the owner's approval
       answers a failed operation, not a membership. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> join_chat(ManagementCommand call) = 0;

    /* Leaves the chat the command names. Reversible for the same reason: the account can join again. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse> leave_chat(ManagementCommand call) = 0;

    /* Creates a basic group with the account as its head. Destructive: it needs the second confirmation. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    create_basic_group_chat(CreateBasicGroupCommand call) = 0;

    /* Creates a supergroup or a channel. Destructive and confirmed for the same reason. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    create_supergroup_chat(CreateSupergroupCommand call) = 0;

    /* Mutes or bans one member of the chat the command names. Destructive, so the second confirmation, and the channel
       refuses a moderation the owner's own rule or the chat's administration withholds: the owner is never moderated,
       and the account must administer the chat. Both refusals are `invalid_operation` before any request. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<ManagementResponse>
    set_member_status(SetChatMemberStatusCommand call) = 0;
};

/* What the turn checkpoint may know about the one confirmation open in an owner's chat: the operation, its target and
   the instant it lapses. No nonce, no trace and no argument is here, so the reply path cannot print, log or hand the
   secret to the model even by accident. */
struct PendingConfirmationView {
    ManagementOp op = ManagementOp::add_contact;
    ManagementTarget target;
    Timestamp expires_at;
};

/* The narrow seam the turn pipeline's confirmation checkpoint holds: the pending confirmation in one owner's chat and
   its cancellation. It exists apart from `IChannelManagement` because Brain never calls an operation directly (the
   tool's executor is the one caller); it only needs to tell whether this turn is the owner's explicit answer. The
   channel is the one implementer and owns the nonce; nothing here returns it. */
class IConfirmationCheckpoint {
public:
    IConfirmationCheckpoint() = default;
    virtual ~IConfirmationCheckpoint() = default;
    IConfirmationCheckpoint(const IConfirmationCheckpoint&) = delete;
    IConfirmationCheckpoint& operator=(const IConfirmationCheckpoint&) = delete;

    /* The unexpired confirmation for this owner in this chat, or none. A non-owner and another chat see none; the
       channel's clock decides expiry. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<PendingConfirmationView>, Error>>
    pending(TraceId trace_id, UserId actor, ChatId chat_id) = 0;

    /* Removes the pending row this owner opened in this chat: true when one was there. Nothing runs and no audit row is
       claimed; an expired row is removed the same way. A non-owner or another chat cancels nothing. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<bool, Error>>
    cancel(TraceId trace_id, UserId actor, ChatId chat_id) = 0;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CHANNEL_MANAGEMENT_HPP
