/** @file web_fake.hpp ScriptedTransport, StepClock, Recorder and LogCapture — the collaborators the web source's tests
    script */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef WEB_TESTS_WEB_FAKE_HPP
#define WEB_TESTS_WEB_FAKE_HPP

/* Test support for infra/web. The transport is scripted: a GET pops the next answer of one list, so a fetch's
    conversation with a server — a redirect, then the page — is a list and not a socket. The clock moves only when it
    is asked the time, so a latency is non-zero without sleeping. */

#include "web/web_content_source.hpp"

#include "core/trace_id.hpp"
#include "http/http_transport.hpp"

#include <fmt/format.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::web::testing {

namespace http = aw::smlq_sfw::infra::http;
namespace web = aw::smlq_sfw::core::web;

using Answer = std::expected<http::HttpResponse, core::Error>;

/* A GET answered from a script, every call recorded. */
class ScriptedTransport final : public http::IHttpTransport {
public:
    struct Call {
        std::string url;
        std::vector<std::string> headers;
        std::size_t max_body_bytes = 0;
        std::chrono::milliseconds total_timeout{0};
        bool refuse_non_public_addresses = false;
    };

    std::expected<http::HttpResponse, core::Error> post(http::HttpRequest request) override {
        ++posts_made_;
        return std::unexpected(
            core::Error{core::ErrorCode::http_unavailable, "the web source never POSTs", std::move(request.trace_id)});
    }

    std::expected<http::HttpResponse, core::Error> get(http::HttpRequest request) override {
        std::scoped_lock lock(mutex_);
        calls_.push_back(Call{request.url, request.headers, request.max_body_bytes, request.total_timeout,
                              request.refuse_non_public_addresses});
        if (script_.empty()) {
            return std::unexpected(
                core::Error{core::ErrorCode::http_unavailable, "no scripted answer", std::move(request.trace_id)});
        }
        Answer answer = std::move(script_.front());
        script_.pop_front();
        return answer;
    }

    /* One more answer, for the next GET. */
    void answer(Answer answer) {
        std::scoped_lock lock(mutex_);
        script_.push_back(std::move(answer));
    }

    /* A 2xx page of `body`, or a redirect to `location`. */
    void page(std::string body) { answer(http::HttpResponse{200, std::move(body), {}}); }
    void redirect(std::int64_t status, std::string location) {
        answer(http::HttpResponse{status, {}, std::move(location)});
    }

    /* Every call so far, in order. */
    [[nodiscard]] std::vector<Call> calls() const {
        std::scoped_lock lock(mutex_);
        return calls_;
    }

    [[nodiscard]] std::vector<std::string> urls() const {
        std::vector<std::string> urls;
        for (const auto& call : calls())
            urls.push_back(call.url);
        return urls;
    }

    [[nodiscard]] int posts_made() const { return posts_made_.load(); }

private:
    mutable std::mutex mutex_;
    std::deque<Answer> script_;
    std::vector<Call> calls_;
    std::atomic<int> posts_made_{0};
};

/* A clock that moves only when it is asked the time: each read advances by its step. */
class StepClock final {
public:
    explicit StepClock(std::chrono::milliseconds step)
        : step_(step.count()) {}

    std::chrono::steady_clock::time_point operator()() {
        const auto now = now_.fetch_add(step_);
        return std::chrono::steady_clock::time_point{} + std::chrono::milliseconds{now};
    }

private:
    std::atomic<std::int64_t> now_{0};
    std::int64_t step_;
};

/* What the source reports, recorded: one outcome per fetch, every latency it observed and the bytes it took. Read
   once the fetch has answered: nothing guards the vectors. */
struct Recorder final : core::ITelemetry {
    std::vector<core::WebFetchStatus> statuses;
    std::vector<double> seconds;
    std::vector<std::uint64_t> bytes;

    void web_fetch(core::WebFetchStatus status) override { statuses.push_back(status); }
    void observe_web_fetch_latency(std::chrono::duration<double> elapsed) override {
        seconds.push_back(elapsed.count());
    }
    void web_bytes(std::uint64_t count) override { bytes.push_back(count); }
};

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

    [[nodiscard]] std::vector<std::string> lines() { return sink_->lines(); }

    /* The first line at `level` that contains `what`, or empty: a Warn is asserted as a Warn, not merely as some
       line. */
    [[nodiscard]] std::string line_containing(spdlog::level::level_enum level, std::string_view what) {
        for (const auto& line : sink_->lines()) {
            if (line.contains(what) && line.starts_with(fmt::format("[{}] ", spdlog::level::to_string_view(level)))) {
                return line;
            }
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

/* The n-th trace id of the tests: the sequential source's, so a line can be named by it. */
[[nodiscard]] inline core::TraceId trace(int n) {
    return core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(n));
}

/* The source over the scripted collaborators, with the feed list a case configures. The recorder and the transport
   outlive it. */
struct Rig final {
    std::shared_ptr<Recorder> telemetry = std::make_shared<Recorder>();
    std::shared_ptr<ScriptedTransport> transport = std::make_shared<ScriptedTransport>();
    std::shared_ptr<StepClock> clock = std::make_shared<StepClock>(std::chrono::milliseconds{250});
    WebSourceOptions options;
    std::shared_ptr<WebContentSource> source;

    explicit Rig(std::vector<std::string> feeds = {}) {
        options.feeds = std::move(feeds);
        options.timeout = std::chrono::milliseconds{7000};
        options.max_body_bytes = 4096;
        source =
            std::make_shared<WebContentSource>(transport, options, telemetry, [clock = clock] { return (*clock)(); });
    }

    [[nodiscard]] std::expected<std::vector<web::ContentDocument>, core::Error> run(std::string url,
                                                                                    core::TraceId id = trace(1)) const {
        return source->fetch(std::move(url), std::move(id)).result();
    }
};

} // namespace aw::smlq_sfw::infra::web::testing

#endif // WEB_TESTS_WEB_FAKE_HPP
