/** @file log_capture.hpp LogCapture — the lines one case's production code logged */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef APP_TESTS_LOG_CAPTURE_HPP
#define APP_TESTS_LOG_CAPTURE_HPP

/* Test support for app/tests: telemetry::Logger writes through spdlog's default logger, so a logger with this sink
   installed as the default sees every line the code under test logs. Declare it before the object that logs, so an
   in-flight delivery is finished before the sink goes away. */

#include <fmt/format.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace smlq_test {

class LogCapture {
public:
    LogCapture()
        : sink_(std::make_shared<Sink>()),
          previous_(spdlog::default_logger()) {
        auto logger = std::make_shared<spdlog::logger>("capture", sink_);
        logger->set_level(spdlog::level::trace);
        spdlog::set_default_logger(std::move(logger));
    }
    ~LogCapture() { spdlog::set_default_logger(previous_); }
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;

    /* The first Warn containing `what`, or empty: a failure is asserted as the Warn it is, not as some line. */
    [[nodiscard]] std::string warn_containing(std::string_view what) {
        const auto lines = sink_->lines();
        const auto found = std::ranges::find_if(
            lines, [&](const std::string& line) { return line.contains(what) && line.starts_with("[warning] "); });
        return found == lines.end() ? std::string{} : *found;
    }

    /* How many Warns contain `what`: "one Warn" is asserted as a count, not as the first line found. */
    [[nodiscard]] std::size_t count_warnings_containing(std::string_view what) {
        const auto lines = sink_->lines();
        return static_cast<std::size_t>(std::ranges::count_if(
            lines, [&](const std::string& line) { return line.contains(what) && line.starts_with("[warning] "); }));
    }

    /* How many lines at `level` contain `what`: a line asserted as the level it was written at, not merely as some
       line. */
    [[nodiscard]] std::size_t count_lines_containing(spdlog::level::level_enum level, std::string_view what) {
        const auto lines = sink_->lines();
        const auto prefix = fmt::format("[{}] ", spdlog::level::to_string_view(level));
        return static_cast<std::size_t>(std::ranges::count_if(
            lines, [&](const std::string& line) { return line.contains(what) && line.starts_with(prefix); }));
    }

    /* True when any line, at any level, contains `what`: what the code must never log is asserted this way. */
    [[nodiscard]] bool any_line_contains(std::string_view what) {
        const auto lines = sink_->lines();
        return std::ranges::any_of(lines, [what](const std::string& line) { return line.contains(what); });
    }

private:
    class Sink final : public spdlog::sinks::base_sink<std::mutex> {
    public:
        [[nodiscard]] std::vector<std::string> lines() {
            std::scoped_lock lock(mutex_);
            return lines_;
        }

    protected:
        /* Runs under base_sink's mutex_, the one lines() takes. */
        void sink_it_(const spdlog::details::log_msg& msg) override {
            lines_.push_back(fmt::format("[{}] {}", spdlog::level::to_string_view(msg.level), msg.payload));
        }
        void flush_() override {}

    private:
        std::vector<std::string> lines_;
    };

    std::shared_ptr<Sink> sink_;
    std::shared_ptr<spdlog::logger> previous_;
};

} // namespace smlq_test

#endif // APP_TESTS_LOG_CAPTURE_HPP
