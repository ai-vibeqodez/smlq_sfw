/** @file app.cpp The CLI bootstrap: the one place that knows about argv, the process-wide logger and the exit
    status. */

#include "app/app.hpp"

#include "app/app_channel.hpp"
#include "app/cli.hpp"
#include "app/config_loader.hpp"
#include "app/personality.hpp"
#include "app/runtime.hpp"
#include "app/traces.hpp"
#include "eval_turn.hpp"
#include "channel_tg/tg_channel.hpp"
#include "core/types.hpp"
#include "telemetry/logger.hpp"

#include <cstddef>
#include <exception>
#include <fmt/core.h>
#include <string>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app {

namespace {

/* Wipes the config's secret strings however run() leaves: the guard dies on the normal path and while an exception
   unwinds to the catch below, in both cases after run_with_signals returned. */
struct ConfigWipe {
    core::Config& config;
    ~ConfigWipe() { wipe_config_secrets(config); }
};

} // namespace

int run(std::span<char*> argv) {
    return run(argv, channel_tg::create_channel);
}

int run(std::span<char*> argv, ChannelFactory channel_factory) {
    /* --version / --help need neither the logger nor a config: answer and leave before anything is initialised. */
    if (auto text = cli_text(argv)) {
        fmt::print("{}\n", *text);
        return kExitOk;
    }
    int code = kExitFatal;
    try {
        /* The console first: a config error has to be reported somewhere before any setting in the file can be
           trusted. The file comes from the config once it is validated. */
        telemetry::Logger::Init("smlq_sfw");
        /* The path travels to the runtime, whose reload thread watches the very file this run was configured from. */
        std::string config_path;
        auto cfg = load_config(argv, &config_path);
        auto import_path = import_history_flag(argv);
        auto approve_path = approve_personality_flag(argv);
        auto trace = trace_command(argv);
        auto eval_turn = eval_turn_command(argv);
        if (!cfg) {
            tel::Critical("app: config error [{}]: {}", cfg.error().code_name(), cfg.error().message);
            code = kExitConfig;
        } else if (!import_path) {
            /* A usage error in argv: the console sink is the only one this early, and nothing has been built. */
            tel::Critical("app: import error [{}]: {}", import_path.error().code_name(), import_path.error().message);
            code = kExitConfig;
        } else if (!approve_path) {
            tel::Critical("app: personality error [{}]: {}", approve_path.error().code_name(),
                          approve_path.error().message);
            code = kExitConfig;
        } else if (!trace) {
            tel::Critical("app: trace error [{}]: {}", trace.error().code_name(), trace.error().message);
            code = kExitConfig;
        } else if (!eval_turn) {
            tel::Critical("app: eval error [{}]: {}", eval_turn.error().code_name(), eval_turn.error().message);
            code = kExitConfig;
        } else if ((trace->list || trace->trace) && (*import_path || *approve_path)) {
            /* One operator command per run: two would have one silently win. */
            tel::Critical("app: --traces/--trace and --import-history/--approve-personality are one run each");
            code = kExitConfig;
        } else if (eval_turn->case_path && (trace->list || trace->trace || *import_path || *approve_path)) {
            tel::Critical("app: --eval-turn is one command per run — it cannot be combined with another command");
            code = kExitConfig;
        } else {
            /* Nothing below needs the secrets: the guard wipes the config's copies once the run is over. */
            const ConfigWipe wipe{*cfg};
            telemetry::Logger::OpenFile(cfg->logging.file, static_cast<std::size_t>(cfg->logging.max_size_mb),
                                        static_cast<std::size_t>(cfg->logging.max_files));
            if (trace->list) {
                code = print_traces(*cfg, trace->limit);
            } else if (trace->trace) {
                code = print_trace(*cfg, *trace->trace);
            } else if (*approve_path) {
                /* The approval is its own command: it appends a version and leaves, so the bot is started by the
                   next invocation and reads what was just approved. */
                code = approve_personality(*cfg, **approve_path);
            } else if (eval_turn->case_path) {
                /* The eval command is also its own run: one case, one headless turn, then exit. Its own warnings are
                   enough on the console; the result line is what the Python harness reads. */
                telemetry::Logger::SetLevel(core::LogLevel::Warn);
                EvalTurnDeps deps;
                deps.temperature = eval_turn->temperature;
                deps.max_tokens = eval_turn->max_tokens;
                auto result = run_eval_turn(*cfg, *eval_turn->case_path, deps);
                if (!result) {
                    tel::Critical("app: eval error [{}]: {}", result.error().code_name(), result.error().message);
                    code = kExitFatal;
                } else {
                    fmt::print("EVAL_TURN_RESULT {}\n", eval_turn_json(*result));
                    code = kExitOk;
                }
            } else {
                RunOptions options;
                options.import_history = *import_path;
                options.config_path = std::move(config_path);
                code = run_with_signals(*cfg, std::move(channel_factory), options);
            }
        }
    } catch (const std::exception& e) {
        tel::Critical("app: fatal error: {}", e.what());
    } catch (...) {
        tel::Critical("app: fatal error: non-std exception");
    }
    tel::Logger::Shutdown();
    return code;
}

} // namespace aw::smlq_sfw::app
