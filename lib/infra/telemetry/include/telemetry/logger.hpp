/** @file logger.hpp Logger (spdlog, formatted with fmt) + Trace/Debug/Info/Warn/Error/Critical */

#ifndef TELEMETRY_LOGGER_HPP
#define TELEMETRY_LOGGER_HPP

#include "core/types.hpp"

#include <fmt/core.h>

#include <cstddef>
#include <filesystem>
#include <source_location>
#include <string_view>

namespace aw::smlq_sfw::telemetry {

/* One ladder for config and the logger: the enum is core's, validated there from the config. */
using LogLevel = core::LogLevel;

class Logger {
public:
    /* The console sink and the flush policy of every sink: Warn and above are written through before the call
       returns, the rest once a second. Called before the config is loaded — a config error needs a console to be
       reported on — so the file sink is attached afterwards, from the config, by OpenFile(). */
    static void Init(std::string_view appName = "smlq_sfw");
    /* Attaches the file sink: `file` is appended to (a missing parent directory is created, owner-only — one that
        exists keeps its mode) and, whenever it reaches `max_size_mb`, renamed to `<name>.1<ext>`, then `.2<ext>`, …,
        keeping `max_files` rotated files. The file is the operator's alone to read: it is made owner-only (0600 on
        POSIX) before the sink opens it and again on every open, a rotation included; a file that had to be tightened
        gets one `Warn`. An empty path leaves the logger console-only; so does a file that cannot be made owner-only
        or opened (read-only rootfs, unwritable directory) — a `Warn`, never a failed start. The level in effect is
        kept. */
    static void OpenFile(const std::filesystem::path& file, std::size_t max_size_mb, std::size_t max_files);
    /* Flushes every sink, then tears the registry down. Safe to call again; late callers are dropped. */
    static void Shutdown();
    /* The filtering level, on every sink at once: it is one atomic on the logger, checked before a record is
       formatted and before either sink is handed it, so both obey the new threshold from the same instruction. A
       writer in flight is filtered by the old level or the new one, never by neither — which is what lets a reload
       call it while the bot logs. */
    static void SetLevel(LogLevel level);
    static bool ShouldLog(LogLevel level) noexcept;
    static void LogImpl(LogLevel level, std::source_location loc, std::string_view msg);
    /* Where a Log() whose formatting threw reports it: stderr, in one line that formats nothing. */
    static void ReportFormatFailure(std::source_location loc, const char* what) noexcept;
};

/* The record is formatted with fmt, the library every built string uses, so a type carries one specialisation
   (fmt::formatter) for its log lines and its built strings alike. The call never throws: a formatter is user
   code, and log calls sit in destructors and noexcept paths, so a failure drops the record and goes to stderr. */
template <LogLevel Level, typename... Args>
struct Log {
    explicit Log(fmt::format_string<Args...> f, Args&&... args,
                 std::source_location loc = std::source_location::current()) noexcept {
        if (!Logger::ShouldLog(Level)) return;
        try {
            Logger::LogImpl(Level, loc, fmt::format(f, std::forward<Args>(args)...));
        } catch (const std::exception& e) {
            Logger::ReportFormatFailure(loc, e.what());
        } catch (...) {
            Logger::ReportFormatFailure(loc, "unknown exception");
        }
    }
};

template <typename... Args>
struct Trace : Log<LogLevel::Trace, Args...> {
    using Log<LogLevel::Trace, Args...>::Log;
};
template <typename... Args>
struct Debug : Log<LogLevel::Debug, Args...> {
    using Log<LogLevel::Debug, Args...>::Log;
};
template <typename... Args>
struct Info : Log<LogLevel::Info, Args...> {
    using Log<LogLevel::Info, Args...>::Log;
};
template <typename... Args>
struct Warn : Log<LogLevel::Warn, Args...> {
    using Log<LogLevel::Warn, Args...>::Log;
};
template <typename... Args>
struct Error : Log<LogLevel::Error, Args...> {
    using Log<LogLevel::Error, Args...>::Log;
};
template <typename... Args>
struct Critical : Log<LogLevel::Critical, Args...> {
    using Log<LogLevel::Critical, Args...>::Log;
};

template <typename... Args>
Trace(fmt::format_string<Args...>, Args&&...) -> Trace<Args...>;
template <typename... Args>
Debug(fmt::format_string<Args...>, Args&&...) -> Debug<Args...>;
template <typename... Args>
Info(fmt::format_string<Args...>, Args&&...) -> Info<Args...>;
template <typename... Args>
Warn(fmt::format_string<Args...>, Args&&...) -> Warn<Args...>;
template <typename... Args>
Error(fmt::format_string<Args...>, Args&&...) -> Error<Args...>;
template <typename... Args>
Critical(fmt::format_string<Args...>, Args&&...) -> Critical<Args...>;

} // namespace aw::smlq_sfw::telemetry

#endif // TELEMETRY_LOGGER_HPP
