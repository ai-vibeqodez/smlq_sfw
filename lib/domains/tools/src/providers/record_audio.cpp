/** @file record_audio.cpp record_audio — the husband's voice request: the gate by the sender's identity (RULE-CONTENT-08),
    the text bound before any synthesis, and the note that leaves as one command for the channel to send */

#include "providers/record_audio.hpp"
#include "providers/tool_json.hpp"

#include "core/events/messaging.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

namespace channel = aw::smlq_sfw::core::channel;
using nlohmann::json;

constexpr std::string_view kDescription =
    "Записать и прислать голосовое сообщение с этим текстом — её голосом, одним файлом. Отвечай голосом, когда просят "
    "сказать или озвучить что-то, и не повторяй те же слова текстом. Только мужу.";

/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never
   reads them. */
constexpr std::string_view kSearchText = "голосовое, озвучить, скажи, голосом, записать, послушать";

/* The bound is stated where the model reads it and enforced here; the number is the section's, so the text is
   built per tool rather than pinned as a literal. A schema `maxLength` would be rejected by the schema-to-grammar
   conversion, as the photo's is. */
constexpr std::string_view kParameters =
    R"({{"type":"object","properties":{{"text":{{"type":"string","description":"Что сказать, 1–{} символов: без разметки; перевод строки — пауза."}}}},"required":["text"],"additionalProperties":false}})";

constexpr std::array<std::string_view, 1> kAllowedKeys{"text"};

constexpr std::string_view kWhitespace = " \t\r\n";

/* The tool. Unlike the photo, its call waits for the note: a synthesis is seconds, well inside the call's deadline,
   and the turn is told the note exists. A synthesis that outlives the call all the same is the executor's
   `tool_timeout`, and the note that arrives after it is dropped, never published: the model reads one clear failure,
   and the same voice note never reaches the chat twice. The words go to the channel with the note, for the record
   alone. A failure of the synthesizer is its own code, logged by the executor with the trace — never the words. */
class RecordAudio final : public IToolProvider {
public:
    explicit RecordAudio(VoiceToolDeps deps)
        : deps_(std::move(deps)),
          parameters_(fmt::format(kParameters, deps_.max_chars)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::record_audio,
                 core::ToolSpec{"record_audio", std::string{kDescription}, parameters_, std::string{kSearchText}}}};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments,
            aw::tpl::threading::CancellationToken cancel) override {
        if (const auto unknown = reject_unknown_keys(arguments, kAllowedKeys); unknown) co_return *unknown;
        /* RULE-CONTENT-08: the sender's identity from the message is the whole authorisation, and the text is never
           read for it — nobody but the husband reaches the synthesizer. A proactive turn carries no sender at all. */
        if (invocation.sender_user_id == core::UserId{} || invocation.sender_user_id != deps_.husband_user_id) {
            co_return refusal("RULE-CONTENT-08: a voice note is recorded for the husband alone — never for a contact, "
                              "never on her own initiative",
                              code_name(core::ErrorCode::tool_unavailable));
        }
        auto argued = read_string(arguments, "text");
        if (!argued) co_return std::move(argued.error());
        auto text = std::move(*argued);
        const auto chars = code_points(text);
        /* The same count the synthesizer bounds the text by, refused here in the tool's own words before any
           connection is opened; a note of nothing but whitespace is no note. */
        if (chars == 0 || chars > deps_.max_chars || text.find_first_not_of(kWhitespace) == std::string::npos) {
            co_return refusal(fmt::format("the text is 1–{} characters and no more", deps_.max_chars),
                              code_name(core::ErrorCode::tool_arguments_invalid));
        }
        auto note = co_await deps_.tts->synthesize({invocation.trace_id, text, std::string{}, 1.0}, cancel);
        if (!note) co_return std::unexpected(std::move(note.error()));
        /* The token outranks the note (docs/EVENT_FLOW.md § 3): the call is over — its deadline fired, or the turn was
           cancelled — and the executor has already answered, so nobody would read a result and the chat must not get
           the note. Only the frame's own values are read before the throw: by the time the pool resumes this
           coroutine, the provider and its bus may be gone. */
        if (cancel.is_cancellation_requested()) {
            tel::Debug("tools: voice note dropped trace_id={} bytes={}", invocation.trace_id, note->audio.size());
            throw aw::tpl::OperationCanceledException{};
        }
        tel::Debug("tools: voice note ready trace_id={} bytes={}", invocation.trace_id, note->audio.size());
        deps_.bus->publish(channel::SendVoiceCommand{invocation.trace_id, invocation.chat_id, std::move(text),
                                                     std::move(note->audio)});
        co_return core::ToolResult{"", json{{"ok", true}}.dump(), false};
    }

private:
    VoiceToolDeps deps_;
    std::string parameters_;
};

} // namespace

std::unique_ptr<IToolProvider> make_record_audio_tool(VoiceToolDeps deps) {
    return std::make_unique<RecordAudio>(std::move(deps));
}

} // namespace aw::smlq_sfw::tools
