/** @file eval_channel.cpp the headless eval channel, its empty reads, its in-memory owner half and its catalog filter */

#include "eval_channel.hpp"

#include "core/events/messaging.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::app {

namespace tasks = aw::tpl::threading::tasks;
namespace channel = aw::smlq_sfw::core::channel;
namespace core = aw::smlq_sfw::core;

namespace {

core::ManagementResponse management_answer(core::ManagementOp op, bool owner_confirmed) {
    if (!owner_confirmed && core::requires_confirmation(op)) {
        return core::ManagementResponse{.status = core::ManagementStatus::refused,
                                        .code = "confirmation_required",
                                        .confirmation = core::Confirmation{},
                                        .media = std::nullopt};
    }
    return core::ManagementResponse{
        .status = core::ManagementStatus::applied, .code = {}, .confirmation = std::nullopt, .media = std::nullopt};
}

} // namespace

void EvalChannelControl::add_reply(std::string text) {
    {
        std::scoped_lock lock(mu_);
        replies_.push_back(std::move(text));
    }
    cv_.notify_all();
}

bool EvalChannelControl::wait_reply(std::chrono::milliseconds timeout) const {
    std::unique_lock lock(mu_);
    return cv_.wait_for(lock, timeout, [this] { return !replies_.empty(); });
}

std::vector<std::string> EvalChannelControl::replies() const {
    std::scoped_lock lock(mu_);
    return replies_;
}

tasks::Task<std::expected<std::vector<channel::ChatInfo>, core::Error>> EvalQueries::list_chats(core::TraceId) {
    co_return std::vector<channel::ChatInfo>{};
}

tasks::Task<std::expected<std::vector<channel::HistoryMessage>, core::Error>>
EvalQueries::history_around(core::TraceId, core::ChatId, core::MessageId) {
    co_return std::vector<channel::HistoryMessage>{};
}

tasks::Task<std::expected<std::vector<channel::HistoryMessage>, core::Error>>
EvalQueries::search_messages(core::TraceId, core::ChatId, std::string) {
    co_return std::vector<channel::HistoryMessage>{};
}

tasks::Task<std::expected<std::vector<channel::ChatInfo>, core::Error>> EvalQueries::search_chats(core::TraceId,
                                                                                                  std::string) {
    co_return std::vector<channel::ChatInfo>{};
}

tasks::Task<std::expected<channel::AvailableReactions, core::Error>> EvalQueries::available_reactions(core::TraceId,
                                                                                                      core::ChatId) {
    co_return channel::AvailableReactions{};
}

tasks::Task<std::expected<std::string, core::Error>> EvalQueries::download_media(core::TraceId, core::FileId) {
    co_return std::string{};
}

tasks::Task<std::expected<core::ContactInfo, core::Error>> EvalManagement::get_user(core::TraceId, core::UserId) {
    co_return core::ContactInfo{};
}

tasks::Task<std::expected<channel::ChatInfo, core::Error>> EvalManagement::get_chat(core::TraceId, core::ChatId) {
    co_return channel::ChatInfo{};
}

tasks::Task<std::expected<std::vector<core::ContactInfo>, core::Error>> EvalManagement::get_contacts(core::TraceId) {
    co_return std::vector<core::ContactInfo>{};
}

tasks::Task<std::expected<std::vector<channel::ChatInfo>, core::Error>>
EvalManagement::search_public_chats(core::TraceId, std::string) {
    co_return std::vector<channel::ChatInfo>{};
}

