/** @file request_prefix.hpp prompt_prefix and prefixed_side_call — the static persona prefix */

#ifndef BRAIN_SRC_PROMPT_REQUEST_PREFIX_HPP
#define BRAIN_SRC_PROMPT_REQUEST_PREFIX_HPP

/* The reply's first system message and every bounded side call start with the same persona bytes, so the server's
   prompt cache reuses the prefix the reply paid for. The persona is cut by the same system cap either way. */

#include "core/llm/illm_client.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::brain::detail {

/* The static prefix: the persona, cut to the system cap. */
[[nodiscard]] std::string prompt_prefix(std::string_view persona);

/* A side call's messages before its data: the static prefix first, then the instruction that names its answer. */
[[nodiscard]] std::vector<core::llm::ChatMessage> prefixed_side_call(std::string_view persona,
                                                                     std::string_view instruction);

} // namespace aw::smlq_sfw::brain::detail

#endif // BRAIN_SRC_PROMPT_REQUEST_PREFIX_HPP
