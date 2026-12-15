/** @file management_specs.hpp management_tool_specs — the twenty management tool schemas and descriptions */

#ifndef TOOLS_SRC_PROVIDERS_MANAGEMENT_SPECS_HPP
#define TOOLS_SRC_PROVIDERS_MANAGEMENT_SPECS_HPP

#include "core/tools/tool.hpp"

#include <vector>

namespace aw::smlq_sfw::tools {

/* One spec per management write operation, in the operation order: the name, the Russian description, the JSON Schema
   of the typed command's fields and the retrieval tags. The provider registers them all under the management label. */
[[nodiscard]] std::vector<core::ToolSpec> management_tool_specs();

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_MANAGEMENT_SPECS_HPP
