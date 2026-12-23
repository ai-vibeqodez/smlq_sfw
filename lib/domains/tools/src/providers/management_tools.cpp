/** @file management_tools.cpp The twenty owner-command tools: one catalog entry per management write, each a thin
    command builder over the channel's typed seam, and the confirmation state the turn pipeline answers */

#include "providers/management_tools.hpp"

#include "providers/management_specs.hpp"
#include "providers/tool_json.hpp"

#include "core/json/read.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::tools {

namespace {

namespace channel = aw::smlq_sfw::core::channel;
namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;
using nlohmann::json;

constexpr std::array<std::string_view, 3> kContactKeys{"phone_number", "first_name", "last_name"};

std::optional<core::ToolResult> only(const json& arguments, std::initializer_list<std::string_view> allowed) {
    return reject_unknown_keys(arguments, std::span<const std::string_view>{allowed.begin(), allowed.size()});
}

std::expected<std::int64_t, core::ToolResult> read_int(const json& arguments, std::string_view key) {
    /* One refusal for an absent key and for a value that is not a whole number fitting int64: read through
       is_number_integer(), which is true of an unsigned too, an id past the maximum would wrap to a negative nobody
       wrote. */
    const auto value = arguments.contains(key) ? core::read_int64(arguments.at(key)) : std::nullopt;
    if (!value)
        return std::unexpected(refusal("argument '" + std::string{key} + "' must be an integer",
                                       code_name(core::ErrorCode::tool_arguments_invalid)));
    return *value;
}

std::expected<std::int64_t, core::ToolResult> read_int_or(const json& arguments, std::string_view key,
                                                          std::int64_t fallback) {
    if (!arguments.contains(key)) return fallback;
    return read_int(arguments, key);
}

std::expected<bool, core::ToolResult> read_bool_or(const json& arguments, std::string_view key, bool fallback) {
    const auto entry = arguments.find(key);
    if (entry == arguments.end()) return fallback;
    if (!entry->is_boolean())
        return std::unexpected(refusal("argument '" + std::string{key} + "' must be a boolean",
                                       code_name(core::ErrorCode::tool_arguments_invalid)));
    return entry->get<bool>();
}

std::expected<std::string, core::ToolResult> read_string_or(const json& arguments, std::string_view key,
                                                            std::string fallback) {
    if (!arguments.contains(key)) return fallback;
    return read_string(arguments, key);
}

std::expected<std::vector<std::int64_t>, core::ToolResult> read_int_array(const json& arguments, std::string_view key,
                                                                          bool required) {
    const auto entry = arguments.find(key);
    if (entry == arguments.end()) {
        if (required)
            return std::unexpected(refusal("argument '" + std::string{key} + "' is required",
                                           code_name(core::ErrorCode::tool_arguments_invalid)));
        return std::vector<std::int64_t>{};
    }
    if (!entry->is_array())
        return std::unexpected(refusal("argument '" + std::string{key} + "' must be an array",
                                       code_name(core::ErrorCode::tool_arguments_invalid)));
    std::vector<std::int64_t> values;
    values.reserve(entry->size());
    for (const auto& value : *entry) {
        const auto number = core::read_int64(value);
        if (!number)
            return std::unexpected(refusal("argument '" + std::string{key} + "' must hold integers",
                                           code_name(core::ErrorCode::tool_arguments_invalid)));
        values.push_back(*number);
    }
    return values;
}

std::expected<std::vector<core::ContactDraft>, core::ToolResult> read_contacts(const json& arguments,
                                                                               std::string_view key) {
    const auto entry = arguments.find(key);
    if (entry == arguments.end() || !entry->is_array())
        return std::unexpected(
            refusal("argument 'contacts' must be an array", code_name(core::ErrorCode::tool_arguments_invalid)));
    std::vector<core::ContactDraft> drafts;
    drafts.reserve(entry->size());
    for (const auto& item : *entry) {
        if (!item.is_object())
            return std::unexpected(
                refusal("every contact must be an object", code_name(core::ErrorCode::tool_arguments_invalid)));
        if (auto bad = reject_unknown_keys(item, kContactKeys); bad) return std::unexpected(std::move(*bad));
        auto phone = read_string(item, "phone_number");
        if (!phone) return std::unexpected(std::move(phone.error()));
        auto first = read_string(item, "first_name");
        if (!first) return std::unexpected(std::move(first.error()));
        auto last = read_string_or(item, "last_name", {});
        if (!last) return std::unexpected(std::move(last.error()));
        drafts.push_back(core::ContactDraft{
            .phone_number = std::move(*phone), .first_name = std::move(*first), .last_name = std::move(*last)});
    }
    return drafts;
}

std::expected<channel::MediaKind, core::ToolResult> read_media_kind(const json& arguments) {
    auto name = read_string_or(arguments, "kind", "document");
    if (!name) return std::unexpected(std::move(name.error()));
    if (*name == "photo") return channel::MediaKind::photo;
    if (*name == "voice") return channel::MediaKind::voice;
    if (*name == "video") return channel::MediaKind::video;
    if (*name == "document") return channel::MediaKind::document;
    if (*name == "sticker") return channel::MediaKind::sticker;
    if (*name == "video_note") return channel::MediaKind::video_note;
    return std::unexpected(refusal("argument 'kind' is not a media kind this build transfers",
                                   code_name(core::ErrorCode::tool_arguments_invalid)));
}

std::expected<core::MemberModeration, core::ToolResult> read_moderation(const json& arguments) {
    auto name = read_string(arguments, "moderation");
    if (!name) return std::unexpected(std::move(name.error()));
    if (*name == "mute") return core::MemberModeration::mute;
    if (*name == "ban") return core::MemberModeration::ban;
    return std::unexpected(
        refusal("argument 'moderation' must be mute or ban", code_name(core::ErrorCode::tool_arguments_invalid)));
}

std::string key_of(const core::ToolInvocation& invocation) {
    /* The turn's trace keeps a model's call ids from colliding across turns: the same `call_0` in two turns names two
       different retries, never one recorded audit row. */
    return invocation.trace_id + ":" + invocation.call.id;
}

core::ManagementCommand command_for(const core::ToolInvocation& invocation, core::ManagementOp op,
                                    core::ManagementTarget target) {
    core::ManagementCommand command;
    command.trace_id = invocation.trace_id;
    command.actor = invocation.sender_user_id;
    command.op = op;
    command.target = target;
    command.trigger_chat_id = core::is_message_op(op) ? invocation.chat_id : 0;
    command.origin_chat_id = invocation.chat_id;
    command.idempotency_key = key_of(invocation);
    command.owner_confirmed = invocation.owner_confirmed;
    return command;
}

core::ManagementTarget user_target(std::int64_t id) {
    return core::ManagementTarget{.kind = core::ManagementTarget::Kind::user, .id = id};
}

core::ManagementTarget chat_target(std::int64_t id) {
    return core::ManagementTarget{.kind = core::ManagementTarget::Kind::chat, .id = id};
}

core::ManagementTarget profile_target() {
    return core::ManagementTarget{.kind = core::ManagementTarget::Kind::profile, .id = 0};
}

core::ToolResult answered(const core::ManagementResponse& answer) {
    if (answer.status == core::ManagementStatus::applied) {
        if (answer.media) {
            return core::ToolResult{"", json{{"ok", true}, {"bytes", answer.media->size_bytes}}.dump(), false, false};
        }
        return core::ToolResult{"", json{{"ok", true}}.dump(), false, false};
    }
    if (answer.status == core::ManagementStatus::refused && answer.code == "confirmation_required" &&
        answer.confirmation.has_value()) {
        auto result = refusal("the operation needs the owner's confirmation", answer.code);
        result.confirmation_required = true;
        return result;
    }
    return refusal("the operation was not applied",
                   answer.code.empty() ? code_name(core::ErrorCode::invalid_operation) : answer.code);
}

class ManagementTools final : public IToolProvider {
public:
    explicit ManagementTools(std::shared_ptr<core::IChannelManagement> management)
        : management_(std::move(management)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        std::vector<CatalogEntry> entries;
        for (auto& spec : management_tool_specs())
            entries.push_back({core::ToolName::management, std::move(spec)});
        return entries;
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, json arguments, aw::tpl::threading::CancellationToken) override {
        const auto name = invocation.call.name;
        if (name == "add_contact") {
            if (auto bad = only(arguments, {"user_id", "phone_number", "first_name", "last_name"}); bad) co_return *bad;
            auto user = read_int(arguments, "user_id");
            if (!user) co_return std::move(user.error());
            auto phone = read_string(arguments, "phone_number");
            if (!phone) co_return std::move(phone.error());
            auto first = read_string(arguments, "first_name");
            if (!first) co_return std::move(first.error());
            auto last = read_string_or(arguments, "last_name", {});
            if (!last) co_return std::move(last.error());
            co_return co_await call_management([&] {
                return management_->add_contact(core::AddContactCommand{
                    command_for(invocation, core::ManagementOp::add_contact, user_target(*user)),
                    core::ContactDraft{std::move(*phone), std::move(*first), std::move(*last)}});
            });
        }
        if (name == "delete_contacts") {
            if (auto bad = only(arguments, {"user_id"}); bad) co_return *bad;
            auto user = read_int(arguments, "user_id");
            if (!user) co_return std::move(user.error());
            co_return co_await call_management([&] {
                return management_->delete_contacts(
                    command_for(invocation, core::ManagementOp::delete_contacts, user_target(*user)));
            });
        }
        if (name == "import_contacts") {
            if (auto bad = only(arguments, {"contacts"}); bad) co_return *bad;
            auto contacts = read_contacts(arguments, "contacts");
            if (!contacts) co_return std::move(contacts.error());
            co_return co_await call_management([&] {
                return management_->import_contacts(core::ImportContactsCommand{
                    command_for(invocation, core::ManagementOp::import_contacts, user_target(0)),
                    std::move(*contacts)});
            });
        }
        if (name == "block" || name == "unblock") {
            if (auto bad = only(arguments, {"user_id"}); bad) co_return *bad;
            auto user = read_int(arguments, "user_id");
            if (!user) co_return std::move(user.error());
            co_return co_await call_management([&] {
                const auto op = name == "block" ? core::ManagementOp::block : core::ManagementOp::unblock;
                auto command = command_for(invocation, op, user_target(*user));
                return name == "block" ? management_->block(std::move(command))
                                       : management_->unblock(std::move(command));
            });
        }
        if (name == "set_username") {
            if (auto bad = only(arguments, {"username"}); bad) co_return *bad;
            auto username = read_string(arguments, "username");
            if (!username) co_return std::move(username.error());
            co_return co_await call_management([&] {
                return management_->set_username(core::SetUsernameCommand{
                    command_for(invocation, core::ManagementOp::set_username, profile_target()), std::move(*username)});
            });
        }
        if (name == "set_bio") {
            if (auto bad = only(arguments, {"bio"}); bad) co_return *bad;
            auto bio = read_string(arguments, "bio");
            if (!bio) co_return std::move(bio.error());
            co_return co_await call_management([&] {
                return management_->set_bio(core::SetBioCommand{
                    command_for(invocation, core::ManagementOp::set_bio, profile_target()), std::move(*bio)});
            });
        }
        if (name == "set_profile_photo") {
            if (auto bad = only(arguments, {"path"}); bad) co_return *bad;
            auto path = read_string(arguments, "path");
            if (!path) co_return std::move(path.error());
            co_return co_await call_management([&] {
                return management_->set_profile_photo(core::SetProfilePhotoCommand{
                    command_for(invocation, core::ManagementOp::set_profile_photo, profile_target()),
                    std::move(*path)});
            });
        }
        if (name == "delete_messages" || name == "pin_message" || name == "edit_message_text" ||
            name == "forward_messages" || name == "send_message") {
            co_return co_await message_tool(invocation, name, std::move(arguments));
        }
        if (name == "set_chat_member_status") {
            if (auto bad = only(arguments, {"chat_id", "user_id", "moderation"}); bad) co_return *bad;
            auto chat = read_int(arguments, "chat_id");
            if (!chat) co_return std::move(chat.error());
            auto user = read_int(arguments, "user_id");
            if (!user) co_return std::move(user.error());
            auto moderation = read_moderation(arguments);
            if (!moderation) co_return std::move(moderation.error());
            co_return co_await call_management([&] {
                return management_->set_member_status(core::SetChatMemberStatusCommand{
                    command_for(invocation, core::ManagementOp::set_chat_member_status, chat_target(*chat)), *user,
                    *moderation});
            });
        }
        if (name == "create_basic_group_chat") {
            if (auto bad = only(arguments, {"title", "user_ids"}); bad) co_return *bad;
            auto title = read_string(arguments, "title");
            if (!title) co_return std::move(title.error());
            auto users = read_int_array(arguments, "user_ids", false);
            if (!users) co_return std::move(users.error());
            std::vector<core::UserId> members;
            members.reserve(users->size());
            for (const auto id : *users)
                members.push_back(id);
            co_return co_await call_management([&] {
                return management_->create_basic_group_chat(core::CreateBasicGroupCommand{
                    command_for(invocation, core::ManagementOp::create_basic_group_chat, chat_target(0)),
                    std::move(*title), std::move(members)});
            });
        }
        if (name == "create_supergroup_chat") {
            if (auto bad = only(arguments, {"title", "is_channel"}); bad) co_return *bad;
            auto title = read_string(arguments, "title");
            if (!title) co_return std::move(title.error());
            auto is_channel = read_bool_or(arguments, "is_channel", false);
            if (!is_channel) co_return std::move(is_channel.error());
            co_return co_await call_management([&] {
                return management_->create_supergroup_chat(core::CreateSupergroupCommand{
                    command_for(invocation, core::ManagementOp::create_supergroup_chat, chat_target(0)),
                    std::move(*title), *is_channel});
            });
        }
        if (name == "upload_media" || name == "download_media") {
            co_return co_await transfer_tool(invocation, name, std::move(arguments));
        }
        if (name == "join_chat" || name == "leave_chat") {
            if (auto bad = only(arguments, {"chat_id"}); bad) co_return *bad;
            auto chat = read_int(arguments, "chat_id");
            if (!chat) co_return std::move(chat.error());
            co_return co_await call_management([&] {
                const auto op = name == "join_chat" ? core::ManagementOp::join_chat : core::ManagementOp::leave_chat;
                auto command = command_for(invocation, op, chat_target(*chat));
                return name == "join_chat" ? management_->join_chat(std::move(command))
                                           : management_->leave_chat(std::move(command));
            });
        }
        co_return std::unexpected(
            core::Error{core::ErrorCode::tool_unknown, "no such management tool", invocation.trace_id});
    }

private:
    using handler = std::function<tasks::Task<core::ManagementResponse>()>;

