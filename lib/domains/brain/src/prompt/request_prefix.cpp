/** @file request_prefix.cpp The static persona prefix and the two messages a side call starts with */

#include "request_prefix.hpp"

#include "brain/prompt_builder.hpp"
#include "prompt/token_budget.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain::detail {

std::string prompt_prefix(std::string_view persona) {
    return truncate_head(persona, PromptBudget::system_tokens);
}

std::vector<core::llm::ChatMessage> prefixed_side_call(std::string_view persona, std::string_view instruction) {
    std::vector<core::llm::ChatMessage> messages;
    messages.reserve(2);
    messages.push_back(core::llm::ChatMessage{
        .role = "system", .content = prompt_prefix(persona), .tool_calls = {}, .tool_call_id = {}});
    messages.push_back(core::llm::ChatMessage{
        .role = "system", .content = std::string{instruction}, .tool_calls = {}, .tool_call_id = {}});
    return messages;
}

} // namespace aw::smlq_sfw::brain::detail
