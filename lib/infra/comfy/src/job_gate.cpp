/** @file job_gate.cpp The gate's one decision — no job running and fewer than four started inside the hour — and the
    wait a request gets when it is not admitted, counted in the queue's depth */

#include "job_gate.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::comfy {

JobGate::Waiting::Waiting(JobGate& gate)
    : gate_(gate) {
    gate.enter_queue();
}

JobGate::Waiting::~Waiting() {
    gate_.leave_queue();
}

JobGate::Lease::~Lease() {
    if (gate_ != nullptr) gate_->release();
}

JobGate::JobGate(std::shared_ptr<core::ITelemetry> telemetry, steady_clock_fn clock, sleep_fn sleep)
    : telemetry_(std::move(telemetry)),
      clock_(std::move(clock)),
      sleep_(std::move(sleep)) {}

void JobGate::enter_queue() {
    std::size_t depth = 0;
    {
        std::scoped_lock lock(mutex_);
        depth = ++waiting_;
    }
    telemetry_->set_image_queue_depth(depth);
}

void JobGate::leave_queue() {
    std::size_t depth = 0;
    {
        std::scoped_lock lock(mutex_);
        depth = --waiting_;
    }
    telemetry_->set_image_queue_depth(depth);
}

void JobGate::release() noexcept {
    std::scoped_lock lock(mutex_);
    active_ = false;
}

std::size_t JobGate::starts_in_window(std::chrono::steady_clock::time_point now) {
    /* The window is the hour before now: a job started exactly an hour ago is outside it, so its place is free. */
    const auto oldest = now - kJobsPerHourWindow;
    while (!started_.empty() && started_.front() <= oldest)
        started_.pop_front();
    return started_.size();
}

tasks::Task<std::expected<JobGate::Lease, core::Error>> JobGate::acquire(core::ChatId chat,
                                                                         std::chrono::steady_clock::time_point deadline,
                                                                         core::TraceId trace,
                                                                         aw::tpl::threading::CancellationToken cancel) {
    Waiting waiting{*this};
    bool announced = false;
    while (true) {
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        const auto now = clock_();
        {
            std::scoped_lock lock(mutex_);
            if (!active_ && starts_in_window(now) < kJobsPerHour) {
                active_ = true;
                started_.push_back(now);
                break;
            }
        }
        if (now >= deadline) {
            tel::Warn("comfy: job timed out in the queue trace_id={} chat_id={} — one job runs at a time and four "
                      "start in an hour; nothing was submitted",
                      trace, chat);
            co_return std::unexpected(
                core::Error{core::ErrorCode::external_timeout, "no turn before the job deadline", std::move(trace)});
        }
        if (!announced) {
            tel::Debug("comfy: job waiting for its turn trace_id={} chat_id={}", trace, chat);
            announced = true;
        }
        co_await sleep_(kGatePoll, cancel);
    }
    co_return Lease{*this};
}

} // namespace aw::smlq_sfw::infra::comfy
