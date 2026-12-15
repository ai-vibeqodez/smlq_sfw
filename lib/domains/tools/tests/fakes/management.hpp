/** @file management.hpp FakeManagement — test support, never public */

/* Hand-written guard: llvm-header-guard derives guards from include/ paths, which a header outside include/ does not
   have. */
#ifndef TOOLS_TESTS_FAKES_MANAGEMENT_HPP
#define TOOLS_TESTS_FAKES_MANAGEMENT_HPP

#include "core/channel/management.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::tools::testing {

/* A scripted management half: every write records its operation and typed command and answers the configured
   `response`, and the method-specific fields are kept so a case can pin what the tool built. The four reads answer
   empty; no test here is about them. */
class FakeManagement final : public core::IChannelManagement {
public:
    core::ManagementResponse response{
        .status = core::ManagementStatus::applied, .code = {}, .confirmation = std::nullopt, .media = std::nullopt};
    std::vector<core::ManagementOp> calls;
    std::vector<core::ManagementCommand> commands;
    core::ContactDraft contact;
    std::vector<core::ContactDraft> contacts;
    std::string text;
    std::string title;
    std::string username;
    std::string bio;
    std::string path;
    core::FileId file_id = 0;
    core::channel::MediaKind kind = core::channel::MediaKind::document;
    core::MessageId message_id = 0;
    core::MessageId reply_to = 0;
    std::vector<core::MessageId> message_ids;
    std::vector<core::UserId> user_ids;
    core::UserId user_id = 0;
    bool is_channel = false;
    core::MemberModeration moderation = core::MemberModeration::mute;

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
        record(core::ManagementOp::add_contact, call.command);
        contact = std::move(call.contact);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    delete_contacts(core::ManagementCommand call) override {
        record(core::ManagementOp::delete_contacts, call);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    import_contacts(core::ImportContactsCommand call) override {
        record(core::ManagementOp::import_contacts, call.command);
        contacts = std::move(call.contacts);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    block(core::ManagementCommand call) override {
        record(core::ManagementOp::block, call);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    unblock(core::ManagementCommand call) override {
        record(core::ManagementOp::unblock, call);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_username(core::SetUsernameCommand call) override {
        record(core::ManagementOp::set_username, call.command);
        username = std::move(call.username);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> set_bio(core::SetBioCommand call) override {
        record(core::ManagementOp::set_bio, call.command);
        bio = std::move(call.bio);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_profile_photo(core::SetProfilePhotoCommand call) override {
        record(core::ManagementOp::set_profile_photo, call.command);
        path = std::move(call.path);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    pin_message(core::PinMessageCommand call) override {
        record(core::ManagementOp::pin_message, call.command);
        message_id = call.message_id;
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    delete_messages(core::DeleteMessagesCommand call) override {
        record(core::ManagementOp::delete_messages, call.command);
        message_ids = std::move(call.message_ids);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    edit_message_text(core::EditMessageTextCommand call) override {
        record(core::ManagementOp::edit_message_text, call.command);
        message_id = call.message_id;
        text = std::move(call.text);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    forward_messages(core::ForwardMessagesCommand call) override {
        record(core::ManagementOp::forward_messages, call.command);
        message_ids = std::move(call.message_ids);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    send_message(core::SendMessageCommand call) override {
        record(core::ManagementOp::send_message, call.command);
        text = std::move(call.text);
        reply_to = call.reply_to_message_id;
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    upload_media(core::UploadMediaCommand call) override {
        record(core::ManagementOp::upload_media, call.command);
        path = std::move(call.path);
        kind = call.kind;
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    download_media(core::DownloadMediaCommand call) override {
        record(core::ManagementOp::download_media, call.command);
        file_id = call.file_id;
        kind = call.kind;
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    join_chat(core::ManagementCommand call) override {
        record(core::ManagementOp::join_chat, call);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    leave_chat(core::ManagementCommand call) override {
        record(core::ManagementOp::leave_chat, call);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    create_basic_group_chat(core::CreateBasicGroupCommand call) override {
        record(core::ManagementOp::create_basic_group_chat, call.command);
        title = std::move(call.title);
        user_ids = std::move(call.user_ids);
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    create_supergroup_chat(core::CreateSupergroupCommand call) override {
        record(core::ManagementOp::create_supergroup_chat, call.command);
        title = std::move(call.title);
        is_channel = call.is_channel;
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    set_member_status(core::SetChatMemberStatusCommand call) override {
        record(core::ManagementOp::set_chat_member_status, call.command);
        user_id = call.user_id;
        moderation = call.moderation;
        co_return response;
    }

private:
    void record(core::ManagementOp op, const core::ManagementCommand& command) {
        calls.push_back(op);
        commands.push_back(command);
    }
};

} // namespace aw::smlq_sfw::tools::testing

#endif // TOOLS_TESTS_FAKES_MANAGEMENT_HPP
