/** @file cli.cpp version_text / help_text / cli_text (fmt::print output, exit 0), the shared flag scan and the two
    operator commands' values with their usage checks */

#include "app/cli.hpp"

#include "core/trace_id.hpp"

#include "smlq_sfw/build_info.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::app {

namespace {

constexpr std::size_t kDefaultTraceLimit = 20;
constexpr std::size_t kMaxTraceLimit = 500;

/* Whether `path` is a file this process can open. A directory, a missing file and a file the process may not read
   would all fail the command the same way, and the command is refused before anything is built, so one sentence
   covers them. */
bool readable_file(const std::string& path) {
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(path, ignored)) return false;
    return std::ifstream{path, std::ios::binary}.is_open();
}

/* A boolean flag: unlike `flag_value`, it never consumes the next word, so `--traces --limit 5` stays two flags. */
bool flag_present(std::span<char*> argv, std::string_view flag) {
    const auto args = argv.subspan(std::min<std::size_t>(argv.size(), 1));
    return std::ranges::find(args, flag) != args.end();
}

} // namespace

/* Both texts carry no trailing newline: run() prints them with exactly one. */
std::string version_text() {
    return fmt::format("smlq_sfw {}\nrevision={}\nbuild_type={}\ncompiler={} {}\nsystem={} {}", build::kVersion,
                       build::kGitRevision, build::kBuildType, build::kCompilerId, build::kCompilerVersion,
                       build::kSystemName, build::kSystemProcessor);
}

std::string help_text() {
    return "Usage: smlq_sfw [OPTIONS]\n"
           "\n"
           "Options:\n"
           "  --config <path>   configuration file (default: $SMLQ_CONFIG_PATH, else ./config.json)\n"
           "  --config=<path>   same as --config <path>\n"
           "  --import-history <path>\n"
           "                    import a Telegram JSON export before the channel starts, then run\n"
           "  --import-history=<path>\n"
           "                    same as --import-history <path>\n"
           "  --approve-personality <path>\n"
           "                    approve a JSON profile as the next personality version, then exit\n"
           "  --approve-personality=<path>\n"
           "                    same as --approve-personality <path>\n"
           "  --traces          print the recent turn traces from the configured database, then exit\n"
           "  --trace <id>      print one turn's steps, then exit\n"
           "  --trace=<id>      same as --trace <id>\n"
           "  --limit <n>       how many recent turns --traces prints (default 20, at most 500)\n"
           "  --eval-turn <case.json>\n"
           "                    run one eval case through the headless turn pipeline, print one result, then exit\n"
           "  --eval-turn=<case.json>\n"
           "                    same as --eval-turn <case.json>\n"
           "  --temperature <x> sampling temperature for --eval-turn (default 0.0)\n"
           "  --max-tokens <n>  reply output reserve for --eval-turn (default 512)\n"
           "  -v, --version     print version and build information, then exit\n"
           "  -h, --help        print this help, then exit\n"
           "\n"
           "All settings, Telegram credentials included, live in the config file; the mode templates extend "
           "app/config.base.json.";
}

std::optional<std::string> cli_text(std::span<char*> argv) {
    /* argv[0] is the program name; subspan keeps an empty argv (argc == 0) well-defined. */
    for (const char* const arg : argv.subspan(std::min<std::size_t>(argv.size(), 1))) {
        const std::string_view view = arg;
        if (view == "--version" || view == "-v") return version_text();
        if (view == "--help" || view == "-h") return help_text();
    }
    return std::nullopt;
}

std::optional<std::string> flag_value(std::span<char*> argv, std::string_view flag) {
    const auto args = argv.subspan(std::min<std::size_t>(argv.size(), 1));
    for (auto it = args.begin(); it != args.end(); ++it) {
        const std::string_view arg = *it;
        if (arg == flag) return (it + 1 != args.end()) ? std::string(*(it + 1)) : std::string();
        if (arg.size() > flag.size() && arg.starts_with(flag)) {
            const std::string_view rest = arg.substr(flag.size());
            if (rest.starts_with('=')) return std::string(rest.substr(1));
        }
    }
    return std::nullopt;
}

std::expected<std::optional<std::string>, core::Error> import_history_flag(std::span<char*> argv) {
    auto path = flag_value(argv, "--import-history");
    if (!path) return std::nullopt;
    if (path->empty()) {
        return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--import-history requires a path"));
    }
    if (!readable_file(*path)) {
        return std::unexpected(
            core::Error(core::ErrorCode::config_read_fail, fmt::format("cannot read the export '{}'", *path)));
    }
    return path;
}

