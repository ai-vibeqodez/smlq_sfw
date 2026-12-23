/** @file test_management_tools.cpp The twenty management tools: the catalog, every operation's typed command reach,
    the confirmation state with no nonce, the scope guard's owner-command exemption, and an id past int64 refused as an
    invalid argument */

#include "core/channel/management.hpp"
#include "core/tools/executor.hpp"
#include "core/trace_id.hpp"
#include "fakes/management.hpp"
#include "fakes/telemetry.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

namespace tools = aw::smlq_sfw::tools;
namespace core = aw::smlq_sfw::core;
namespace threading = aw::tpl::threading;
using tools::testing::FakeManagement;
using tools_test::RecordingTelemetry;

namespace {

constexpr core::ChatId kChat = 900;
constexpr core::ChatId kOtherChat = 901;
constexpr core::MessageId kMessage = 77;
constexpr core::UserId kOwner = 1000;
constexpr core::UserId kOther = 301;
constexpr std::string_view kTrace = "0123456789abcdef";

/* One executor over a fake management half — no read side, no notes, no media and no MCP — and the call the turn loop
   makes: the trace, this chat, this sender and the model's own call id. */
struct Harness {
    std::shared_ptr<FakeManagement> management = std::make_shared<FakeManagement>();
    std::shared_ptr<RecordingTelemetry> telemetry = std::make_shared<RecordingTelemetry>();
    std::shared_ptr<core::IToolExecutor> executor;

    Harness() {
        executor = tools::create_tool_executor(telemetry, nullptr, nullptr, nullptr, nullptr, {}, {}, {},
                                               tools::ManagementDeps{management});
    }

    [[nodiscard]] std::expected<core::ToolResult, core::Error> call(std::string name, std::string arguments,
                                                                    bool owner_confirmed = false) const {
        core::ToolInvocation invocation;
        invocation.trace_id = std::string{kTrace};
        invocation.chat_id = kChat;
        invocation.message_id = kMessage;
        invocation.sender_user_id = kOwner;
        invocation.call = core::ToolCall{"c1", std::move(name), std::move(arguments)};
        invocation.owner_confirmed = owner_confirmed;
        return executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    }
};

struct Case {
    std::string_view name;
    core::ManagementOp op;
    std::string_view arguments;
};

constexpr std::array<Case, 20> kCases{{
    {"add_contact", core::ManagementOp::add_contact,
     R"({"user_id":301,"phone_number":"+15550101","first_name":"Ann","last_name":"Lee"})"},
    {"delete_contacts", core::ManagementOp::delete_contacts, R"({"user_id":301})"},
    {"import_contacts", core::ManagementOp::import_contacts,
     R"({"contacts":[{"phone_number":"+15550102","first_name":"Bob"}]})"},
    {"block", core::ManagementOp::block, R"({"user_id":301})"},
    {"unblock", core::ManagementOp::unblock, R"({"user_id":301})"},
    {"set_username", core::ManagementOp::set_username, R"({"username":"valid_name"})"},
    {"set_bio", core::ManagementOp::set_bio, R"({"bio":"hello"})"},
    {"set_profile_photo", core::ManagementOp::set_profile_photo, R"({"path":"/tmp/photo.png"})"},
    {"delete_messages", core::ManagementOp::delete_messages, R"({"chat_id":900,"message_ids":[5,6]})"},
    {"edit_message_text", core::ManagementOp::edit_message_text, R"({"chat_id":900,"message_id":5,"text":"new text"})"},
    {"forward_messages", core::ManagementOp::forward_messages, R"({"chat_id":901,"message_ids":[5,6]})"},
    {"create_basic_group_chat", core::ManagementOp::create_basic_group_chat, R"({"title":"Group","user_ids":[301]})"},
    {"create_supergroup_chat", core::ManagementOp::create_supergroup_chat, R"({"title":"Channel","is_channel":true})"},
    {"set_chat_member_status", core::ManagementOp::set_chat_member_status,
     R"({"chat_id":900,"user_id":301,"moderation":"ban"})"},
    {"pin_message", core::ManagementOp::pin_message, R"({"chat_id":900,"message_id":5})"},
    {"send_message", core::ManagementOp::send_message, R"({"chat_id":900,"text":"hello","reply_to_message_id":5})"},
    {"upload_media", core::ManagementOp::upload_media, R"({"path":"/tmp/file","kind":"photo"})"},
    {"download_media", core::ManagementOp::download_media, R"({"file_id":7,"kind":"document"})"},
    {"join_chat", core::ManagementOp::join_chat, R"({"chat_id":900})"},
    {"leave_chat", core::ManagementOp::leave_chat, R"({"chat_id":900})"},
}};

} // namespace

