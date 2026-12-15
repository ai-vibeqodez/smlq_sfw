/** @file tool.hpp ToolSpec, ToolCall, ToolResult, ToolCatalog, ToolInvocation — the value-typed tool contract */

#ifndef CORE_TOOLS_TOOL_HPP
#define CORE_TOOLS_TOOL_HPP

/* What a tool is on both sides of the seam: the model asks for one by name with a JSON object of arguments
   (`ToolCall`), the set it may ask for is `ToolCatalog`, and the answer is `ToolResult`. Every struct is a plain
   value — copyable, no pointer, no provider, HTTP or MCP type — so the in-process executor and a networked one that
   serialises an invocation onto a command share these types instead of a protocol (docs/ROADMAP.md § Beyond the
   plans). */

#include "core/types.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace aw::smlq_sfw::core {

/* One tool as the model sees it: the name it calls, the description that tells it when to, and the JSON Schema of the
   arguments. The schema travels serialized because that is the form a request sends; keeping it the provider's text
   is also what keeps this layer free of a tool's own argument type.
   `search_text` is the catalog's own Russian context tags, three or four words: Brain embeds them so a large catalog
   can be retrieved by intent (docs/EVENT_FLOW.md § The tool loop), and they are never serialized into a request, so
   the model never reads them. */
struct ToolSpec {
    std::string name;
    std::string description;
    std::string parameters_json;
    std::string search_text;
};

/* One call the model asked for: the id its result must carry back, the name, and the arguments exactly as the model
   wrote them. The arguments stay an unparsed string here — validating them is the executor's gate, and a malformed
   call is an answer for the model to recover from, not a parse failure of the turn. */
struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments_json;
};

/* One answer to one call. `content` is what the model reads next: a compact JSON object for a query tool, or the
   sentence a tool explains its refusal with. `is_error` marks a refusal the model should read and self-correct from
   (an unavailable reaction, a range the tool refuses); an executor failure is an `Error` instead. */
struct ToolResult {
    std::string call_id;
    std::string content;
    bool is_error = false;
    /* A destructive or privileged management tool answered that the call is waiting for the owner's explicit second
       step. The loop stops here and the pipeline asks; the nonce is the channel's and is not in `content`. */
    bool confirmation_required = false;
};

/* The catalog the model may call: the specs and the version they were read at. `version` counts the registrations
   that shaped the catalog, so 0 is the empty catalog a build without a provider has, and a reader that cached the
   catalog sees a new number whenever the set can have changed. */
struct ToolCatalog {
    std::int32_t version = 0;
    std::vector<ToolSpec> specs;
};

/* One execution: whose turn asked, under what scope and authority, with what deadline. `trace_id` comes first so the
   struct can travel as the body of a command when execution moves to its own container; the chat is the triggering
   chat — in a private conversation its id is the peer the chat is with — and `sender_user_id` is whose authority the
   call carries, so a tool's scope is a property of what it is handed rather than of each provider's discipline, and
   the executor's guard refuses an argument that names any other chat or user (docs/DOMAIN_RULES.md, RULE-ACCESS-09). */
struct ToolInvocation {
    TraceId trace_id;
    ChatId chat_id{};
    /* The message the turn answers, or 0 for a turn that answers none (a proactive one): a tool that reads or marks a
       message has one anchor, and it is the same chat the invocation already carries. */
    MessageId message_id{};
    UserId sender_user_id{};
    ToolCall call;
    /* The per-call deadline, ten seconds being the turn loop's per-tool bound: a caller may narrow it, and the
       executor enforces whatever it finds. */
    std::chrono::milliseconds timeout{10'000};
    /* The turn pipeline set this after the owner's explicit confirmation in this same chat and a matching pending
       confirmation existed. It is never an argument the model wrote; the channel re-checks owner, chat, operation and
       target before consuming the nonce. */
    bool owner_confirmed = false;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_TOOLS_TOOL_HPP
