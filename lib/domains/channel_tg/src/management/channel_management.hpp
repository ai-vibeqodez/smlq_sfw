/** @file channel_management.hpp ChannelManagement — the contacts, the block list, the profile, a chat's messages, the
    account's own files, its membership of a chat and a member's status there, over the session's requests */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_MANAGEMENT_CHANNEL_MANAGEMENT_HPP
#define CHANNEL_TG_SRC_MANAGEMENT_CHANNEL_MANAGEMENT_HPP

#include "management/confirmation_gate.hpp"
#include "queries/pending_downloads.hpp"
#include "queries/pending_queries.hpp"
#include "requests/request_tracker.hpp"

#include "core/channel/management.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <td/telegram/td_api.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::channel_tg {

/* The owner-command path's implementer (RULE-ACCESS-08, docs/DOMAIN_BOUNDARIES.md): the contacts, the account's block
   list, its own profile and a chat's messages. Each method is one coroutine that sends one bounded TDLib request through
   the session's send seam, waits for its answer in the session's slot table, and turns it into a core DTO. The writes go
   through the ConfirmationGate — owner, chat scope, idempotency key, second confirmation, one audit row — and the reads do
   not, because nothing changes. Nothing here names the channel: the send seam is a function the channel fills in, so a
   test drives this code over the fake client, and a phone number, a username, a bio, a text, a file path or a TDLib
   object never leaves the class: an answer is a core DTO or a code.
   The block list is the account's own (`setMessageSenderBlockList`), never a list this build keeps; a contact's phone
   number goes into one request and into no log line and no audit row, and the profile's, a message's and a file's values
   are refused here first — outside Telegram's bounds, a photo the media cap rejects, a file over the transfer's cap — so a
   value it would not take never leaves either. A message operation acts inside the chat the command came from, which the gate checks before the nonce,
   and its text is in the request alone. The operations themselves live in four translation units —
   channel_management.cpp for the account's own, channel_management_messages.cpp for a chat's messages,
   channel_management_files.cpp for the two transfers and channel_management_groups.cpp for the membership — over the
   checks they all share (management/value_checks.hpp) and the answers they all read (management/answers.hpp). A
   membership is the one operation whose target id may be Telegram's to assign: a creation's row names the chat the
   account was about to make, id 0, and a join answers a pending request as readily as a membership. */
class ChannelManagement final : public core::IChannelManagement, public core::IConfirmationCheckpoint {
public:
    /* Registers `request` under `slot` and sends it; false when the session cannot send it, which the read answers without
       waiting. The slot is the session's shared table's, so the answer comes back the way a query's does. */
    using send_fn = std::function<bool(RequestKind kind, const core::TraceId& trace_id, std::uint64_t slot,
                                       td_api::object_ptr<td_api::Function> request)>;
    using clock_fn = std::function<std::chrono::steady_clock::time_point()>;

