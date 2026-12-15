/** @file test_take_photo.cpp take_photo: the identity gate (RULE-CONTENT-08), the job that engineers, generates, judges and
    delivers, its three attempts, its codes, what it never logs, and the stop that ends a job still running */

#include "core/events/messaging.hpp"
#include "core/tools/executor.hpp"
#include "core/types.hpp"
#include "fakes/character_spec.hpp"
#include "fakes/channel_queries.hpp"
#include "fakes/image_generator.hpp"
#include "fakes/llm_client.hpp"
#include "fakes/memory_store.hpp"
#include "fakes/telemetry.hpp"
#include "log_capture.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tobus/subscription.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace tools = aw::smlq_sfw::tools;
namespace core = aw::smlq_sfw::core;
namespace channel = aw::smlq_sfw::core::channel;
namespace llm = aw::smlq_sfw::core::llm;
namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;
using tools_test::FakeDescriber;
using tools_test::FakeGenerator;
using tools_test::FakeSpec;
using tools_test::LogCapture;

namespace {

constexpr core::ChatId kChat = 424242;
constexpr core::MessageId kMessage = 77;
constexpr core::UserId kHusband = 5151;
constexpr core::UserId kContact = 5152;
constexpr std::string_view kTrace = "0123456789abcdef";

/* The executor over the scripted family and a real bus, and what the bus heard: a case drives the composition the app
   builds, so the catalog, the gate, the job and the photo command are production code. */
struct Harness {
    /* First, so it is installed before anything logs and restored after everything else is gone. */
    LogCapture capture;
    std::shared_ptr<tools_test::FakeQueries> queries = std::make_shared<tools_test::FakeQueries>();
    std::shared_ptr<tools_test::FakeMemoryStore> memory = std::make_shared<tools_test::FakeMemoryStore>();
    std::shared_ptr<tools_test::FakeLlm> llm = std::make_shared<tools_test::FakeLlm>();
    std::shared_ptr<FakeGenerator> generator = std::make_shared<FakeGenerator>();
    std::shared_ptr<FakeDescriber> describer = std::make_shared<FakeDescriber>();
    std::shared_ptr<FakeSpec> spec = std::make_shared<FakeSpec>();
    std::shared_ptr<tools_test::RecordingTelemetry> telemetry = std::make_shared<tools_test::RecordingTelemetry>();
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<core::IToolExecutor> executor;
    std::optional<aw::tobus::Subscription> photos_sub;
    std::vector<channel::SendPhotoCommand> photos;
    std::mutex mutex;

    Harness() {
        executor =
            tools::create_tool_executor(telemetry, queries, bus, memory, llm, {spec, generator, describer, kHusband});
        photos_sub = bus->subscribe<channel::SendPhotoCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [this](channel::SendPhotoCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lock(mutex);
                photos.push_back(std::move(cmd));
                co_return;
            });
    }

    /* Whatever a case left running is ended before the fakes it runs on go away. */
    ~Harness() { executor->stop(); }

    [[nodiscard]] std::expected<core::ToolResult, core::Error> call(std::string arguments, core::UserId sender,
                                                                    core::MessageId message = kMessage) const {
        core::ToolInvocation invocation;
        invocation.trace_id = std::string{kTrace};
        invocation.chat_id = kChat;
        invocation.message_id = message;
        invocation.sender_user_id = sender;
        invocation.call = core::ToolCall{"call_1", "take_photo", std::move(arguments)};
        return executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    }

    /* Commands are delivered on the pool; the case reads them once the bus is quiet. */
    [[nodiscard]] std::vector<channel::SendPhotoCommand> heard() {
        bus->drain().wait();
        std::scoped_lock lock(mutex);
        return photos;
    }

