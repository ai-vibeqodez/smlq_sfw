/** @file scope.hpp scope_violation — the argument that names a chat or a user outside the turn */

#ifndef TOOLS_SRC_VALIDATE_SCOPE_HPP
#define TOOLS_SRC_VALIDATE_SCOPE_HPP

/* The one pre-routing guard of RULE-ACCESS-09: whatever the model wrote, a call may name only the chat it came from
   and the sender whose authority it carries. It sits beside the argument gate and before the provider, so a tool added
   later inherits it and no provider repeats the check.
   The vocabulary is the two key names, not each tool's schema: a tool that takes a target names it `chat_id` or
   `user_id`, and the guard reads those two without parsing a schema per call. A value under one of them must be the
   integer the invocation carries — a string, a fraction or another id is the same refusal, because a guard that let a
   spelling through would hand the target decision back to the tool it protects. */

#include "core/tools/tool.hpp"

#include <array>
#include <string_view>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::tools {

/* The argument keys that name an id: `chat_id` is checked against the triggering chat (a private chat's id is the peer
   it is with, so the chat is the peer), `user_id` against the turn's sender. */
inline constexpr std::array<std::string_view, 2> kScopeKeys{"chat_id", "user_id"};

/* The first scope key whose value leaves the turn's scope, or empty when every one of them names what the invocation
   carries. The key is this file's own string, never the model's: an argument's value has no way into a log line. */
[[nodiscard]] std::string_view scope_violation(const core::ToolInvocation& invocation, const nlohmann::json& arguments);

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_VALIDATE_SCOPE_HPP
