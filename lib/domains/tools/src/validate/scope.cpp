/** @file scope.cpp scope_violation: the turn's chat and sender are the only ids a call may name */

#include "validate/scope.hpp"

#include <cstdint>

namespace aw::smlq_sfw::tools {

std::string_view scope_violation(const core::ToolInvocation& invocation, const nlohmann::json& arguments) {
    for (const auto key : kScopeKeys) {
        const auto entry = arguments.find(key);
        if (entry == arguments.end()) continue;
        const auto allowed = key == "chat_id" ? invocation.chat_id : invocation.sender_user_id;
        if (!entry->is_number_integer() || entry->get<std::int64_t>() != allowed) return key;
    }
    return {};
}

} // namespace aw::smlq_sfw::tools
