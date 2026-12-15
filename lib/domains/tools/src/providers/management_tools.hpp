/** @file management_tools.hpp make_management_tools — the twenty owner-command tools over the channel's typed seam */

#ifndef TOOLS_SRC_PROVIDERS_MANAGEMENT_TOOLS_HPP
#define TOOLS_SRC_PROVIDERS_MANAGEMENT_TOOLS_HPP

/* One tool per management write operation, each a thin provider over `core::IChannelManagement`: the tool builds the
   operation's typed command, hands it to the one gate the owner's direct command uses, and reports the answer. A
   destructive or privileged call that needs the second step is answered as a confirmation state with no nonce — the
   channel keeps it — and the turn pipeline asks the owner; the owner's explicit answer in the same chat lets the model
   re-propose the call with the pipeline's `owner_confirmed` flag, and the gate resumes that pending row. */

#include "core/channel/management.hpp"
#include "providers/tool_provider.hpp"

#include <memory>

namespace aw::smlq_sfw::tools {

[[nodiscard]] std::unique_ptr<IToolProvider>
make_management_tools(std::shared_ptr<core::IChannelManagement> management);

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_MANAGEMENT_TOOLS_HPP