std::expected<std::optional<std::string>, core::Error> approve_personality_flag(std::span<char*> argv) {
    auto path = flag_value(argv, "--approve-personality");
    if (!path) return std::nullopt;
    /* Two commands in one run would have one silently win: the operator names one per invocation. */
    if (flag_value(argv, "--import-history")) {
        return std::unexpected(core::Error(core::ErrorCode::config_read_fail,
                                           "--approve-personality and --import-history are one run each"));
    }
    if (path->empty()) {
        return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--approve-personality requires a path"));
    }
    if (!readable_file(*path)) {
        return std::unexpected(
            core::Error(core::ErrorCode::config_read_fail, fmt::format("cannot read the profile '{}'", *path)));
    }
    return path;
}

std::expected<TraceCommand, core::Error> trace_command(std::span<char*> argv) {
    const bool list = flag_present(argv, "--traces");
    auto trace = flag_value(argv, "--trace");
    auto limit_text = flag_value(argv, "--limit");

    TraceCommand command;
    if (list && trace) {
        return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--traces and --trace are one run each"));
    }
    command.list = list;
    if (trace) {
        if (trace->empty()) {
            return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--trace requires an id"));
        }
        if (!core::is_trace_id(*trace)) {
            return std::unexpected(
                core::Error(core::ErrorCode::config_read_fail,
                            fmt::format("--trace '{}' is not a 16-character lowercase hexadecimal trace id", *trace)));
        }
        command.trace = std::move(*trace);
    }
    if (limit_text) {
        if (limit_text->empty()) {
            return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--limit requires a number"));
        }
        std::size_t value = 0;
        const auto parsed = std::from_chars(limit_text->data(), limit_text->data() + limit_text->size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != limit_text->data() + limit_text->size() || value == 0 ||
            value > kMaxTraceLimit) {
            return std::unexpected(core::Error(core::ErrorCode::config_read_fail,
                                               fmt::format("--limit must be between 1 and {}", kMaxTraceLimit)));
        }
        command.limit = value;
    } else {
        command.limit = kDefaultTraceLimit;
    }
    return command;
}

std::expected<EvalTurnCommand, core::Error> eval_turn_command(std::span<char*> argv) {
    auto path = flag_value(argv, "--eval-turn");
    auto temperature_text = flag_value(argv, "--temperature");
    auto max_tokens_text = flag_value(argv, "--max-tokens");
    if (!path) {
        if (temperature_text || max_tokens_text) {
            return std::unexpected(
                core::Error(core::ErrorCode::config_read_fail, "--temperature and --max-tokens require --eval-turn"));
        }
        return EvalTurnCommand{};
    }
    if (path->empty()) {
        return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--eval-turn requires a case file"));
    }
    if (!readable_file(*path)) {
        return std::unexpected(
            core::Error(core::ErrorCode::config_read_fail, fmt::format("cannot read the eval case '{}'", *path)));
    }

    EvalTurnCommand command;
    command.case_path = *path;
    if (temperature_text) {
        if (temperature_text->empty()) {
            return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--temperature requires a number"));
        }
        double value = 0.0;
        const auto parsed =
            std::from_chars(temperature_text->data(), temperature_text->data() + temperature_text->size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != temperature_text->data() + temperature_text->size() ||
            !std::isfinite(value) || value < 0.0) {
            return std::unexpected(
                core::Error(core::ErrorCode::config_read_fail, "--temperature must be a finite non-negative number"));
        }
        command.temperature = value;
    }
    if (max_tokens_text) {
        if (max_tokens_text->empty()) {
            return std::unexpected(core::Error(core::ErrorCode::config_read_fail, "--max-tokens requires a number"));
        }
        std::int32_t value = 0;
        const auto parsed =
            std::from_chars(max_tokens_text->data(), max_tokens_text->data() + max_tokens_text->size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != max_tokens_text->data() + max_tokens_text->size() || value <= 0) {
            return std::unexpected(
                core::Error(core::ErrorCode::config_read_fail, "--max-tokens must be a positive integer"));
        }
        command.max_tokens = value;
    }
    return command;
}

} // namespace aw::smlq_sfw::app
