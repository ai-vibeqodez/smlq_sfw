/** @file test_management_turn.cpp The whole management path in one turn: the production tools factory over a fake
    channel half, the real ConfirmationGate over a temp SQLite audit store, the production turn pipeline and a scripted
    model — every one of the twenty tools, a proposal that executes nothing, and the owner's one answer that runs it */

#include "fakes/gate_management.hpp"
#include "test_env.hpp"
#include "tools_fixture.hpp"

#include "core/tools/executor.hpp"
#include "core/trace_id.hpp"
#include "storage/audit_store.hpp"
#include "tools/tool_executor.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace app_test = aw::smlq_sfw::app::testing;
namespace brain_test = aw::smlq_sfw::brain::testing::tooled;
namespace channel_tg = aw::smlq_sfw::channel_tg;
namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;
namespace tools = aw::smlq_sfw::tools;

namespace {

constexpr core::UserId kOwner = 424242;
constexpr core::ChatId kChat = 77;

/* The scripted model's fixed trace ids: two turns are two traces, and the audit row keeps the proposing turn's. */
constexpr std::string_view kProposalTrace = "0123456789abcdef";
constexpr std::string_view kAnswerTrace = "0123456789abcdee";

/* One spec at a time over the real executor: the production catalog of twenty is larger than the prompt's static
   exposure, and this integration case is about each tool's call path, not the retrieval metatool. */
class OneToolExecutor final : public core::IToolExecutor {
public:
    OneToolExecutor(std::shared_ptr<core::IToolExecutor> inner, core::ToolSpec spec)
        : inner_(std::move(inner)),
          spec_(std::move(spec)) {}

    [[nodiscard]] core::ToolCatalog list_tools(core::TraceId) const override {
        return core::ToolCatalog{.version = 1, .specs = {spec_}};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, aw::tpl::threading::CancellationToken cancel) override {
        co_return co_await inner_->execute(std::move(invocation), cancel);
    }
    void stop() override { inner_->stop(); }

private:
    std::shared_ptr<core::IToolExecutor> inner_;
    core::ToolSpec spec_;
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
    {"delete_messages", core::ManagementOp::delete_messages, R"({"chat_id":77,"message_ids":[5,6]})"},
    {"edit_message_text", core::ManagementOp::edit_message_text, R"({"chat_id":77,"message_id":5,"text":"new text"})"},
    {"forward_messages", core::ManagementOp::forward_messages, R"({"chat_id":78,"message_ids":[5,6]})"},
    {"create_basic_group_chat", core::ManagementOp::create_basic_group_chat, R"({"title":"Group","user_ids":[301]})"},
    {"create_supergroup_chat", core::ManagementOp::create_supergroup_chat, R"({"title":"Channel","is_channel":true})"},
    {"set_chat_member_status", core::ManagementOp::set_chat_member_status,
     R"({"chat_id":77,"user_id":301,"moderation":"ban"})"},
    {"pin_message", core::ManagementOp::pin_message, R"({"chat_id":77,"message_id":5})"},
    {"send_message", core::ManagementOp::send_message, R"({"chat_id":77,"text":"hello"})"},
    {"upload_media", core::ManagementOp::upload_media, R"({"path":"/tmp/file","kind":"photo"})"},
    {"download_media", core::ManagementOp::download_media, R"({"file_id":7,"kind":"document"})"},
    {"join_chat", core::ManagementOp::join_chat, R"({"chat_id":77})"},
    {"leave_chat", core::ManagementOp::leave_chat, R"({"chat_id":77})"},
}};

} // namespace

