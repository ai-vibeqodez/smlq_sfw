/** @file scope.cpp scope_violation: the turn's chat and sender are the only ids a call may name */

#include "validate/scope.hpp"

#include "core/json/read.hpp"

namespace aw::smlq_sfw::tools {

std::string_view scope_violation(const core::ToolInvocation& invocation, const nlohmann::json& arguments) {
    for (const auto key : kScopeKeys) {
        const auto entry = arguments.find(key);
        if (entry == arguments.end()) continue;
        const auto allowed = key == "chat_id" ? invocation.chat_id : invocation.sender_user_id;
        /* The id is read through the one reader, so an unsigned past int64 is empty and not a wrapped negative: read
           as one, 2^64 minus a negative chat would name a TDLib group's own chat and the tool would run. */
        const auto value = core::read_int64(*entry);
        if (!value || *value != allowed) return key;
    }
    return {};
}

} // namespace aw::smlq_sfw::tools
