/** @file take_photo.cpp take_photo — the husband's picture request: the gate by the sender's identity (RULE-CONTENT-08),
    the answer that comes at once, and the job that engineers a prompt, generates, assesses and delivers, outliving
    the turn that asked */

#include "providers/take_photo.hpp"
#include "providers/photo_prompt.hpp"
#include "providers/tool_json.hpp"

#include "core/events/messaging.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <exception>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;
namespace channel = aw::smlq_sfw::core::channel;
using nlohmann::json;

/* The scene is stated where the model reads it and enforced here, never as a `maxLength` in the schema: the
   schema-to-grammar conversion can reject a request that carries one. */
constexpr std::size_t kMaxSceneChars = 600;

constexpr std::string_view kDescription =
    "Сделать и прислать фото себя по описанию сцены и стиля. Фото приходит в чат через одну-две минуты после ответа: "
    "ответь одной короткой фразой, что снимаешь, и не описывай картинку словами вместо фото. Только мужу.";

/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never
   reads them. */
constexpr std::string_view kSearchText = "фото, снимок, селфи, сфотографируй, кадр, фотография";

constexpr std::string_view kParameters =
    R"({"type":"object","properties":{"scene":{"type":"string","description":"Что на фото и где, 1–600 символов."},"style":{"type":"string","enum":["casual","portrait","romantic"],"description":"Стиль кадра, если важен."}},"required":["scene"],"additionalProperties":false})";

constexpr std::array<std::string_view, 2> kAllowedKeys{"scene", "style"};
constexpr std::array<std::string_view, 3> kStyles{"casual", "portrait", "romantic"};

/* The conversation the prompt is engineered with: the newest few messages of the chat, each cut, oldest first. A
   scene that refers to what was said ("в том платье") is resolved by the model from these lines, never by the tool. */
constexpr std::size_t kContextMessages = 8;
constexpr std::size_t kContextChars = 160;

/* One ended job: its line names the trace, the attempts and the code — a component that failed has already written
   its own line with its message, so the job's adds only that the job is over. Nothing is sent to the chat. */
std::unexpected<core::Error> ended(const core::TraceId& trace, std::size_t attempts, core::Error error) {
    tel::Error("tools: photo job failed trace_id={} attempts={} code={}", trace, attempts, error.code_name());
    return std::unexpected(std::move(error));
}

/* The tool. Its call answers before the picture exists: a job is minutes of rendering behind a lane that answers
   one conversation at a time, so the turn is told the photo is on its way and the job runs on the pool until the
   picture does. The job is tracked, and `stop()` is what ends one still running when the run stops. */
class TakePhoto final : public IToolProvider {
public:
    explicit TakePhoto(PhotoToolDeps deps)
        : deps_(std::move(deps)) {}
    ~TakePhoto() override { stop_jobs(); }

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::take_photo, core::ToolSpec{"take_photo", std::string{kDescription},
                                                            std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, kAllowedKeys); unknown) co_return *unknown;
        /* RULE-CONTENT-08: the sender's identity from the message is the whole authorisation, and the text is never
           read for it — whether a scene is explicit is not this tool's to judge, so nobody but the husband reaches
           the generator. A proactive turn carries no sender at all. */
        if (invocation.sender_user_id == core::UserId{} || invocation.sender_user_id != deps_.husband_user_id) {
            co_return refusal("RULE-CONTENT-08: a photo is generated for the husband alone — never for a contact, "
                              "never on her own initiative",
                              code_name(core::ErrorCode::tool_unavailable));
        }
        auto argued = read_string(arguments, "scene");
        if (!argued) co_return std::move(argued.error());
        auto scene = std::move(*argued);
        const auto chars = code_points(scene);
        if (chars == 0 || chars > kMaxSceneChars) {
            co_return refusal("the scene is 1–600 characters and no more",
                              code_name(core::ErrorCode::tool_arguments_invalid));
        }
        std::string style;
        if (const auto entry = arguments.find("style"); entry != arguments.end()) {
            if (!entry->is_string() || std::ranges::find(kStyles, entry->get<std::string>()) == kStyles.end()) {
                co_return refusal("the style is one of casual, portrait or romantic",
                                  code_name(core::ErrorCode::tool_arguments_invalid));
            }
            style = entry->get<std::string>();
        }
        /* The job is detached from the call on purpose: it takes the tool's own stop token, not the call's deadline,
           which the executor cancels the moment this answer leaves. Whatever the job throws past its own handling is
           one line under the trace; the cancellation of a shutdown is its normal end. */
        tasks::co_spawn(
            jobs_, run({invocation.trace_id, invocation.chat_id, std::move(scene), std::move(style)}, stop_.token()),
            [trace = invocation.trace_id](std::exception_ptr failure) {
                if (failure) tel::Error("tools: photo job ended in an exception trace_id={}", trace);
            });
        co_return core::ToolResult{"", json{{"ok", true}, {"status", "rendering"}}.dump(), false};
    }

    /* The composition root's shutdown step, once the lane that issued the calls has stopped: every job is cancelled
       and waited for — the generator gives a submitted job up at ComfyUI on its way out — so nothing of this provider
       outlives it. Called again by the destructor, when it is only a check that none is left. */
    void stop() override { stop_jobs(); }

