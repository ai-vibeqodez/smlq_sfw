/** @file child_process.cpp The Win32 half of spawn_process: fail-closed until a real console is exercised */

#include "platform/child_process.hpp"

namespace aw::smlq_sfw::platform {

std::unique_ptr<ChildProcess> spawn_process(std::vector<std::string> argv,
                                            const std::map<std::string, std::string>& env) {
    /* The Win32 half spawns nothing: a stdio MCP server needs pipes and a console this build does not exercise, and
       failing the launch is the documented fail-closed ceiling. */
    static_cast<void>(argv);
    static_cast<void>(env);
    /* ponytail: no stdio server starts on Windows — CreateProcessW with pipes once a console is exercised. */
    return nullptr;
}

} // namespace aw::smlq_sfw::platform
