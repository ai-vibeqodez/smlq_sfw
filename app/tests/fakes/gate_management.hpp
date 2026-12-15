/** @file gate_management.hpp GateManagement — a fake channel half over the real ConfirmationGate and store */

/* Hand-written guard: llvm-header-guard derives guards from include/ paths, which a header outside include/ does not
   have. */
#ifndef APP_TESTS_FAKES_GATE_MANAGEMENT_HPP
#define APP_TESTS_FAKES_GATE_MANAGEMENT_HPP

#include "management/confirmation_gate.hpp"

#include "core/channel/management.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::app::testing {

/* A fake channel management half that still goes through the real gate: every method hands its typed command to the
   gate over the temp SQLite audit store, and the action records that the operation ran. The test can then read which
   methods were called (a proposal included), which actions executed (one owner answer, never a proposal) and the real
   pending/audit rows. */
class GateManagement final : public core::IChannelManagement, public core::IConfirmationCheckpoint {
public:
    explicit GateManagement(std::shared_ptr<channel_tg::ConfirmationGate> gate)
        : gate_(std::move(gate)) {}

    [[nodiscard]] const std::vector<core::ManagementOp>& called() const { return called_; }
    [[nodiscard]] const std::vector<core::ManagementOp>& executed() const { return executed_; }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ContactInfo, core::Error>>
    get_user(core::TraceId, core::UserId) override {
        co_return core::ContactInfo{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::channel::ChatInfo, core::Error>>
    get_chat(core::TraceId, core::ChatId) override {
        co_return core::channel::ChatInfo{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::ContactInfo>, core::Error>>
    get_contacts(core::TraceId) override {
        co_return std::vector<core::ContactInfo>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
    search_public_chats(core::TraceId, std::string) override {
        co_return std::vector<core::channel::ChatInfo>{};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    add_contact(core::AddContactCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::add_contact);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    delete_contacts(core::ManagementCommand call) override {
        co_return co_await run(std::move(call), core::ManagementOp::delete_contacts);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    import_contacts(core::ImportContactsCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::import_contacts);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    block(core::ManagementCommand call) override {
        co_return co_await run(std::move(call), core::ManagementOp::block);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    unblock(core::ManagementCommand call) override {
        co_return co_await run(std::move(call), core::ManagementOp::unblock);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_username(core::SetUsernameCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::set_username);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> set_bio(core::SetBioCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::set_bio);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_profile_photo(core::SetProfilePhotoCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::set_profile_photo);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    pin_message(core::PinMessageCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::pin_message);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    delete_messages(core::DeleteMessagesCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::delete_messages);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    edit_message_text(core::EditMessageTextCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::edit_message_text);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    forward_messages(core::ForwardMessagesCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::forward_messages);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    send_message(core::SendMessageCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::send_message);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    upload_media(core::UploadMediaCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::upload_media);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    download_media(core::DownloadMediaCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::download_media);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    join_chat(core::ManagementCommand call) override {
        co_return co_await run(std::move(call), core::ManagementOp::join_chat);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    leave_chat(core::ManagementCommand call) override {
        co_return co_await run(std::move(call), core::ManagementOp::leave_chat);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    create_basic_group_chat(core::CreateBasicGroupCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::create_basic_group_chat);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    create_supergroup_chat(core::CreateSupergroupCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::create_supergroup_chat);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_member_status(core::SetChatMemberStatusCommand call) override {
        co_return co_await run(std::move(call.command), core::ManagementOp::set_chat_member_status);
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::optional<core::PendingConfirmationView>, core::Error>>
    pending(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override {
        co_return co_await gate_->pending(std::move(trace_id), actor, chat_id);
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    cancel(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override {
        co_return co_await gate_->cancel(std::move(trace_id), actor, chat_id);
    }

private:
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<channel_tg::management_answer, core::Error>>
    perform(core::ManagementOp op) {
        executed_.push_back(op);
        co_return channel_tg::management_answer{};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> run(core::ManagementCommand command,
                                                                                core::ManagementOp op) {
        called_.push_back(op);
        command.op = op;
        co_return co_await gate_->run(std::move(command), [this, op] { return perform(op); });
    }

    std::shared_ptr<channel_tg::ConfirmationGate> gate_;
    std::vector<core::ManagementOp> called_;
    std::vector<core::ManagementOp> executed_;
};

} // namespace aw::smlq_sfw::app::testing

#endif // APP_TESTS_FAKES_GATE_MANAGEMENT_HPP
