/** @file test_record_audio.cpp record_audio: the identity gate (RULE-CONTENT-08), the text bound before any synthesis,
    the one command a note leaves as, the failure that is a code and never a message, and what never reaches a log */

#include "core/events/messaging.hpp"
#include "core/tools/executor.hpp"
#include "core/types.hpp"
#include "fakes/channel_queries.hpp"
#include "fakes/llm_client.hpp"
#include "fakes/memory_store.hpp"
#include "fakes/telemetry.hpp"
#include "fakes/tts_client.hpp"
#include "log_capture.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tobus/subscription.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>
#include <nlohmann/json.hpp>
#include <spdlog/common.h>

#include <atomic>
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
namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;
using tools_test::FakeLlm;
using tools_test::FakeMemoryStore;
using tools_test::FakeQueries;
using tools_test::FakeTts;
using tools_test::LogCapture;
using tools_test::RecordingTelemetry;

namespace {

constexpr core::ChatId kChat = 424242;
constexpr core::MessageId kMessage = 77;
constexpr core::UserId kHusband = 5151;
constexpr core::UserId kContact = 5152;
constexpr std::string_view kTrace = "0123456789abcdef";
/* The section's text bound, as the root hands it to the tool. */
constexpr std::uint32_t kMaxChars = 1000;
/* The words no log line could carry by accident: eleven code points. */
constexpr std::string_view kText = "привет, как дела?";
/* The note the synthesizer answers with: bytes no line could carry either. */
constexpr std::string_view kNote = "OggS-the-note";
/* The call's deadline as the turn loop hands it: the executor enforces whatever it finds. */
constexpr std::chrono::milliseconds kCallDeadline{10'000};

/* The executor over the scripted synthesizer and a real bus, and what the bus heard: a case drives the composition
   the app builds, so the catalog, the gate and the command are production code. A case's own synthesizer takes the
   scripted one's place. */
struct Harness {
    /* First, so it is installed before anything logs and restored after everything else is gone. */
    LogCapture capture;
    std::shared_ptr<FakeQueries> queries = std::make_shared<FakeQueries>();
    std::shared_ptr<FakeMemoryStore> memory = std::make_shared<FakeMemoryStore>();
    std::shared_ptr<FakeLlm> llm = std::make_shared<FakeLlm>();
    std::shared_ptr<FakeTts> tts = std::make_shared<FakeTts>();
    /* The synthesizer the executor is built over: the scripted one above, or the case's own. */
    std::shared_ptr<core::media::ITTSClient> speech;
    std::shared_ptr<RecordingTelemetry> telemetry = std::make_shared<RecordingTelemetry>();
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<core::IToolExecutor> executor;
    std::optional<aw::tobus::Subscription> voices_sub;
    std::vector<channel::SendVoiceCommand> voices;
    std::mutex mutex;

    explicit Harness(core::UserId husband = kHusband, std::uint32_t max_chars = kMaxChars,
                     std::shared_ptr<core::media::ITTSClient> synthesizer = {})
        : speech(synthesizer ? std::move(synthesizer) : tts) {
        executor = tools::create_tool_executor(telemetry, queries, bus, memory, llm, {}, {speech, max_chars, husband});
        voices_sub = bus->subscribe<channel::SendVoiceCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [this](channel::SendVoiceCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lock(mutex);
                voices.push_back(std::move(cmd));
                co_return;
            });
    }

    /* The executor stops first — it is the last publisher of a command — and the bus is drained after it: a delivery
       still running on the pool is finished before the vectors it writes into are gone, so a case that never asked
       what the bus heard still tears down in order. */
    ~Harness() {
        executor->stop();
        bus->drain().wait();
    }

    [[nodiscard]] std::expected<core::ToolResult, core::Error>
    call(std::string arguments, core::UserId sender, core::MessageId message = kMessage,
         std::chrono::milliseconds timeout = kCallDeadline) const {
        core::ToolInvocation invocation;
        invocation.trace_id = std::string{kTrace};
        invocation.chat_id = kChat;
        invocation.message_id = message;
        invocation.sender_user_id = sender;
        invocation.timeout = timeout;
        invocation.call = core::ToolCall{"call_1", "record_audio", std::move(arguments)};
        return executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    }

    /* The husband's call with the case's words. */
    [[nodiscard]] std::expected<core::ToolResult, core::Error> say(std::string text = std::string{kText}) const {
        return call(nlohmann::json{{"text", std::move(text)}}.dump(), kHusband);
    }

    /* Commands are delivered on the pool; the case reads them once the bus is quiet. */
    [[nodiscard]] std::vector<channel::SendVoiceCommand> heard() {
        bus->drain().wait();
        std::scoped_lock lock(mutex);
        return voices;
    }

    [[nodiscard]] std::size_t calls_with(core::ToolStatus status) const {
        std::size_t count = 0;
        for (const auto& [tool, outcome] : telemetry->calls) {
            if (tool == core::ToolName::record_audio && outcome == status) ++count;
        }
        return count;
    }
};

/* A refusal the model reads: its content is one object with the reason and the code. */
nlohmann::json content_of(const core::ToolResult& result) {
    return nlohmann::json::parse(result.content);
}

/* The spec of `record_audio` in the executor's catalog; one with an empty name when the tool is not registered. */
core::ToolSpec spec_of(const std::shared_ptr<core::IToolExecutor>& executor) {
    for (const auto& spec : executor->list_tools("0123456789abcdef").specs) {
        if (spec.name == "record_audio") return spec;
    }
    return {};
}

} // namespace