    /* The job runs on the pool once the call has answered, and it ends with exactly one line — a photo ready, a job
       failed or a job cancelled. The case waits for that line here: every fake the job runs on is read only once the
       job has written it, and the provider's own frame is gone by the destructor's stop. */
    void settle_job() {
        for (auto waited = 0; waited < 1000; ++waited) {
            for (const auto& line : capture.lines()) {
                if (line.contains("tools: photo ready") || line.contains("tools: photo job failed") ||
                    line.contains("tools: photo job cancelled") ||
                    line.contains("tools: photo job ended in an exception")) {
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        FAIL("the photo job did not end");
    }

    [[nodiscard]] std::size_t calls_with(core::ToolStatus status) const {
        std::size_t count = 0;
        for (const auto& [tool, outcome] : telemetry->calls) {
            if (tool == core::ToolName::take_photo && outcome == status) ++count;
        }
        return count;
    }
};

/* The model's two answers, as the adapter hands a schema completion back: one JSON object in `text`. */
llm::GenerateResponse object(std::string text) {
    llm::GenerateResponse answer;
    answer.text = std::move(text);
    return answer;
}

void script_prompt(Harness& h, std::string prompt, std::string negative = "text, watermark") {
    h.llm->script.emplace_back(
        object(nlohmann::json{{"prompt", std::move(prompt)}, {"negative_prompt", std::move(negative)}}.dump()));
}

void script_verdict(Harness& h, bool accepted, std::string fix = {}) {
    h.llm->script.emplace_back(object(nlohmann::json{{"accepted", accepted}, {"fix", std::move(fix)}}.dump()));
}

core::image::ImageGenerationResponse picture(int n) {
    return {.path = fmt::format("/var/lib/smlq/user/photo_{}.png", n), .bytes = fmt::format("PNG-{}", n)};
}

/* A refusal the model reads: its content is one object with the reason and the code. */
nlohmann::json content_of(const core::ToolResult& result) {
    return nlohmann::json::parse(result.content);
}

} // namespace

TEST_CASE("tools: the husband's photo request is engineered, generated, judged and delivered", "[tools]") {
    Harness h;
    /* The store answers newest first; the model reads oldest first. */
    h.memory->window = {{kChat, 77, kHusband, core::MessageDirection::incoming, "да, в джинсах", core::Timestamp{},
                         "live", core::MessageKind::text},
                        {kChat, 76, kHusband, core::MessageDirection::outgoing, "сегодня парк?", core::Timestamp{},
                         "live", core::MessageKind::text}};
    script_prompt(h, "a woman with deep light blue eyes and freckles, jeans, autumn park", "text, watermark");
    script_verdict(h, true);
    h.generator->scripted.emplace_back(picture(1));
    h.describer->descriptions.emplace_back(
        "A woman in her twenties with deep light blue eyes, freckles, jeans, in a park");

    const auto answered = h.call(R"({"scene":"она в джинсах в парке","style":"casual"})", kHusband);
    REQUIRE(answered);
    h.settle_job();
    REQUIRE_FALSE(answered->is_error);
    /* The call answers before the picture exists: the turn is told it is on its way, and never sees a byte. */
    REQUIRE(answered->content == R"({"ok":true,"status":"rendering"})");
    REQUIRE(h.heard().size() == 1);
    const auto photo = h.heard().front();
    REQUIRE(photo.trace_id == kTrace);
    REQUIRE(photo.chat_id == kChat);
    REQUIRE(photo.path == "/var/lib/smlq/user/photo_1.png");
    REQUIRE_FALSE(photo.caption.has_value());

    /* The brief is asked for with the request's wording, and the conversation is the chat's newest few messages. */
    REQUIRE(h.spec->wordings == std::vector<std::string>{"она в джинсах в парке casual"});
    REQUIRE(h.memory->recent_queries.size() == 1);
    REQUIRE(h.memory->recent_queries.front().chat_id == kChat);

    /* Two side calls: the engineering reads the brief, the conversation (oldest first, she before he) and the
       request; the verdict reads the brief, the request and the description of the picture. */
    REQUIRE(h.llm->generations.size() == 2);
    const auto& engineered = h.llm->generations.at(0);
    REQUIRE(engineered.trace_id == kTrace);
    REQUIRE(engineered.response_schema == llm::ResponseSchema::photo_prompt);
    REQUIRE(engineered.bound.has_value());
    const auto bound = engineered.bound.value_or(llm::GenerateBound{});
    REQUIRE(bound.max_tokens == 1024);
    REQUIRE(bound.retries == 1);
    const auto& engineering_text = engineered.messages.at(1).content;
    REQUIRE(engineering_text.contains(h.spec->brief));
    REQUIRE(engineering_text.contains("she: сегодня парк?\nhe: да, в джинсах"));
    REQUIRE(engineering_text.contains("scene = она в джинсах в парке; style = casual"));
    REQUIRE_FALSE(engineering_text.contains("THE PREVIOUS PICTURE"));
    const auto& judged = h.llm->generations.at(1);
    REQUIRE(judged.response_schema == llm::ResponseSchema::photo_verdict);
    REQUIRE(judged.bound.has_value());
    const auto verdict_bound = judged.bound.value_or(llm::GenerateBound{});
    REQUIRE(verdict_bound.max_tokens == 256);
    REQUIRE(verdict_bound.retries == 1);
    REQUIRE(judged.messages.at(1).content.contains(h.spec->brief));
    REQUIRE(judged.messages.at(1).content.contains("A woman in her twenties"));

    /* One picture from the one template, with the engineered prompt and a seed of the client's own; one description
       of its bytes under the tool's instruction. */
    REQUIRE(h.generator->requests.size() == 1);
    const auto& request = h.generator->requests.front();
    REQUIRE(request.trace_id == kTrace);
    REQUIRE(request.chat_id == kChat);
    REQUIRE(request.workflow == "portrait_v1");
    REQUIRE(request.prompt == "a woman with deep light blue eyes and freckles, jeans, autumn park");
    REQUIRE(request.negative_prompt == "text, watermark");
    REQUIRE_FALSE(request.seed.has_value());
    REQUIRE(h.describer->requests.size() == 1);
    REQUIRE(h.describer->requests.front().bytes == "PNG-1");
    REQUIRE(h.describer->requests.front().mime == "image/png");
    REQUIRE_FALSE(h.describer->requests.front().prompt.empty());

    REQUIRE(h.calls_with(core::ToolStatus::ok) == 1);
    REQUIRE(h.capture.line_containing(spdlog::level::info, "tools: photo ready trace_id=0123456789abcdef attempts=1") !=
            std::string{});
    /* Nothing of the picture reaches a log line at any level: not the prompt, the brief, the description, the bytes
       or the path. */
    for (const auto& line : h.capture.lines()) {
        REQUIRE_FALSE(line.contains("deep light blue"));
        REQUIRE_FALSE(line.contains("PNG-1"));
        REQUIRE_FALSE(line.contains("/var/lib/smlq/user"));
        REQUIRE_FALSE(line.contains("в джинсах"));
    }
}

TEST_CASE("tools: a rejected picture is re-engineered against what it showed, at most three times", "[tools]") {
    Harness h;
    script_prompt(h, "prompt one");
    script_verdict(h, false, "the hair is blonde; it must be dark brown");
    script_prompt(h, "prompt two, dark brown hair");
    script_verdict(h, false, "the piercing is on the wrong eyebrow");
    script_prompt(h, "prompt three, dark brown hair, right eyebrow piercing");
    script_verdict(h, true);
    for (int n = 1; n <= 3; ++n)
        h.generator->scripted.emplace_back(picture(n));
    h.describer->descriptions = {"blonde hair", "piercing on the left eyebrow",
                                 "dark brown hair, right eyebrow piercing"};

    REQUIRE(h.call(R"({"scene":"портрет крупным планом"})", kHusband));
    h.settle_job();
    /* Three pictures, three descriptions and three judgements; the one accepted is the one sent. */
    REQUIRE(h.generator->requests.size() == 3);
    REQUIRE(h.describer->requests.size() == 3);
    REQUIRE(h.llm->generations.size() == 6);
    REQUIRE(h.generator->requests.at(0).prompt == "prompt one");
    REQUIRE(h.generator->requests.at(1).prompt == "prompt two, dark brown hair");
    REQUIRE(h.generator->requests.at(2).prompt == "prompt three, dark brown hair, right eyebrow piercing");
    /* The second engineering reads the first picture's description and the correction; the first read none. */
    const auto& second = h.llm->generations.at(2).messages.at(1).content;
    REQUIRE(second.contains("THE PREVIOUS PICTURE WAS DESCRIBED AS:\nblonde hair"));
    REQUIRE(second.contains("WHAT WAS WRONG WITH IT: the hair is blonde; it must be dark brown"));
    const auto photos = h.heard();
    REQUIRE(photos.size() == 1);
    REQUIRE(photos.front().path == "/var/lib/smlq/user/photo_3.png");
    REQUIRE(h.capture.line_containing(spdlog::level::info, "attempts=3") != std::string{});
}

TEST_CASE("tools: a picture never judged the character is a code, and nothing is sent", "[tools]") {
    Harness h;
    for (int n = 1; n <= 3; ++n) {
        script_prompt(h, fmt::format("prompt {}", n));
        script_verdict(h, false, "not the character");
        h.generator->scripted.emplace_back(picture(n));
        h.describer->descriptions.emplace_back("someone else");
    }

    REQUIRE(h.call(R"({"scene":"селфи дома"})", kHusband));
    h.settle_job();
    /* Three attempts and no fourth: the bound is the job's, and each attempt was one job to the generator. */
    REQUIRE(h.generator->requests.size() == 3);
    REQUIRE(h.llm->generations.size() == 6);
    REQUIRE(h.heard().empty());
    REQUIRE(h.capture.line_containing(
                spdlog::level::err,
                "tools: photo job failed trace_id=0123456789abcdef attempts=3 code=photo_rejected") != std::string{});
    /* The correction is kept for a local Trace run, and only there: the default Info log never carries it. */
    REQUIRE(h.capture.line_containing(
                spdlog::level::trace,
                "tools: photo verdict trace_id=0123456789abcdef accepted=false fix='not the character'") !=
            std::string{});
    REQUIRE(h.capture.line_containing(spdlog::level::info, "not the character") == std::string{});
}

TEST_CASE("tools: a contact's and a proactive request are refused with RULE-CONTENT-08, and nothing is made",
          "[tools][RULE-CONTENT-08]") {
    Harness h;
    script_prompt(h, "prompt");
    h.generator->scripted.emplace_back(picture(1));

    /* The sender's identity is the whole authorisation, whatever the text asks for: a contact's request and a turn
       with no sender at all are refused with the rule named, and neither reaches the brief, the model or the
       generator. */
    for (const auto sender : {kContact, core::UserId{}}) {
        const auto answered = h.call(R"({"scene":"селфи"})", sender, /*message=*/0);
        REQUIRE(answered);
        REQUIRE(answered->is_error);
        const auto content = content_of(*answered);
        REQUIRE(content.at("code") == "tool_unavailable");
        REQUIRE(content.at("error").get<std::string>().contains("RULE-CONTENT-08"));
    }
    REQUIRE(h.spec->wordings.empty());
    REQUIRE(h.llm->generations.empty());
    REQUIRE(h.generator->requests.empty());
    REQUIRE(h.heard().empty());
    REQUIRE(h.calls_with(core::ToolStatus::refused) == 2);
    REQUIRE(h.capture.line_containing(spdlog::level::err, "tools: photo job failed") == std::string{});

    /* The same words from the husband are a picture. */
    script_verdict(h, true);
    h.describer->descriptions.emplace_back("the character");
    REQUIRE(h.call(R"({"scene":"селфи"})", kHusband));
    h.settle_job();
    REQUIRE(h.generator->requests.size() == 1);
    REQUIRE(h.heard().size() == 1);
}

TEST_CASE("tools: a generator failure is one code and no message, and nothing is retried", "[tools]") {
    Harness h;
    script_prompt(h, "prompt");
    h.generator->scripted.emplace_back(std::unexpected(
        core::Error{core::ErrorCode::comfy_job_fail, "ComfyUI reported the job failed", std::string{kTrace}}));

    const auto answered = h.call(R"({"scene":"у моря"})", kHusband);
    REQUIRE(answered);
    h.settle_job();
    /* The call had already said yes; the job's own outcome is a code in the log and no photo command. The generator's
       failure is final for the job — a second job would be a second picture — so no verdict is asked and nothing is
       described. */
    REQUIRE(h.generator->requests.size() == 1);
    REQUIRE(h.describer->requests.empty());
    REQUIRE(h.llm->generations.size() == 1);
    REQUIRE(h.heard().empty());
    REQUIRE(h.capture.line_containing(
                spdlog::level::err,
                "tools: photo job failed trace_id=0123456789abcdef attempts=1 code=comfy_job_fail") != std::string{});
}

TEST_CASE("tools: a model that cannot engineer the prompt ends the job before any picture", "[tools]") {
    Harness h;
    h.llm->script.emplace_back(
        std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "no response", std::string{kTrace}}));
    h.generator->scripted.emplace_back(picture(1));

