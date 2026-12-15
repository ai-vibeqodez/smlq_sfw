/** @file photo_test.cpp the photo tool's two graph cases: E2E-PHOTO-11..12 — `take_photo` over the production
    executor, the real ComfyUI client on a scripted transport, the production Telemetry and the real conversation store.
    The model, the character spec and the describer are scripted, as the catalog's setup says. */

#include "comfy_fake.hpp"
#include "fakes/channel_queries.hpp"
#include "fakes/character_spec.hpp"
#include "fakes/image_generator.hpp"
#include "harness.hpp"
#include "log_capture.hpp"
#include "test_env.hpp"

#include "core/events/messaging.hpp"
#include "core/tools/executor.hpp"
#include "core/types.hpp"
#include "storage/memory_store_factory.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tobus/subscription.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace channel = aw::smlq_sfw::core::channel;
namespace cllm = aw::smlq_sfw::core::llm;
namespace comfy = aw::smlq_sfw::infra::comfy;
namespace core = aw::smlq_sfw::core;
namespace storage = aw::smlq_sfw::infra::storage;
namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;
namespace tools = aw::smlq_sfw::tools;
namespace tel = aw::smlq_sfw::telemetry;

/* The photo cases' fixed ids: the trace the job runs under, the picture named for it under the client's output
   directory, and the description the scripted describer answers with — a line must never carry the last one. */
constexpr std::string_view kTrace = "0000000000000001";
constexpr std::string_view kDescription = "A woman in an autumn park with deep light blue eyes";
/* The sender the catalog's action names, and the contact beside him: the picture is authorised by the husband's id
   alone, so the tool is built with that id and both callers are a call away from it. */
constexpr core::UserId kHusband = 5151;
constexpr core::UserId kContact = 5152;

/* The model the cases script: the two photo side calls, and a gate the case releases once it has read the tool's
   answer — so "the answer came before any /prompt" is asserted rather than hoped for. */
struct PhotoModel final : cllm::ILLMClient {
    mutable std::mutex mu;
    std::vector<cllm::GenerateRequest> requests;
    std::atomic<bool> hold_prompt{false};
    std::atomic<bool> release_prompt{false};

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, threading::CancellationToken) override {
        {
            std::scoped_lock lock(mu);
            requests.push_back(request);
        }
        cllm::GenerateResponse response;
        if (request.response_schema == cllm::ResponseSchema::photo_prompt) {
            /* Held, the answer is the job still behind the call: no ComfyUI job is submitted until the case lets the
               engineering finish. */
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{2};
            while (hold_prompt.load() && !release_prompt.load() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            response.text = R"({"prompt":"P","negative_prompt":"N"})";
        } else if (request.response_schema == cllm::ResponseSchema::photo_verdict) {
            response.text = R"({"accepted":true,"fix":""})";
        }
        co_return response;
    }

    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest) override {
        co_return cllm::EmbeddingResponse{.model = "nomic-embed-test", .vector = {1.0F}};
    }

    [[nodiscard]] std::vector<cllm::GenerateRequest> recorded() const {
        std::scoped_lock lock(mu);
        return requests;
    }
};

/* The tool over the production executor: a real conversation store, the real ComfyUI client on the scripted transport,
   the production Telemetry, the in-process bus the photo command is read from, and the scripted model, spec and
   describer. The picture lands in the scratch tree the client's template sits in. */
struct Rig {
    /* First, so it is installed before anything logs and restored after everything else is gone. */
    smlq_test::LogCapture capture;
    smlq_test::ScratchDatabase db{"e2e_photo"};
    std::shared_ptr<tel::Telemetry> telemetry = e2e::make_telemetry();
    std::shared_ptr<core::IMemoryStore> memory;
    std::shared_ptr<tools_test::FakeQueries> queries = std::make_shared<tools_test::FakeQueries>();
    std::shared_ptr<PhotoModel> model = std::make_shared<PhotoModel>();
    std::shared_ptr<tools_test::FakeSpec> spec = std::make_shared<tools_test::FakeSpec>();
    std::shared_ptr<tools_test::FakeDescriber> describer = std::make_shared<tools_test::FakeDescriber>();
    std::shared_ptr<comfy::testing::ScriptedTransport> transport =
        std::make_shared<comfy::testing::ScriptedTransport>();
    comfy::testing::ScratchDirs dirs;
    std::shared_ptr<comfy::ComfyClient> generator;
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<core::IToolExecutor> executor;
    std::optional<aw::tobus::Subscription> photos;
    mutable std::mutex mu;
    std::vector<channel::SendPhotoCommand> commands;