TEST_CASE("app: every management tool runs only after its confirmation rule, through the real gate and tool loop",
          "[app][management][RULE-ACCESS-08][e2e][E2E-ACCESS-10]") {
    for (const auto& item : kCases) {
        smlq_test::ScratchDatabase db(std::string{"management_"} + std::string{item.name});
        auto telemetry = std::make_shared<core::ITelemetry>();
        auto opened = storage::create_audit_store(db.path(), telemetry);
        REQUIRE(opened);
        auto store = std::move(*opened);

        std::uint64_t nonces = 0;
        auto gate = std::make_shared<channel_tg::ConfirmationGate>(
            store, kOwner, telemetry, [] { return core::Timestamp{std::chrono::seconds{1765000000}}; },
            [&nonces] { return core::SequentialTraceIdSource::for_index(++nonces); }, channel_tg::throttle_fn{});
        auto management = std::make_shared<app_test::GateManagement>(gate);
        auto real = tools::create_tool_executor(telemetry, nullptr, nullptr, nullptr, nullptr, {}, {}, {},
                                                tools::ManagementDeps{management});
        const auto catalog = real->list_tools({});
        const auto found =
            std::ranges::find_if(catalog.specs, [&item](const core::ToolSpec& spec) { return spec.name == item.name; });
        REQUIRE(found != catalog.specs.end());
        auto one = std::make_shared<OneToolExecutor>(real, *found);

        brain_test::Rig r;
        r.real_tools = one;
        r.husband = kOwner;
        r.confirmations = management;
        r.trace = std::make_shared<brain_test::RecordingTrace>();
        r.trace_id = std::string{kProposalTrace};
        const bool confirmed = core::requires_confirmation(item.op);

        if (confirmed) {
            /* A proposal asks and runs nothing; the answer in the same chat re-proposes the same call and runs it once. */
            r.llm->replies.push_back(
                brain_test::turn("", {brain_test::call("c1", std::string{item.name}, std::string{item.arguments})}));
            r.llm->replies.push_back(
                brain_test::turn("", {brain_test::call("c2", std::string{item.name}, std::string{item.arguments})}));
            r.llm->replies.push_back(brain_test::turn("ok", {}));
            aw::tpl::threading::CancellationTokenSource cancel;
            REQUIRE(r.run(4, cancel) == nullptr);

            REQUIRE(management->called() == std::vector<core::ManagementOp>{item.op});
            REQUIRE(management->executed().empty());
            auto pending = management->pending(std::string{kProposalTrace}, kOwner, kChat).result();
            REQUIRE(pending);
            REQUIRE(pending->has_value());
            auto claim = store->find(std::string{kProposalTrace}, std::string{kProposalTrace} + ":c1").result();
            REQUIRE(claim);
            REQUIRE_FALSE(claim->has_value());
            REQUIRE(r.trace->of(core::TurnStepKind::confirm_interrupt).size() == 1);

            r.message_text = "подтверждаю";
            r.trace_id = std::string{kAnswerTrace};
            REQUIRE(r.run(4, cancel) == nullptr);
            REQUIRE(management->called() == std::vector<core::ManagementOp>{item.op, item.op});
            REQUIRE(management->executed() == std::vector<core::ManagementOp>{item.op});
            auto after = management->pending(std::string{kProposalTrace}, kOwner, kChat).result();
            REQUIRE(after);
            REQUIRE_FALSE(after->has_value());
            auto record = store->find(std::string{kProposalTrace}, std::string{kProposalTrace} + ":c1").result();
            REQUIRE(record);
            REQUIRE(record->has_value());
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
            REQUIRE(record->value().status == core::AuditStatus::applied);
            REQUIRE(r.published().back() == "ok");
        } else {
            r.llm->replies.push_back(
                brain_test::turn("", {brain_test::call("c1", std::string{item.name}, std::string{item.arguments})}));
            r.llm->replies.push_back(brain_test::turn("ok", {}));
            aw::tpl::threading::CancellationTokenSource cancel;
            REQUIRE(r.run(4, cancel) == nullptr);

            REQUIRE(management->called() == std::vector<core::ManagementOp>{item.op});
            REQUIRE(management->executed() == std::vector<core::ManagementOp>{item.op});
            auto pending = management->pending(std::string{kProposalTrace}, kOwner, kChat).result();
            REQUIRE(pending);
            REQUIRE_FALSE(pending->has_value());
            auto record = store->find(std::string{kProposalTrace}, std::string{kProposalTrace} + ":c1").result();
            REQUIRE(record);
            REQUIRE(record->has_value());
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
            REQUIRE(record->value().status == core::AuditStatus::applied);
            REQUIRE(r.published().back() == "ok");
        }
    }
}