TEST_CASE("tools: the management catalog is the twenty operations, one tool each", "[tools][management]") {
    Harness h;
    const auto catalog = h.executor->list_tools({});
    REQUIRE(catalog.version == 1);
    REQUIRE(catalog.specs.size() == 20);
    for (const auto& item : kCases) {
        const auto found =
            std::ranges::find_if(catalog.specs, [&item](const core::ToolSpec& spec) { return spec.name == item.name; });
        REQUIRE(found != catalog.specs.end());
        REQUIRE(found->parameters_json.find("maxLength") == std::string::npos);
        REQUIRE(found->parameters_json.find("minLength") == std::string::npos);
        const auto tags = static_cast<std::size_t>(std::ranges::count(found->search_text, ',')) + 1;
        REQUIRE(tags >= 3);
        REQUIRE(tags <= 4);
    }
}

TEST_CASE("tools: every management tool reaches its own typed method and keeps the turn's command fields",
          "[tools][management][RULE-ACCESS-08]") {
    Harness h;
    for (const auto& item : kCases) {
        h.management->calls.clear();
        h.management->commands.clear();
        const auto answered = h.call(std::string{item.name}, std::string{item.arguments});
        REQUIRE(answered);
        REQUIRE_FALSE(answered->is_error);
        REQUIRE(h.management->calls == std::vector<core::ManagementOp>{item.op});
        const auto& command = h.management->commands.at(0);
        REQUIRE(command.trace_id == kTrace);
        REQUIRE(command.actor == kOwner);
        REQUIRE(command.op == item.op);
        REQUIRE(command.origin_chat_id == kChat);
        REQUIRE(command.trigger_chat_id == (core::is_message_op(item.op) ? kChat : core::ChatId{0}));
        REQUIRE(command.idempotency_key == std::string{kTrace} + ":c1");
        REQUIRE_FALSE(command.owner_confirmed);
    }
}

TEST_CASE("tools: the typed command fields are the tool arguments", "[tools][management]") {
    Harness h;
    auto answered = h.call("block", R"({"user_id":301})");
    REQUIRE(answered);
    REQUIRE(h.management->commands.back().target.kind == core::ManagementTarget::Kind::user);
    REQUIRE(h.management->commands.back().target.id == kOther);

    answered = h.call("delete_messages", R"({"chat_id":900,"message_ids":[5,6]})");
    REQUIRE(answered);
    REQUIRE(h.management->commands.back().target.kind == core::ManagementTarget::Kind::chat);
    REQUIRE(h.management->commands.back().target.id == kChat);
    REQUIRE(h.management->message_ids == std::vector<core::MessageId>{5, 6});

    /* A forward is the one message operation whose target is another chat; its trigger stays this chat. */
    answered = h.call("forward_messages", R"({"chat_id":901,"message_ids":[5]})");
    REQUIRE(answered);
    REQUIRE(h.management->commands.back().target.id == kOtherChat);
    REQUIRE(h.management->commands.back().trigger_chat_id == kChat);

    answered = h.call("add_contact", R"({"user_id":301,"phone_number":"+15550101","first_name":"Ann"})");
    REQUIRE(answered);
    REQUIRE(h.management->contact.phone_number == "+15550101");
    REQUIRE(h.management->contact.first_name == "Ann");
    REQUIRE(h.management->contact.last_name.empty());

    answered = h.call("set_chat_member_status", R"({"chat_id":900,"user_id":301,"moderation":"ban"})");
    REQUIRE(answered);
    REQUIRE(h.management->user_id == kOther);
    REQUIRE(h.management->moderation == core::MemberModeration::ban);

    answered = h.call("upload_media", R"({"path":"/tmp/file","kind":"photo"})");
    REQUIRE(answered);
    REQUIRE(h.management->path == "/tmp/file");
    REQUIRE(h.management->kind == core::channel::MediaKind::photo);
}