    Rig() {
        auto created = storage::create_memory_store(db.path(), telemetry);
        if (!created) throw std::runtime_error("e2e: the conversation store failed: " + created.error().message);
        memory = std::move(*created);
        dirs.write_template("portrait_v1", comfy::testing::kTemplate);
        comfy::ComfyClientOptions options;
        options.endpoint = "http://comfyui:8188";
        options.workflow_dir = dirs.workflows().string();
        options.output_dir = dirs.user().string();
        auto clock = std::make_shared<comfy::testing::StepClock>(std::chrono::milliseconds{1000});
        auto seeds = std::make_shared<std::atomic<std::int64_t>>(0);
        generator = std::make_shared<comfy::ComfyClient>(
            transport, options, telemetry, [clock] { return (*clock)(); }, comfy::testing::no_sleep,
            [seeds] { return static_cast<std::uint64_t>(++*seeds); });
        executor =
            tools::create_tool_executor(telemetry, queries, bus, memory, model, {spec, generator, describer, kHusband});
        photos = bus->subscribe<channel::SendPhotoCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [this](channel::SendPhotoCommand command) -> tasks::Task<void> {
                std::scoped_lock lock(mu);
                commands.push_back(std::move(command));
                co_return;
            });
    }

    /* Whatever a case left running is ended before the fakes it runs on go away. */
    ~Rig() { executor->stop(); }

    /* One `take_photo` call, as the turn hands it to the executor: the trace, the chat and the message's sender. */
    std::expected<core::ToolResult, core::Error> call(core::UserId sender, std::string scene = "в парке",
                                                      core::MessageId message = 77) const {
        core::ToolInvocation invocation;
        invocation.trace_id = std::string{kTrace};
        invocation.chat_id = e2e::kChat;
        invocation.message_id = message;
        invocation.sender_user_id = sender;
        invocation.call = core::ToolCall{"call_1", "take_photo", nlohmann::json{{"scene", std::move(scene)}}.dump()};
        return executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    }

    /* Commands are delivered on the pool; the case reads them once the bus is quiet. */
    std::vector<channel::SendPhotoCommand> heard() {
        bus->drain().wait();
        std::scoped_lock lock(mu);
        return commands;
    }

    /* The job's end is its one Info line: every fake the job writes is read only once that line exists. */
    void settle() {
        for (auto waited = 0; waited < 2000; ++waited) {
            if (capture.any_line_contains("tools: photo ready")) return;
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        FAIL("the photo job did not end");
    }

    [[nodiscard]] double metric(std::string_view name, std::string_view labels = {}) const {
        return e2e::metric_value(telemetry->render(), name, labels);
    }

    /* The chat's newest messages in the real store: the husband's question first, her answer after it. */
    void seed_conversation() {
        const auto save = [this](core::MemoryMessage message) {
            REQUIRE(memory->save(std::string{kTrace}, message).result());
        };
        save({e2e::kChat, 76, kHusband, core::MessageDirection::incoming, "сегодня парк?",
              core::Timestamp{std::chrono::seconds{1'700'000'000}}});
        save({e2e::kChat, 77, e2e::kSelf, core::MessageDirection::outgoing, "да, в джинсах",
              core::Timestamp{std::chrono::seconds{1'700'000'060}}});
    }
};

} // namespace

/* The husband asks, and the call answers before a picture exists: `{"ok":true,"status":"rendering"}` reaches the turn,
   and only then does the job engineer the prompt, generate one picture from the template, describe it and judge it —
   the accepted picture leaving as one photo command for the channel. */
TEST_CASE("E2E-PHOTO-11 — The husband's picture request is answered at once, and the photo follows when it is ready",
          "[e2e][E2E-PHOTO-11]") {
    Rig rig;
    rig.transport->script_job();
    rig.seed_conversation();
    rig.describer->descriptions.emplace_back(kDescription);
    rig.model->hold_prompt = true;

    const auto answered = rig.call(kHusband);
    REQUIRE(answered);
    CHECK_FALSE(answered->is_error);
    CHECK(answered->content == R"({"ok":true,"status":"rendering"})");
    /* The answer came first: the job is still held behind it, so no `/prompt` has been made. */
    CHECK(rig.transport->calls().empty());
    rig.model->release_prompt = true;
    rig.settle();

    /* One photo command for the channel, with the picture the client wrote and no caption. */
    const auto heard = rig.heard();
    REQUIRE(heard.size() == 1);
    const auto& command = heard.front();
    CHECK(command.trace_id == kTrace);
    CHECK(command.chat_id == e2e::kChat);
    CHECK(command.path == (rig.dirs.user() / "photo_0000000000000001.png").string());
    CHECK_FALSE(command.caption.has_value());

    /* The picture came from the scripted ComfyUI: node 107 holds the engineered prompt, and the job's four calls are
       the ones E2E-PHOTO-01 pinned. */
    const auto calls = rig.transport->calls();
    REQUIRE(calls.size() == 4);
    const auto submission = nlohmann::json::parse(calls.front().body);
    CHECK(submission.at("prompt").at("107").at("inputs").at("text") == "P");

    /* The engineering read the character's brief and the chat's newest messages, oldest first. */
    const auto requests = rig.model->recorded();
    REQUIRE(requests.size() == 2);
    CHECK(requests.front().trace_id == kTrace);
    CHECK(requests.front().response_schema == cllm::ResponseSchema::photo_prompt);
    const auto& engineered = requests.front().messages.at(1).content;
    CHECK(engineered.contains(rig.spec->brief));
    CHECK(engineered.contains("he: сегодня парк?\nshe: да, в джинсах"));
    CHECK(requests.back().response_schema == cllm::ResponseSchema::photo_verdict);

    /* One description of the picture as ComfyUI served it, under the tool's instruction. */
    REQUIRE(rig.describer->requests.size() == 1);
    CHECK(rig.describer->requests.front().bytes == comfy::testing::png_header(1024, 1024));
    CHECK(rig.describer->requests.front().mime == "image/png");
    CHECK_FALSE(rig.describer->requests.front().prompt.empty());

    CHECK(rig.metric("tool_calls_total", R"({status="ok",tool="take_photo"})") == 1.0);
    CHECK(rig.metric("image_generation_total", R"({status="ok"})") == 1.0);

    /* One Info line for the ready picture; no line at any level carries the engineered prompt, its negative, the
       description or the path. */
    CHECK(rig.capture.count_lines_containing(spdlog::level::info,
                                             "tools: photo ready trace_id=0000000000000001 attempts=1") == 1);
    CHECK(rig.capture.count_lines_containing(
              spdlog::level::trace, "tools: photo verdict trace_id=0000000000000001 accepted=true fix=''") == 1);
    CHECK_FALSE(rig.capture.any_line_contains("P"));
    CHECK_FALSE(rig.capture.any_line_contains("N"));
    CHECK_FALSE(rig.capture.any_line_contains(kDescription));
    CHECK_FALSE(rig.capture.any_line_contains(command.path));
}

/* The gate is the sender's identity and nothing else: a contact the allowlist names and a proactive turn with no
   sender at all are each an error result the model reads — the rule named, `tool_unavailable` — and neither reaches
   the brief, a completion, ComfyUI or the describer. */
TEST_CASE(
    "E2E-PHOTO-12 — A contact's picture request, or a proactive one, is refused with the rule and nothing is made",
    "[e2e][E2E-PHOTO-12]") {
    Rig rig;
    rig.transport->script_job();
    rig.seed_conversation();

    const auto contact = rig.call(kContact);
    REQUIRE(contact);
    REQUIRE(contact->is_error);
    const auto refused = nlohmann::json::parse(contact->content);
    CHECK(refused.at("code") == "tool_unavailable");
    CHECK(refused.at("error").get<std::string>().contains("RULE-CONTENT-08"));
    const auto proactive = rig.call(core::UserId{}, "в парке", /*message=*/0);
    REQUIRE(proactive);
    REQUIRE(proactive->is_error);
    CHECK(nlohmann::json::parse(proactive->content).at("error") == refused.at("error"));

    CHECK(rig.heard().empty());
    CHECK(rig.model->recorded().empty());
    CHECK(rig.transport->calls().empty());
    CHECK(rig.describer->requests.empty());
    CHECK(rig.spec->wordings.empty());
    CHECK(rig.metric("tool_calls_total", R"({status="refused",tool="take_photo"})") == 2.0);
    CHECK(rig.metric("image_generation_total", R"({status="ok"})") == 0.0);
}