    /* `slots` is the session's one table of waiting answers, shared with the read side: the receive thread settles a slot
       without caring which half asked, and the channel fails and expires them for both. `downloads` is the session's one
       table of file completions, shared the same way, so a transfer this half waits for is settled by the same
       `updateFile` the read side's downloads are. `telemetry` is how a completed transfer's bytes reach
       `media_transfer_bytes`. `max_image_bytes` is the cap the session already downloads an image under
       (`media.max_image_bytes`), so a profile photo and a transfer's image kind are checked against the same number a
       photo send is; `max_file_bytes` is the generic cap, `media.max_file_bytes`. `owner` is the husband's user id — the
       member a moderation never names — and `self` answers the account's own id, which `getChatMember` asks by: the
       channel's roster holds it, and a session that has not reported it yet answers 0. */
    ChannelManagement(std::shared_ptr<ConfirmationGate> gate, send_fn send, clock_fn clock,
                      std::shared_ptr<PendingQueries> slots, std::shared_ptr<PendingDownloads> downloads,
                      std::shared_ptr<core::ITelemetry> telemetry, std::uint64_t max_image_bytes,
                      std::uint64_t max_file_bytes, core::UserId owner, std::function<core::UserId()> self);
    ChannelManagement(const ChannelManagement&) = delete;
    ChannelManagement& operator=(const ChannelManagement&) = delete;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ContactInfo, core::Error>>
    get_user(core::TraceId trace_id, core::UserId user_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::channel::ChatInfo, core::Error>>
    get_chat(core::TraceId trace_id, core::ChatId chat_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::ContactInfo>, core::Error>>
    get_contacts(core::TraceId trace_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
    search_public_chats(core::TraceId trace_id, std::string query) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    add_contact(core::AddContactCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    delete_contacts(core::ManagementCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    import_contacts(core::ImportContactsCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    block(core::ManagementCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    unblock(core::ManagementCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_username(core::SetUsernameCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> set_bio(core::SetBioCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_profile_photo(core::SetProfilePhotoCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    pin_message(core::PinMessageCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    delete_messages(core::DeleteMessagesCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    edit_message_text(core::EditMessageTextCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    forward_messages(core::ForwardMessagesCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    send_message(core::SendMessageCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    upload_media(core::UploadMediaCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    download_media(core::DownloadMediaCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    join_chat(core::ManagementCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    leave_chat(core::ManagementCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    create_basic_group_chat(core::CreateBasicGroupCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    create_supergroup_chat(core::CreateSupergroupCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_member_status(core::SetChatMemberStatusCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::optional<core::PendingConfirmationView>, core::Error>>
    pending(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    cancel(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override;

    /* The session is gone — stopped, or destroyed without a stop: no further request is sent by this half. Its waiting
       slots are the channel's to fail, because both halves wait in the same table. Idempotent. */
    void close();

private:
    /* The one request a method sends: the slot first, so an answer that beats the suspension is stored rather than seen
       as an answer to nothing, then the send seam. A failure is the operation's own code — a write's `channel_send_fail`
       rather than the shared table's read-only one — and carries no log line: the method that asked logs once. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<PendingQueries::Answer>
    request(RequestKind kind, core::TraceId trace_id, td_api::object_ptr<td_api::Function> function);

    /* The send seam, under the gate close() closes: the coroutine side runs on the pool and close() on the thread that
       stops the channel, so neither may call a transport the other has already dropped. */
    [[nodiscard]] bool send(RequestKind kind, const core::TraceId& trace_id, std::uint64_t slot,
                            td_api::object_ptr<td_api::Function> function);

    /* ----- the operations themselves, each one bounded request: no log — the gate answers for a write, the read's own
       method logs once, and a profile value refused here names its field in one Warn ----- */

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    add(core::TraceId trace_id, core::UserId user_id, core::ContactDraft contact);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    remove(core::TraceId trace_id, core::UserId user_id);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    import(core::TraceId trace_id, std::vector<core::ContactDraft> contacts);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    set_blocked(core::TraceId trace_id, core::UserId user_id, bool blocked);

    /* The profile's three. Each checks its value first — Telegram's bounds, or the file a photo send would accept — and
       refuses with `invalid_operation` before one TDLib object is built. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    rename(core::TraceId trace_id, std::string username);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    write_bio(core::TraceId trace_id, std::string bio);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    upload_photo(core::TraceId trace_id, std::string path);

    /* The chat's messages: each checks its ids and its text first — a positive id, one to kMaxMessageIds of them, a
       non-empty text inside Telegram's bound — and refuses with `invalid_operation` before one TDLib object is built.
       The chat scope itself was the gate's, before the nonce. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    pin(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    remove_messages(core::TraceId trace_id, core::ChatId chat_id, std::vector<core::MessageId> ids);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    rewrite(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id, std::string text);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    forward(core::TraceId trace_id, core::ChatId from_chat_id, core::ChatId to_chat_id,
            std::vector<core::MessageId> ids);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    write(core::TraceId trace_id, core::ChatId chat_id, std::string text, core::MessageId reply_to_message_id);

    /* The account's own files: a local file put into Telegram's store, and a file Telegram holds fetched back as bytes.
       Each checks the path, the kind and the cap first — an over-cap file is refused before the request, so no byte of
       one travels — and a download's own wait is settled by the session's shared `updateFile` table. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    upload(core::TraceId trace_id, std::string path, core::channel::MediaKind kind);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    download(core::TraceId trace_id, core::FileId file_id, core::channel::MediaKind kind);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::DownloadedMedia, core::Error>>
    fetch(core::TraceId trace_id, core::FileId file_id, core::channel::MediaKind kind);

    /* The account's membership of a chat (RULE-ACCESS-08): a join and a leave name one chat, and a creation names the
       chat Telegram is about to make, so its title and its invitees are checked here first and its target stays id 0. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    join(core::TraceId trace_id, core::ChatId chat_id);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    leave(core::TraceId trace_id, core::ChatId chat_id);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    create_basic(core::TraceId trace_id, std::string title, std::vector<core::UserId> user_ids);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    create_supergroup(core::TraceId trace_id, std::string title, bool is_channel);

    /* A chat's member status (RULE-ACCESS-08): the owner is never the member, the account must administer the chat, and
       only then is the one `setChatMemberStatus` sent — a refusal logs the chat, the member and the operation and buys no
       request. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>
    moderate(core::TraceId trace_id, core::ChatId chat_id, core::UserId user_id, core::MemberModeration moderation);

    std::shared_ptr<ConfirmationGate> gate_;
    std::shared_ptr<PendingQueries> slots_;
    /* The session's one table of file completions, shared with the read side (queries/pending_downloads.hpp). */
    std::shared_ptr<PendingDownloads> downloads_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    /* Guards transport_: read on every send, cleared once by close(). */
    mutable std::mutex gate_mutex_;
    send_fn transport_;
    clock_fn clock_;
    /* The cap a profile photo's and a transfer's image file is held to, from the session's media section
       (`media.max_image_bytes`). */
    std::uint64_t max_image_bytes_ = 0;
    /* The generic transfer cap (`media.max_file_bytes`): the largest file one transfer reads or sends. */
    std::uint64_t max_file_bytes_ = 0;
    /* The husband's user id, the one member a moderation refuses, and the account's own id, which the administrator
       check names. */
    core::UserId owner_ = 0;
    std::function<core::UserId()> self_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_MANAGEMENT_CHANNEL_MANAGEMENT_HPP