/* The husband's words go to the synthesizer as they are — the configured voice and pace, nothing of the caller —
   and the note that comes back leaves as one voice command carrying the words for the record and the bytes for the
   chat; the call answers once the command is on the bus. */
TEST_CASE("tools: the husband's request is synthesized once and published to the channel as a voice note",
          "[tools][record_audio][E2E-VOICE-07]") {
    Harness h;
    h.tts->notes.emplace_back(kNote);

    const auto answered = h.say();

    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(answered->content == R"({"ok":true})");
    REQUIRE(h.tts->requests.size() == 1);
    CHECK(h.tts->requests.front().trace_id == kTrace);
    CHECK(h.tts->requests.front().text == kText);
    CHECK(h.tts->requests.front().voice.empty());
    CHECK(h.tts->requests.front().speed == 1.0);
    const auto heard = h.heard();
    REQUIRE(heard.size() == 1);
    const auto& command = heard.front();
    CHECK(command.trace_id == kTrace);
    CHECK(command.chat_id == kChat);
    CHECK(command.text == kText);
    CHECK(command.audio == kNote);
    REQUIRE(h.calls_with(core::ToolStatus::ok) == 1);

    /* The catalog carries the tool with the section's bound stated where the model reads it. */
    const auto spec = spec_of(h.executor);
    REQUIRE(spec.name == "record_audio");
    CHECK(spec.parameters_json.contains("1–1000"));
    CHECK_FALSE(spec.description.empty());
}

/* The same gate as the photo's, and for the same reason: whether words are hers to say is not the tool's to judge,
   so nobody but the husband reaches the synthesizer. A contact's call and a proactive one are each a result the
   model reads — the rule named, `tool_unavailable` — and nothing is synthesized or published. */
TEST_CASE(
    "tools: a contact's and a proactive record_audio request are refused with RULE-CONTENT-08, and nothing is made",
    "[tools][record_audio][RULE-CONTENT-08][E2E-VOICE-08]") {
    Harness h;

    const auto contact = h.call(R"({"text":"привет"})", kContact);
    REQUIRE(contact);
    REQUIRE(contact->is_error);
    CHECK(content_of(*contact).at("error") ==
          "RULE-CONTENT-08: a voice note is recorded for the husband alone — never for "
          "a contact, never on her own initiative");
    CHECK(content_of(*contact).at("code") == "tool_unavailable");
    const auto proactive = h.call(R"({"text":"привет"})", core::UserId{}, core::MessageId{});
    REQUIRE(proactive);
    REQUIRE(proactive->is_error);
    CHECK(content_of(*proactive).at("error") == content_of(*contact).at("error"));

    REQUIRE(h.tts->requests.empty());
    REQUIRE(h.heard().empty());
    REQUIRE(h.calls_with(core::ToolStatus::refused) == 2);
}

/* The bound is the synthesizer's, checked by the tool first so the refusal is the model's to read and no connection
   is opened for it: a text past `voice.max_chars`, one of nothing but whitespace, no text at all, a key the schema
   does not name. */
TEST_CASE("tools: an over-long text is refused before synthesis, and so is one of nothing",
          "[tools][record_audio][E2E-VOICE-09]") {
    Harness h{kHusband, 8};

    const auto over = h.say("привет, как дела?");
    REQUIRE(over);
    REQUIRE(over->is_error);
    CHECK(content_of(*over).at("error") == "the text is 1–8 characters and no more");
    CHECK(content_of(*over).at("code") == "tool_arguments_invalid");
    SECTION("nothing but whitespace") {
        const auto blank = h.say(" \t\n");
        REQUIRE(blank);
        REQUIRE(blank->is_error);
        CHECK(content_of(*blank).at("code") == "tool_arguments_invalid");
    }
    SECTION("no text at all") {
        const auto none = h.call(R"({"text":""})", kHusband);
        REQUIRE(none);
        REQUIRE(none->is_error);
    }
    SECTION("a key the schema does not name") {
        const auto extra = h.call(R"({"text":"привет","voice":"x"})", kHusband);
        REQUIRE(extra);
        REQUIRE(extra->is_error);
        CHECK(content_of(*extra).at("error") == "the argument 'voice' is not one this tool takes");
    }
    SECTION("a text of exactly the bound is synthesized") {
        h.tts->notes.emplace_back(kNote);
        const auto edge = h.say("привет!!");
        REQUIRE(edge);
        REQUIRE_FALSE(edge->is_error);
    }

    REQUIRE(h.tts->requests.size() <= 1);
    REQUIRE(h.heard().size() == h.tts->requests.size());
}