private:
    void stop_jobs() {
        stop_.cancel();
        jobs_.wait();
    }

    /* The conversation as the engineering call reads it, or empty when the store could not answer: a context the
       prompt can do without costs a `Warn` and never a picture. */
    [[nodiscard]] tasks::Task<std::string> conversation_of(core::TraceId trace, core::ChatId chat_id) const {
        auto stored = co_await deps_.memory->recent(trace, chat_id, kContextMessages);
        if (!stored) {
            tel::Warn("tools: photo context unreadable trace_id={} code={} — engineered without the conversation",
                      trace, stored.error().code_name());
            co_return std::string{};
        }
        std::string text;
        /* The store answers newest first; the model reads oldest first. A media message with no text yet is skipped
           rather than rendered as an empty line. */
        for (const auto& message : std::views::reverse(*stored)) {
            if (message.text.empty()) continue;
            text += fmt::format("{}: {}\n", message.direction == core::MessageDirection::outgoing ? "she" : "he",
                                cut_code_points(message.text, kContextChars));
        }
        co_return text;
    }

    /* One job: the brief, the conversation, then up to kPhotoAttempts pictures — each engineered, generated, described
       and judged — and the photo command for the first the judgement accepts. A picture the describer or the judge
       cannot answer for is sent as generated: the check is the model's quality gate, not a reason to send nothing. */
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> run(PhotoRequest request,
                                                                    threading::CancellationToken cancel) {
        const auto& trace = request.trace_id;
        try {
            const auto wording = request.scene + (request.style.empty() ? std::string{} : " " + request.style);
            const auto brief = deps_.spec->assemble(wording);
            const auto conversation = co_await conversation_of(trace, request.chat_id);
            tel::Debug("tools: photo job started trace_id={} brief_chars={} context_chars={}", trace, brief.size(),
                       conversation.size());
            std::string previous_description;
            std::string fix;
            for (std::size_t attempt = 1; attempt <= kPhotoAttempts; ++attempt) {
                auto engineered =
                    co_await engineer_photo_prompt(deps_.llm, brief, conversation, request.scene, request.style,
                                                   previous_description, fix, trace, cancel);
                if (!engineered) co_return ended(trace, attempt, std::move(engineered.error()));
                /* A seed of its own per attempt: the same seed on a re-engineered prompt could give the same picture. */
                auto picture =
                    co_await deps_.generator->generate({trace, request.chat_id, std::string{kPhotoWorkflow},
                                                        engineered->prompt, engineered->negative_prompt, std::nullopt},
                                                       cancel);
                if (!picture) co_return ended(trace, attempt, std::move(picture.error()));
                auto described = co_await deps_.describer->describe(
                    {trace, std::move(picture->bytes), "image/png", std::string{photo_description_prompt()}}, cancel);
                if (!described) {
                    tel::Warn("tools: photo not described trace_id={} attempt={} code={} — sent as generated", trace,
                              attempt, described.error().code_name());
                } else {
                    auto verdict = co_await judge_photo(deps_.llm, brief, request.scene, request.style, described->text,
                                                        trace, cancel);
                    if (!verdict) {
                        tel::Warn("tools: photo not judged trace_id={} attempt={} code={} — sent as generated", trace,
                                  attempt, verdict.error().code_name());
                    } else {
                        tel::Debug("tools: photo attempt trace_id={} attempt={} accepted={}", trace, attempt,
                                   verdict->accepted);
                        if (!verdict->accepted) {
                            /* The next attempt is engineered against what this picture showed and what to correct. */
                            previous_description = std::move(described->text);
                            fix = std::move(verdict->fix);
                            continue;
                        }
                    }
                }
                /* The path is the generator's own, under its output directory; the caption is left out — the photo is
                 the turn's text. The channel checks the file before TDLib is asked for anything. */
                deps_.bus->publish(channel::SendPhotoCommand{trace, request.chat_id, picture->path, std::nullopt});
                tel::Info("tools: photo ready trace_id={} attempts={} — published to the channel", trace, attempt);
                co_return std::expected<void, core::Error>{};
            }
            co_return ended(trace, kPhotoAttempts,
                            core::Error{core::ErrorCode::photo_rejected,
                                        "no picture of the three was judged the character in the scene", trace});
        } catch (const aw::tpl::OperationCanceledException&) {
            /* A shutdown: the job was told to stop, and nothing is sent for a picture nobody waits for. */
            tel::Debug("tools: photo job cancelled trace_id={}", trace);
            co_return std::unexpected(
                core::Error{core::ErrorCode::tool_unavailable, "the run stopped before a picture was accepted", trace});
        }
    }

    PhotoToolDeps deps_;
    threading::CancellationTokenSource stop_;
    tasks::TaskGroup jobs_;
};

} // namespace

std::unique_ptr<IToolProvider> make_take_photo_tool(PhotoToolDeps deps) {
    return std::make_unique<TakePhoto>(std::move(deps));
}

} // namespace aw::smlq_sfw::tools
