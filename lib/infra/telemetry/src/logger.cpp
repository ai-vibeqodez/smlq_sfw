/** @file logger.cpp Init/Shutdown/OpenFile: console sink, then the rotating file sink from config */

#include "telemetry/logger.hpp"

#include "platform/console_utf8.hpp"
#include "platform/file_mode.hpp"
#include "platform/private_dir.hpp"

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>

namespace aw::smlq_sfw::telemetry {

namespace {
spdlog::level::level_enum ToSpdlog(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Trace:
        return spdlog::level::trace;
    case LogLevel::Debug:
        return spdlog::level::debug;
    case LogLevel::Info:
        return spdlog::level::info;
    case LogLevel::Warn:
        return spdlog::level::warn;
    case LogLevel::Error:
        return spdlog::level::err;
    case LogLevel::Critical:
        return spdlog::level::critical;
    }
    return spdlog::level::info;
}

/* The thread id is in every record: lines from the receive thread and the pool threads interleave, and a record
   that cannot be attributed to a thread cannot be put back in order. */
constexpr auto kConsolePattern = "[%H:%M:%S.%e] [%t] [%^%l%$] [%s:%#] %v";
constexpr auto kFilePattern = "[%Y-%m-%d %H:%M:%S.%e] [%t] [%l] [%s:%#] %v";

/* A fresh logger with the console sink and the flush policy: Warn and above at once, so a crash costs at most the
   last second of the rest. flush_every() is the registry's, hence started by Init() once per process. */
std::shared_ptr<spdlog::logger> make_logger(std::string name) {
    auto consoleSink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    consoleSink->set_pattern(kConsolePattern);

    auto logger = std::make_shared<spdlog::logger>(std::move(name), std::move(consoleSink));
    logger->set_level(spdlog::level::trace);
    logger->flush_on(spdlog::level::warn);
    return logger;
}
/* Every open the sink makes goes through the same restriction, silently: before_open has the file at 0600 before
   fopen() creates it — a file born on rotation never exists with a wider mode — and after_open covers a file fopen()
   created anyway (through a symlink). The handlers run under the sink's mutex, on a logging thread's path: a log
   call here would deadlock and a throw would be spdlog's to report, so the answer is dropped and nothing is said. */
spdlog::file_event_handlers owner_only_handlers() {
    spdlog::file_event_handlers handlers;
    handlers.before_open = [](const spdlog::filename_t& name) { std::ignore = platform::restrict_to_owner(name); };
    handlers.after_open = [](const spdlog::filename_t& name, std::FILE*) {
        std::ignore = platform::restrict_to_owner(name);
    };
    return handlers;
}
} // namespace

void Logger::Init(std::string_view appName) {
    platform::enable_utf8_console();
    spdlog::set_default_logger(make_logger(std::string(appName)));
    spdlog::flush_every(std::chrono::seconds(1));
}

void Logger::OpenFile(const std::filesystem::path& file, std::size_t max_size_mb, std::size_t max_files) {
    const auto current = spdlog::default_logger();
    /* After Shutdown() there is no logger to attach to and none to warn on either. */
    if (!current || file.empty()) return;
    try {
        /* A missing parent is made owner-only, like every directory that holds the operator's data; one that exists
           keeps its mode, because a host run's logging.file sits in the working directory, which is not the log's to
           tighten. */
        const auto parent = file.parent_path();
        if (!parent.empty()) {
            std::error_code probe;
            const bool present = std::filesystem::exists(parent, probe);
            /* One that cannot be looked at is refused like one that cannot be made: no sink, console only. */
            if (probe) {
                Warn("logger: no file sink ({}); logging to the console only", probe.message());
                return;
            }
            if (!present) {
                const auto made = platform::ensure_private_directory(parent);
                if (!made) {
                    Warn("logger: no file sink ({}); logging to the console only", made.error().message());
                    return;
                }
            }
        }
        /* The file carries chat and user ids, so it is the operator's alone to read, and it is made so before the
           sink opens it — a previous build leaves it at 0644, and that file gets its one Warn here, where there is a
           console to say it. One that cannot be made owner-only (a directory in its place, a dangling symlink,
           another account's file) gets no sink at all: fail closed, console only. Windows answers "not supported"
           and the sink opens as before — the owner-only parent is the protection there. */
        const auto restricted = platform::restrict_to_owner(file);
        if (!restricted && restricted.error() != std::errc::not_supported) {
            Warn("logger: no file sink ('{}' cannot be made owner-only: {}); logging to the console only",
                 file.string(), restricted.error().message());
            return;
        }
        if (restricted && restricted->tightened) {
            Warn("logger: log file '{}' was readable by other accounts; restricted to the owner", file.string());
        }
        auto fileSink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(file.string(), max_size_mb << 20,
                                                                               max_files, false, owner_only_handlers());
        fileSink->set_pattern(kFilePattern);
        /* The file sink joins a new logger rather than the live one's list: the periodic flusher and the logging
           threads iterate a logger's sinks without a lock, so the list must be complete before anyone can reach
           it. The old logger lives until the calls in flight return; a line logged meanwhile still reaches the
           console. */
        auto logger = make_logger(current->name());
        logger->sinks() = current->sinks();
        logger->sinks().push_back(std::move(fileSink));
        logger->set_level(current->level());
        spdlog::set_default_logger(std::move(logger));
        Info("logger: file sink '{}' (rotates at {} MB, keeps {} files)", file.string(), max_size_mb, max_files);
    } catch (const spdlog::spdlog_ex& e) {
        /* The file is a convenience, not a precondition: a read-only rootfs (compose.prod.yml) or an unwritable
           directory must leave a console-logged process, never a dead one. */
        Warn("logger: no file sink ({}); logging to the console only", e.what());
    }
}

void Logger::Shutdown() {
    /* Written through before the registry drops the loggers: every exit path of the process ends here, and a
       sink's destructor closing its file is spdlog's detail, not a promise to rely on. */
    spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& logger) { logger->flush(); });
    spdlog::shutdown();
}

void Logger::SetLevel(LogLevel level) {
    /* The registry's one logger, set under its lock: each logger's level is a single atomic that gates the record
       before any sink sees it, so a reload changing it while records are written costs no line and loses none. */
    spdlog::set_level(ToSpdlog(level));
}

/* Shutdown() resets spdlog's default logger to null, and late callers (signal handlers, bus handlers, destructors)
   can still arrive. Taking a shared_ptr copy keeps the logger alive for the call and turns "no logger" into a drop
   instead of a null dereference. */
bool Logger::ShouldLog(LogLevel level) noexcept {
    const auto logger = spdlog::default_logger();
    return logger && logger->should_log(ToSpdlog(level));
}

void Logger::LogImpl(LogLevel level, std::source_location loc, std::string_view msg) {
    const auto logger = spdlog::default_logger();
    if (!logger) return;
    spdlog::source_loc spdLoc{loc.file_name(), static_cast<int>(loc.line()), loc.function_name()};
    logger->log(spdLoc, ToSpdlog(level), msg);
}

/* std::cerr, not a sink and not fmt: the record's own formatting is what failed, the failure may be a bad_alloc,
   and cerr has no exception mask — the handler can neither throw nor recurse into the logger. */
void Logger::ReportFormatFailure(std::source_location loc, const char* what) noexcept {
    std::cerr << "logger: record dropped — formatting threw at " << loc.file_name() << ':' << loc.line() << ": " << what
              << '\n';
}

} // namespace aw::smlq_sfw::telemetry