TEST_CASE("tools: a confirmation-first call answers the checkpoint state and no nonce",
          "[tools][management][RULE-ACCESS-08]") {
    Harness h;
    const std::string nonce = "0123456789abcdef";
    h.management->response = core::ManagementResponse{.status = core::ManagementStatus::refused,
                                                      .code = "confirmation_required",
                                                      .confirmation = core::Confirmation{nonce, {}},
                                                      .media = std::nullopt};

    const auto answered = h.call("block", R"({"user_id":301})");
    REQUIRE(answered);
    REQUIRE(answered->is_error);
    REQUIRE(answered->confirmation_required);
    REQUIRE(answered->content.find(nonce) == std::string::npos);
    REQUIRE(nlohmann::json::parse(answered->content).at("code") == "confirmation_required");
    REQUIRE(h.management->calls.size() == 1);

    /* The owner's explicit answer is the pipeline's flag, handed to the same channel method; the gate decides what
       row it resumes. */
    h.management->calls.clear();
    h.management->response = core::ManagementResponse{
        .status = core::ManagementStatus::applied, .code = {}, .confirmation = std::nullopt, .media = std::nullopt};
    const auto confirmed = h.call("add_contact", R"({"user_id":301,"phone_number":"+1","first_name":"A"})", true);
    REQUIRE(confirmed);
    REQUIRE_FALSE(confirmed->is_error);
    REQUIRE(h.management->commands.back().owner_confirmed);
}

TEST_CASE("tools: management targets are the owner's command, not the read scope",
          "[tools][management][RULE-ACCESS-09]") {
    Harness h;
    /* user_id and chat_id differ from the turn's sender and chat: the owner-command gate is what authorizes them, so
       the read-scope guard must not refuse before the provider. */
    const auto blocked = h.call("block", R"({"user_id":301})");
    REQUIRE(blocked);
    REQUIRE_FALSE(blocked->is_error);
    const auto left = h.call("leave_chat", R"({"chat_id":901})");
    REQUIRE(left);
    REQUIRE_FALSE(left->is_error);
    REQUIRE(h.management->calls ==
            std::vector<core::ManagementOp>{core::ManagementOp::block, core::ManagementOp::leave_chat});
}

/* An id past int64 is no id this build can act on: read behind is_number_integer(), which is true of an unsigned too,
   it would wrap to a negative nobody wrote and reach the channel's management half as one. */
TEST_CASE("tools: a management id past int64 is an invalid argument", "[tools][management]") {
    Harness h;
    const std::array cases{
        std::pair{"delete_messages", R"({"chat_id":900,"message_ids":[5,18446744073709551615]})"},
        std::pair{"add_contact", R"({"user_id":18446744073709551615,"phone_number":"+15550101","first_name":"Ann"})"}};
    for (const auto& [name, arguments] : cases) {
        INFO(name);
        const auto answered = h.call(name, arguments);
        REQUIRE(answered);
        REQUIRE(answered->is_error);
        REQUIRE(nlohmann::json::parse(answered->content).at("code") == "tool_arguments_invalid");
    }
    /* No command reached the channel's management half. */
    REQUIRE(h.management->calls.empty());
}

TEST_CASE("tools: a build with no management half registers no management tool", "[tools][management]") {
    auto telemetry = std::make_shared<RecordingTelemetry>();
    const auto executor = tools::create_tool_executor(telemetry, nullptr, nullptr, nullptr, nullptr);
    const auto catalog = executor->list_tools({});
    REQUIRE(catalog.specs.empty());
}
