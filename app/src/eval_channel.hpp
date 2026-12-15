/** @file eval_channel.hpp the headless eval channel — an outbound recorder, an empty read side, an in-memory owner
    command half and the one tool-catalog filter */

#ifndef APP_SRC_EVAL_CHANNEL_HPP
#define APP_SRC_EVAL_CHANNEL_HPP

/* The eval has no Telegram account and no TDLib session. Its channel is this fake: the lifecycle is inert, the read
   side answers empty, and the owner-command half acknowledges a confirmed write only when the tool path says the
   owner answered. The production tool executor, pipeline, checkpoint and gate-facing rules still run above it. */

#include "core/channel/ichannel.hpp"
#include "core/channel/management.hpp"
#include "core/channel/queries.hpp"
#include "core/tools/executor.hpp"

#include <aw/tobus/event_bus.hpp>
#include <aw/tobus/subscription.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::app {

/* The one outbound message stream of the eval turn; a condition variable lets the command wait without sleeping. */
class EvalChannelControl final {
public:
    void add_reply(std::string text);
    [[nodiscard]] bool wait_reply(std::chrono::milliseconds timeout) const;
    [[nodiscard]] std::vector<std::string> replies() const;

private:
    mutable std::mutex mu_;
    mutable std::condition_variable cv_;
    std::vector<std::string> replies_;
};

/* The channel's read side: the eval is about the reply's prompt and tools, not Telegram history, so every query is
   the empty answer and changes nothing. */
class EvalQueries final : public core::channel::IChannelQueries {
public:
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
        list_chats(core::TraceId) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::vector<core::channel::HistoryMessage>, core::Error>>
        history_around(core::TraceId, core::ChatId, core::MessageId) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::vector<core::channel::HistoryMessage>, core::Error>>
        search_messages(core::TraceId, core::ChatId, std::string) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
        search_chats(core::TraceId, std::string) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::channel::AvailableReactions, core::Error>>
        available_reactions(core::TraceId, core::ChatId) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
        download_media(core::TraceId, core::FileId) override;
};

/* The owner-command half without a Telegram write: a confirmation-first operation opens a proposal; a direct one (or
   a confirmed call that names the owner's second step) applies. Nothing here reaches a session or an audit store. */
class EvalManagement final : public core::IChannelManagement, public core::IConfirmationCheckpoint {
public:
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ContactInfo, core::Error>>
        get_user(core::TraceId, core::UserId) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::channel::ChatInfo, core::Error>>
        get_chat(core::TraceId, core::ChatId) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::ContactInfo>, core::Error>>
        get_contacts(core::TraceId) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
        search_public_chats(core::TraceId, std::string) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        add_contact(core::AddContactCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        delete_contacts(core::ManagementCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        import_contacts(core::ImportContactsCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> block(core::ManagementCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> unblock(core::ManagementCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        set_username(core::SetUsernameCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> set_bio(core::SetBioCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        set_profile_photo(core::SetProfilePhotoCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        pin_message(core::PinMessageCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        delete_messages(core::DeleteMessagesCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        edit_message_text(core::EditMessageTextCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        forward_messages(core::ForwardMessagesCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        send_message(core::SendMessageCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        upload_media(core::UploadMediaCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        download_media(core::DownloadMediaCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> join_chat(core::ManagementCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        leave_chat(core::ManagementCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        create_basic_group_chat(core::CreateBasicGroupCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        create_supergroup_chat(core::CreateSupergroupCommand) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
        set_member_status(core::SetChatMemberStatusCommand) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::optional<core::PendingConfirmationView>, core::Error>> pending(core::TraceId, core::UserId,
                                                                                          core::ChatId) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>> cancel(core::TraceId, core::UserId,
                                                                                           core::ChatId) override;
};

/* The lifecycle half: subscribes in the constructor and records every outbound message until stop(). */
class EvalChannel final : public core::channel::IChannel {
public:
    EvalChannel(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<EvalChannelControl> control);
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> start() override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> stop() override;
    void stop_accepting() override;

private:
    std::shared_ptr<EvalChannelControl> control_;
    std::optional<aw::tobus::Subscription> sent_;
    bool accepting_ = true;
};

/* The catalogue filter: the eval exposes only the tools a case names, in the order the production catalog holds them,
   while every execute still goes through the production executor. */
class EvalToolExecutor final : public core::IToolExecutor {
public:
    EvalToolExecutor(std::shared_ptr<core::IToolExecutor> inner, std::vector<std::string> names);

    [[nodiscard]] core::ToolCatalog list_tools(core::TraceId trace_id) const override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, aw::tpl::threading::CancellationToken cancel) override;
    void stop() override;

private:
    std::shared_ptr<core::IToolExecutor> inner_;
    std::vector<std::string> names_;
};

/* The parts a ChannelFactory hands the graph: the inert channel, the empty read side and the in-memory owner half. */
[[nodiscard]] core::channel::ChannelParts make_eval_channel_parts(std::shared_ptr<aw::tobus::IEventBus> bus,
                                                                  std::shared_ptr<EvalChannelControl> control);

} // namespace aw::smlq_sfw::app

#endif // APP_SRC_EVAL_CHANNEL_HPP