tasks::Task<core::ManagementResponse> EvalManagement::add_contact(core::AddContactCommand call) {
    co_return management_answer(core::ManagementOp::add_contact, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::delete_contacts(core::ManagementCommand call) {
    co_return management_answer(core::ManagementOp::delete_contacts, call.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::import_contacts(core::ImportContactsCommand call) {
    co_return management_answer(core::ManagementOp::import_contacts, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::block(core::ManagementCommand call) {
    co_return management_answer(core::ManagementOp::block, call.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::unblock(core::ManagementCommand call) {
    co_return management_answer(core::ManagementOp::unblock, call.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::set_username(core::SetUsernameCommand call) {
    co_return management_answer(core::ManagementOp::set_username, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::set_bio(core::SetBioCommand call) {
    co_return management_answer(core::ManagementOp::set_bio, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::set_profile_photo(core::SetProfilePhotoCommand call) {
    co_return management_answer(core::ManagementOp::set_profile_photo, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::pin_message(core::PinMessageCommand call) {
    co_return management_answer(core::ManagementOp::pin_message, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::delete_messages(core::DeleteMessagesCommand call) {
    co_return management_answer(core::ManagementOp::delete_messages, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::edit_message_text(core::EditMessageTextCommand call) {
    co_return management_answer(core::ManagementOp::edit_message_text, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::forward_messages(core::ForwardMessagesCommand call) {
    co_return management_answer(core::ManagementOp::forward_messages, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::send_message(core::SendMessageCommand call) {
    co_return management_answer(core::ManagementOp::send_message, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::upload_media(core::UploadMediaCommand call) {
    co_return management_answer(core::ManagementOp::upload_media, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::download_media(core::DownloadMediaCommand call) {
    co_return management_answer(core::ManagementOp::download_media, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::join_chat(core::ManagementCommand call) {
    co_return management_answer(core::ManagementOp::join_chat, call.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::leave_chat(core::ManagementCommand call) {
    co_return management_answer(core::ManagementOp::leave_chat, call.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::create_basic_group_chat(core::CreateBasicGroupCommand call) {
    co_return management_answer(core::ManagementOp::create_basic_group_chat, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::create_supergroup_chat(core::CreateSupergroupCommand call) {
    co_return management_answer(core::ManagementOp::create_supergroup_chat, call.command.owner_confirmed);
}
tasks::Task<core::ManagementResponse> EvalManagement::set_member_status(core::SetChatMemberStatusCommand call) {
    co_return management_answer(core::ManagementOp::set_chat_member_status, call.command.owner_confirmed);
}

tasks::Task<std::expected<std::optional<core::PendingConfirmationView>, core::Error>>
EvalManagement::pending(core::TraceId, core::UserId, core::ChatId) {
    co_return std::optional<core::PendingConfirmationView>{};
}

tasks::Task<std::expected<bool, core::Error>> EvalManagement::cancel(core::TraceId, core::UserId, core::ChatId) {
    co_return false;
}

EvalChannel::EvalChannel(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<EvalChannelControl> control)
    : control_(std::move(control)) {
    sent_ = bus->subscribe<core::channel::SendMessageCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [this](core::channel::SendMessageCommand command) -> tasks::Task<void> {
            if (accepting_) control_->add_reply(std::move(command.message.text));
            co_return;
        });
}

tasks::Task<void> EvalChannel::start() {
    co_return;
}

tasks::Task<void> EvalChannel::stop() {
    sent_.reset();
    co_return;
}

void EvalChannel::stop_accepting() {
    accepting_ = false;
}

EvalToolExecutor::EvalToolExecutor(std::shared_ptr<core::IToolExecutor> inner, std::vector<std::string> names)
    : inner_(std::move(inner)),
      names_(std::move(names)) {}

core::ToolCatalog EvalToolExecutor::list_tools(core::TraceId trace_id) const {
    auto catalog = inner_->list_tools(trace_id);
    std::vector<core::ToolSpec> exposed;
    for (auto& spec : catalog.specs) {
        if (std::ranges::find(names_, spec.name) != names_.end()) exposed.push_back(std::move(spec));
    }
    catalog.specs = std::move(exposed);
    return catalog;
}

tasks::Task<std::expected<core::ToolResult, core::Error>>
EvalToolExecutor::execute(core::ToolInvocation invocation, aw::tpl::threading::CancellationToken cancel) {
    co_return co_await inner_->execute(std::move(invocation), cancel);
}

void EvalToolExecutor::stop() {
    if (inner_) inner_->stop();
}

channel::ChannelParts make_eval_channel_parts(std::shared_ptr<aw::tobus::IEventBus> bus,
                                              std::shared_ptr<EvalChannelControl> control) {
    auto management = std::make_shared<EvalManagement>();
    return channel::ChannelParts{std::make_unique<EvalChannel>(std::move(bus), std::move(control)),
                                 std::make_shared<EvalQueries>(), management, management};
}

} // namespace aw::smlq_sfw::app