/* A synthesizer that cannot answer is a code, not a message: the call fails with the synthesizer's own code under
   the trace, the executor logs one line, no command is published and the turn goes on to its text. */
TEST_CASE("tools: a synthesis failure is an error result, and no note is published",
          "[tools][record_audio][log][E2E-VOICE-10]") {
    Harness h;

    const auto answered = h.say();

    REQUIRE_FALSE(answered);
    CHECK(answered.error().code == core::ErrorCode::tts_synthesis_fail);
    CHECK(answered.error().trace_id == kTrace);
    REQUIRE(h.heard().empty());
    REQUIRE(h.calls_with(core::ToolStatus::error) == 1);
    const auto line = h.capture.line_containing(spdlog::level::err, "tools: call failed");
    REQUIRE(line.contains("trace_id=0123456789abcdef"));
    REQUIRE(line.contains("tool=record_audio"));
    REQUIRE(line.contains("code=tts_synthesis_fail"));
}

/* A synthesis that outlives its call is the executor's `tool_timeout`, and the note that arrives after it is
   dropped: the model reads one clear failure, and the same voice note never reaches the chat twice
   (docs/e2e/voice.md, E2E-VOICE-10). The call's deadline is shortened rather than the synthesis lengthened. */
TEST_CASE("tools: a synthesis that finishes after the call's deadline publishes no note",
          "[tools][record_audio][E2E-VOICE-10]") {
    auto late = std::make_shared<tools_test::LateTts>();
    Harness h{kHusband, kMaxChars, late};
    /* The fake's flags are set on the pool, which a loaded machine may reach only after the executor's own wake-up. */
    const auto wait_for = [](const std::atomic<bool>& flag) {
        for (auto waited = 0; waited < 500 && !flag.load(); ++waited) {
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        return flag.load();
    };

    const auto answered =
        h.call(nlohmann::json{{"text", kText}}.dump(), kHusband, kMessage, std::chrono::milliseconds{20});
    REQUIRE_FALSE(answered);
    CHECK(answered.error().code == core::ErrorCode::tool_timeout);
    REQUIRE(wait_for(late->entered));
    /* The late answer: the synthesizer finishes, the tool resumes — and publishes nothing. */
    late->open();
    REQUIRE(wait_for(late->done));
    std::this_thread::sleep_for(std::chrono::milliseconds{200});
    CHECK(h.heard().empty());
    REQUIRE(h.calls_with(core::ToolStatus::error) == 1);
    const auto line = h.capture.line_containing(spdlog::level::debug, "voice note dropped");
    REQUIRE(line.contains("trace_id=0123456789abcdef"));
    REQUIRE(line.contains(fmt::format("bytes={}", late->note.size())));
    CHECK_FALSE(line.contains(kText));
}

/* The words are the husband's and the note is his: neither reaches a log at any level. What does is the trace, the
   tool, the code and the note's size. */
TEST_CASE("tools: the synthesized text never reaches the log", "[tools][record_audio][log]") {
    Harness h;
    h.tts->notes.emplace_back(kNote);

    REQUIRE(h.say());
    const auto refused = h.call(R"({"text":"секретные слова"})", kContact);
    REQUIRE(refused->is_error);

    const auto line = h.capture.line_containing(spdlog::level::debug, "voice note ready");
    REQUIRE(line.contains("trace_id=0123456789abcdef"));
    REQUIRE(line.contains(fmt::format("bytes={}", kNote.size())));
    for (const auto& written : h.capture.lines()) {
        CHECK_FALSE(written.contains(kText));
        CHECK_FALSE(written.contains(kNote));
        CHECK_FALSE(written.contains("секретные слова"));
    }
}

/* The tool exists only while a synthesizer does: with the `voice` section off the root builds no client, and the
   catalog has no `record_audio` for the model to ask for. */
TEST_CASE("tools: with no synthesizer, record_audio is not in the catalog", "[tools][record_audio][E2E-VOICE-11]") {
    const auto telemetry = std::make_shared<RecordingTelemetry>();
    const auto bus = std::make_shared<aw::tobus::InProcessBus>();
    const auto silent = tools::create_tool_executor(telemetry, std::make_shared<FakeQueries>(), bus,
                                                    std::make_shared<FakeMemoryStore>(), std::make_shared<FakeLlm>());
    REQUIRE(spec_of(silent).name.empty());

    Harness h;
    REQUIRE(spec_of(h.executor).name == "record_audio");
}
