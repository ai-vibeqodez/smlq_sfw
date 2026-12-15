/** @file photo_prompt.cpp The engineering and the verdict as two bounded side calls over the model client: their
    instructions, their bounds, and the one JSON object each answer is read back as */

#include "providers/photo_prompt.hpp"

#include "providers/tool_json.hpp"

#include "telemetry/logger.hpp"

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

namespace llm = aw::smlq_sfw::core::llm;
using nlohmann::json;

/* The two calls' bounds: the reply's deadline with one retry for the engineering — two prompt fields can need the
   reply's whole reserve — and a short one for a two-field verdict; each reserve is what its answer needs. */
constexpr llm::GenerateBound kEngineerBound{std::chrono::milliseconds{45'000}, 1, 1024};
/* A rejection's fix may run to the schema's 600 characters; 64 tokens cut the verdict before its JSON closed. */
constexpr llm::GenerateBound kVerdictBound{std::chrono::milliseconds{20'000}, 1, 256};

/* The most each half of the answer is kept at, in code points: the generator's own bound on a prompt. A model that
   wrote past it is cut, at a code point boundary, rather than refused a picture. */
constexpr std::size_t kMaxPromptChars = 2000;

constexpr std::string_view kEngineerInstruction =
    "You write prompts for a photorealistic image generator. Answer with one JSON object and nothing else: "
    "{\"prompt\": string, \"negative_prompt\": string}. The positive prompt is comma-separated English tags and short "
    "phrases describing ONE photograph of the woman whose character specification you are given, in the third person, "
    "as a photographer would brief a shoot. Keep every identity detail of the specification's core in every prompt — "
    "face shape, eye colour and shape, eyebrows, nose, lips, hair colour and texture and length, skin tone, freckles, "
    "the beauty marks, each piercing and earring, and on which anatomical side each one is — and apply the mirroring "
    "rules literally. Add the body build, the hair style and the wardrobe the request needs, then the scene, the "
    "framing (a selfie or a portrait unless the request says otherwise), the light and the mood. Use the conversation "
    "only to resolve what the request refers to; never quote it. The negative prompt lists what must not appear: "
    "text, watermark, extra fingers, a deformed face, a second person, anything the request leaves out. Each field is "
    "at most 600 characters.";

constexpr std::string_view kVerdictInstruction =
    "You judge whether a generated photograph shows the character a specification describes, in the scene that was "
    "asked for, reading only a description of the picture. Answer with one JSON object and nothing else: "
    "{\"accepted\": boolean, \"fix\": string}. Accept only when the description shows every core identity detail of "
    "the "
    "specification — hair colour and texture, eye colour, the face, the skin, the freckles, the beauty marks, every "
    "piercing and earring on the anatomical side the specification names, read against its mirroring rules — and the "
    "wardrobe and setting follow the request; a detail the description leaves unmentioned is not shown. When you "
    "reject, `fix` is one short English instruction for the next prompt: which detail was wrong or missing and what it "
    "must be. When you accept, `fix` is the empty string.";

/* The one request both calls send: an instruction and a text, under a schema the adapter owns. The trace is copied,
   so the caller's is still the one a refusal is logged under. */
llm::GenerateRequest side_call(std::string_view instruction, std::string text, llm::ResponseSchema schema,
                               llm::GenerateBound bound, const core::TraceId& trace_id) {
    llm::GenerateRequest request;
    request.trace_id = trace_id;
    request.response_schema = schema;
    request.bound = bound;
    request.messages.push_back(
        {.role = "system", .content = std::string{instruction}, .tool_calls = {}, .tool_call_id = {}});
    request.messages.push_back({.role = "user", .content = std::move(text), .tool_calls = {}, .tool_call_id = {}});
    return request;
}

/* An answer that is not the object the schema promised is one `Error` line naming the call and the code, never the
   answer itself. */
std::unexpected<core::Error> unreadable(const core::TraceId& trace_id, std::string_view what) {
    tel::Error("tools: photo side call trace_id={} answered no {}: llm_invalid_response", trace_id, what);
    return std::unexpected(
        core::Error{core::ErrorCode::llm_invalid_response, fmt::format("the model answered no {}", what), trace_id});
}

/* The answer as the object it must be, or nothing when it is not one. */
std::optional<json> object_of(const llm::GenerateResponse& answer) {
    auto parsed = json::parse(answer.text, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) return std::nullopt;
    return parsed;
}

bool string_field(const json& object, const char* key) {
    return object.contains(key) && object.at(key).is_string();
}

} // namespace

std::string_view photo_description_prompt() {
    static constexpr std::string_view kPrompt =
        "Describe this photograph in English as a short factual list, only what is visible: the person's apparent "
        "gender and age; the face shape; the eyes' colour and shape; the hair's colour, texture, length and style; the "
        "skin tone, freckles and beauty marks and on which cheek; every piercing and earring and on which side of the "
        "picture (viewer's left or right); the clothing; the framing, the setting and the light. If something is not "
        "visible, say so instead of guessing.";
    return kPrompt;
}

tasks::Task<std::expected<PhotoPrompt, core::Error>>
engineer_photo_prompt(std::shared_ptr<llm::ILLMClient> llm, std::string_view brief, std::string_view conversation,
                      std::string_view scene, std::string_view style, std::string_view previous_description,
                      std::string_view fix, core::TraceId trace_id, threading::CancellationToken cancel) {
    std::string text = fmt::format("CHARACTER SPECIFICATION:\n{}\n\n", brief);
    text += conversation.empty() ? "CONVERSATION: (none)\n\n"
                                 : fmt::format("CONVERSATION, oldest first:\n{}", conversation);
    text += fmt::format("REQUEST: scene = {}; style = {}\n", scene, style.empty() ? "none" : style);
    if (!previous_description.empty()) {
        text += fmt::format("\nTHE PREVIOUS PICTURE WAS DESCRIBED AS:\n{}\nWHAT WAS WRONG WITH IT: {}\n"
                            "Write a new prompt that corrects that and keeps everything else.\n",
                            previous_description, fix);
    }
    auto answer = co_await llm->generate(
        side_call(kEngineerInstruction, std::move(text), llm::ResponseSchema::photo_prompt, kEngineerBound, trace_id),
        cancel);
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    const auto object = object_of(*answer);
    if (!object || !string_field(*object, "prompt") || !string_field(*object, "negative_prompt")) {
        co_return unreadable(trace_id, "prompt");
    }
    PhotoPrompt prompt{cut_code_points(object->at("prompt").get<std::string>(), kMaxPromptChars),
                       cut_code_points(object->at("negative_prompt").get<std::string>(), kMaxPromptChars)};
    /* The lengths and nothing of the text: a prompt is the husband's picture asked in the model's words. */
    tel::Debug("tools: photo prompt engineered trace_id={} chars={} negative_chars={} reengineered={}", trace_id,
               prompt.prompt.size(), prompt.negative_prompt.size(), !previous_description.empty());
    co_return prompt;
}

tasks::Task<std::expected<PhotoVerdict, core::Error>> judge_photo(std::shared_ptr<llm::ILLMClient> llm,
                                                                  std::string_view brief, std::string_view scene,
                                                                  std::string_view style, std::string_view description,
                                                                  core::TraceId trace_id,
                                                                  threading::CancellationToken cancel) {
    auto text = fmt::format("CHARACTER SPECIFICATION:\n{}\n\nREQUEST: scene = {}; style = {}\n\n"
                            "DESCRIPTION OF THE PICTURE:\n{}\n",
                            brief, scene, style.empty() ? "none" : style, description);
    auto answer = co_await llm->generate(
        side_call(kVerdictInstruction, std::move(text), llm::ResponseSchema::photo_verdict, kVerdictBound, trace_id),
        cancel);
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    const auto object = object_of(*answer);
    if (!object || !object->contains("accepted") || !object->at("accepted").is_boolean() ||
        !string_field(*object, "fix")) {
        co_return unreadable(trace_id, "verdict");
    }
    PhotoVerdict verdict{object->at("accepted").get<bool>(), object->at("fix").get<std::string>()};
    tel::Debug("tools: photo judged trace_id={} accepted={} fix_chars={}", trace_id, verdict.accepted,
               verdict.fix.size());
    /* The correction is the model's diagnosis and may describe private content: only Trace carries it, for a local
       run; the default Info log and every level above never do. */
    tel::Trace("tools: photo verdict trace_id={} accepted={} fix='{}'", trace_id, verdict.accepted, verdict.fix);
    co_return verdict;
}

} // namespace aw::smlq_sfw::tools