    REQUIRE(h.call(R"({"scene":"у моря"})", kHusband));
    h.settle_job();
    REQUIRE(h.generator->requests.empty());
    REQUIRE(h.heard().empty());
    REQUIRE(h.capture.line_containing(
                spdlog::level::err,
                "tools: photo job failed trace_id=0123456789abcdef attempts=1 code=llm_unavailable") != std::string{});
}

TEST_CASE("tools: a picture the describer cannot answer for is sent as generated", "[tools]") {
    Harness h;
    script_prompt(h, "prompt");
    h.generator->scripted.emplace_back(picture(1));
    h.describer->failure = core::Error{core::ErrorCode::vision_fail, "no answer", std::string{kTrace}};

    REQUIRE(h.call(R"({"scene":"у моря"})", kHusband));
    h.settle_job();
    /* The check is the picture's quality gate, not a condition for sending one: with no description there is nothing
       to judge, so no verdict is asked and the picture goes out. */
    REQUIRE(h.llm->generations.size() == 1);
    REQUIRE(h.heard().size() == 1);
    REQUIRE(h.capture.line_containing(spdlog::level::warn, "tools: photo not described trace_id=0123456789abcdef") !=
            std::string{});
}

TEST_CASE("tools: a scene the schema refuses starts no job, and the catalog states the tool", "[tools]") {
    Harness h;
    const auto catalog = h.executor->list_tools({});
    REQUIRE(catalog.specs.size() == 8);
    const core::ToolSpec* spec = nullptr;
    for (const auto& entry : catalog.specs) {
        if (entry.name == "take_photo") spec = &entry;
    }
    REQUIRE(spec != nullptr);
    /* The delay is stated where the model reads it, and the range is enforced by the tool rather than carried in the
       schema as a `maxLength`, which the schema-to-grammar conversion can refuse. */
    REQUIRE(spec->description.contains("одну-две минуты"));
    REQUIRE_FALSE(spec->search_text.empty());
    const auto parameters = nlohmann::json::parse(spec->parameters_json);
    REQUIRE(parameters.at("required") == nlohmann::json{"scene"});
    REQUIRE(parameters.at("properties").at("style").at("enum") ==
            nlohmann::json::array({"casual", "portrait", "romantic"}));

    const std::string long_scene(601, 'a');
    for (const auto* arguments : {R"({"scene":"у моря","zoom":"2x"})", R"({"style":"portrait"})", R"({"scene":""})",
                                  R"({"scene":42})", R"({"scene":"у моря","style":"noir"})"}) {
        const auto answered = h.call(arguments, kHusband);
        REQUIRE(answered);
        REQUIRE(answered->is_error);
        REQUIRE(content_of(*answered).at("code") == "tool_arguments_invalid");
    }
    const auto too_long = h.call(nlohmann::json{{"scene", long_scene}}.dump(), kHusband);
    REQUIRE(too_long);
    REQUIRE(too_long->is_error);
    REQUIRE(h.spec->wordings.empty());
    REQUIRE(h.generator->requests.empty());
    REQUIRE(h.heard().empty());
}

