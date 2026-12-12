/** @file log_capture.hpp LogCapture — what the character brief logged for one test */

#ifndef INFRA_CHARACTER_SPEC_TESTS_LOG_CAPTURE_HPP
#define INFRA_CHARACTER_SPEC_TESTS_LOG_CAPTURE_HPP

/* Test support for infra/character_spec: telemetry::Logger writes to spdlog's default logger, so a logger with this
   sink installed as the default sees every line the module writes — which is how "no wording of a request in a log
   line" is a check rather than a promise. */

#include <fmt/format.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::character_spec::testing {

class LogCapture final {
public:
    LogCapture()
        : sink_(std::make_shared<Sink>()),
          previous_(spdlog::default_logger()) {
        auto logger = std::make_shared<spdlog::logger>("capture", sink_);
        logger->set_level(spdlog::level::trace);
        spdlog::set_default_logger(std::move(logger));
    }
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;
    ~LogCapture() { spdlog::set_default_logger(previous_); }

    /* Every line, in the order they were written. */
    [[nodiscard]] std::vector<std::string> lines() { return sink_->lines(); }

    /* The first line at `level` that contains `what`, or empty: a Debug is asserted as a Debug, not merely as some
       line. */
    [[nodiscard]] std::string line_containing(spdlog::level::level_enum level, std::string_view what) {
        for (const auto& line : sink_->lines()) {
            if (line.contains(what) && line.starts_with(fmt::format("[{}] ", spdlog::level::to_string_view(level))))
                return line;
        }
        return {};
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

} // namespace aw::smlq_sfw::infra::character_spec::testing

#endif // INFRA_CHARACTER_SPEC_TESTS_LOG_CAPTURE_HPP
