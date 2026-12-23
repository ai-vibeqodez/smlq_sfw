/** @file config_diff.hpp The settings two validated configurations differ in, by dot path: what the reload names as
    restart-only — the keys, never a value */

#ifndef APP_CONFIG_DIFF_HPP
#define APP_CONFIG_DIFF_HPP

#include "core/config.hpp"

#include <string>
#include <vector>

namespace aw::smlq_sfw::app {

/* Every setting `was` and `now` differ in, by its dot path and in the order core::Config declares its sections. An
   array — the provider lists, the MCP servers — is one key: an entry's fields may be secrets, and the answer is for
   the log, so nothing of a value is ever part of it. */
[[nodiscard]] std::vector<std::string> changed_keys(const core::Config& was, const core::Config& now);

} // namespace aw::smlq_sfw::app

#endif // APP_CONFIG_DIFF_HPP