TEST_CASE("tools: take_photo is registered only with its whole family", "[tools]") {
    const auto size_with = [](tools::PhotoDeps photo) {
        const auto executor = tools::create_tool_executor(
            std::make_shared<core::ITelemetry>(), std::make_shared<tools_test::FakeQueries>(),
            std::make_shared<aw::tobus::InProcessBus>(), std::make_shared<tools_test::FakeMemoryStore>(),
            std::make_shared<tools_test::FakeLlm>(), std::move(photo));
        const auto catalog = executor->list_tools({});
        executor->stop();
        return catalog.specs.size();
    };
    const auto generator = std::make_shared<FakeGenerator>();
    const auto describer = std::make_shared<FakeDescriber>();
    const auto spec = std::make_shared<FakeSpec>();
    REQUIRE(size_with({}) == 7);
    REQUIRE(size_with({spec, generator, nullptr, kHusband}) == 7);
    REQUIRE(size_with({nullptr, generator, describer, kHusband}) == 7);
    REQUIRE(size_with({spec, nullptr, describer, kHusband}) == 7);
    REQUIRE(size_with({spec, generator, describer, kHusband}) == 8);
}

TEST_CASE("tools: stop ends a job still rendering, and nothing is sent for it", "[tools]") {
    Harness h;
    script_prompt(h, "prompt");
    h.generator->hangs = true;

    const auto answered = h.call(R"({"scene":"у моря"})", kHusband);
    REQUIRE(answered);
    /* The render outlives the call; the stop is the root's shutdown step, and it returns only once the job is gone.
       Nothing before the generator's wait observes the token, so the job always reaches the generator first. */
    const auto started = std::chrono::steady_clock::now();
    h.executor->stop();
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::seconds{5});
    REQUIRE(h.generator->requests.size() == 1);
    REQUIRE(h.heard().empty());
    REQUIRE(h.capture.line_containing(spdlog::level::debug, "tools: photo job cancelled trace_id=0123456789abcdef") !=
            std::string{});
    /* The second stop — the destructor's — finds nothing and is harmless. */
    h.executor->stop();
}