    [[nodiscard]] static tasks::Task<std::expected<core::ToolResult, core::Error>> call_management(handler run) {
        co_return answered(co_await run());
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    message_tool(core::ToolInvocation invocation, std::string_view name, json arguments) {
        if (name == "delete_messages") {
            if (auto bad = only(arguments, {"chat_id", "message_ids"}); bad) co_return *bad;
            auto chat = read_int(arguments, "chat_id");
            if (!chat) co_return std::move(chat.error());
            auto ids = read_int_array(arguments, "message_ids", true);
            if (!ids) co_return std::move(ids.error());
            co_return co_await call_management([&] {
                return management_->delete_messages(core::DeleteMessagesCommand{
                    command_for(invocation, core::ManagementOp::delete_messages, chat_target(*chat)), std::move(*ids)});
            });
        }
        if (name == "pin_message") {
            if (auto bad = only(arguments, {"chat_id", "message_id"}); bad) co_return *bad;
            auto chat = read_int(arguments, "chat_id");
            if (!chat) co_return std::move(chat.error());
            auto message = read_int(arguments, "message_id");
            if (!message) co_return std::move(message.error());
            co_return co_await call_management([&] {
                return management_->pin_message(core::PinMessageCommand{
                    command_for(invocation, core::ManagementOp::pin_message, chat_target(*chat)), *message});
            });
        }
        if (name == "edit_message_text") {
            if (auto bad = only(arguments, {"chat_id", "message_id", "text"}); bad) co_return *bad;
            auto chat = read_int(arguments, "chat_id");
            if (!chat) co_return std::move(chat.error());
            auto message = read_int(arguments, "message_id");
            if (!message) co_return std::move(message.error());
            auto text = read_string(arguments, "text");
            if (!text) co_return std::move(text.error());
            co_return co_await call_management([&] {
                return management_->edit_message_text(core::EditMessageTextCommand{
                    command_for(invocation, core::ManagementOp::edit_message_text, chat_target(*chat)), *message,
                    std::move(*text)});
            });
        }
        if (name == "forward_messages") {
            if (auto bad = only(arguments, {"chat_id", "message_ids"}); bad) co_return *bad;
            auto chat = read_int(arguments, "chat_id");
            if (!chat) co_return std::move(chat.error());
            auto ids = read_int_array(arguments, "message_ids", true);
            if (!ids) co_return std::move(ids.error());
            co_return co_await call_management([&] {
                return management_->forward_messages(core::ForwardMessagesCommand{
                    command_for(invocation, core::ManagementOp::forward_messages, chat_target(*chat)),
                    std::move(*ids)});
            });
        }
        if (name == "send_message") {
            if (auto bad = only(arguments, {"chat_id", "text", "reply_to_message_id"}); bad) co_return *bad;
            auto chat = read_int(arguments, "chat_id");
            if (!chat) co_return std::move(chat.error());
            auto text = read_string(arguments, "text");
            if (!text) co_return std::move(text.error());
            auto reply = read_int_or(arguments, "reply_to_message_id", 0);
            if (!reply) co_return std::move(reply.error());
            co_return co_await call_management([&] {
                return management_->send_message(core::SendMessageCommand{
                    command_for(invocation, core::ManagementOp::send_message, chat_target(*chat)), std::move(*text),
                    *reply});
            });
        }
        co_return std::unexpected(
            core::Error{core::ErrorCode::tool_unknown, "no such message tool", invocation.trace_id});
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    transfer_tool(core::ToolInvocation invocation, std::string_view name, json arguments) {
        if (name == "upload_media") {
            if (auto bad = only(arguments, {"path", "kind"}); bad) co_return *bad;
            auto path = read_string(arguments, "path");
            if (!path) co_return std::move(path.error());
            auto kind = read_media_kind(arguments);
            if (!kind) co_return std::move(kind.error());
            co_return co_await call_management([&] {
                return management_->upload_media(core::UploadMediaCommand{
                    command_for(invocation, core::ManagementOp::upload_media, profile_target()), std::move(*path),
                    *kind});
            });
        }
        if (auto bad = only(arguments, {"file_id", "kind"}); bad) co_return *bad;
        auto file = read_int(arguments, "file_id");
        if (!file) co_return std::move(file.error());
        if (*file <= 0 || *file > std::numeric_limits<std::int32_t>::max())
            co_return refusal("argument 'file_id' is not a Telegram file handle",
                              code_name(core::ErrorCode::tool_arguments_invalid));
        auto kind = read_media_kind(arguments);
        if (!kind) co_return std::move(kind.error());
        co_return co_await call_management([&] {
            return management_->download_media(core::DownloadMediaCommand{
                command_for(invocation, core::ManagementOp::download_media, profile_target()),
                static_cast<core::FileId>(*file), *kind});
        });
    }

    std::shared_ptr<core::IChannelManagement> management_;
};

} // namespace

std::unique_ptr<IToolProvider> make_management_tools(std::shared_ptr<core::IChannelManagement> management) {
    return std::make_unique<ManagementTools>(std::move(management));
}

} // namespace aw::smlq_sfw::tools
