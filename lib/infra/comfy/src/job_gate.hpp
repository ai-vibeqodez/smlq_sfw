/** @file job_gate.hpp JobGate — the two caps a picture request waits behind: one job at a time, and four started
    inside the hour */

#ifndef INFRA_COMFY_SRC_JOB_GATE_HPP
#define INFRA_COMFY_SRC_JOB_GATE_HPP

/* Private to infra/comfy. The gate admits one job for the whole process — which is one per chat, and stricter — and
   four inside a sliding hour. A request past either waits; only the job's deadline or a shutdown ends a wait. */

#include "comfy/comfy_client.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <utility>

namespace aw::smlq_sfw::infra::comfy {

/* How often a waiting request asks the gate again. */
/* ponytail: a waiter polls the gate every 250 ms — a condition-variable awaiter in tpl would wake it at once. */
inline constexpr std::chrono::milliseconds kGatePoll{250};

class JobGate final {
public:
    /* What an admitted request holds until it is done: the slot is released when the lease dies, on every exit of the
       job, a thrown one included. */
    class Lease final {
    public:
        Lease() = default;
        ~Lease();
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept
            : gate_(std::exchange(other.gate_, nullptr)) {}
        Lease& operator=(Lease&&) = delete;

    private:
        friend class JobGate;
        explicit Lease(JobGate& gate)
            : gate_(&gate) {}

        JobGate* gate_ = nullptr;
    };

    JobGate(std::shared_ptr<core::ITelemetry> telemetry, steady_clock_fn clock, sleep_fn sleep);
    JobGate(const JobGate&) = delete;
    JobGate& operator=(const JobGate&) = delete;

    /* Waits for the job's turn until `deadline`; answers the lease, or `external_timeout` when no turn came in time.
       Throws OperationCanceledException when `cancel` fires while it waits. While it waits the request is counted in
       `image_job_queue_depth`. */
    [[nodiscard]] tasks::Task<std::expected<Lease, core::Error>> acquire(core::ChatId chat,
                                                                         std::chrono::steady_clock::time_point deadline,
                                                                         core::TraceId trace,
                                                                         aw::tpl::threading::CancellationToken cancel);

private:
    /* The request's place in the waiting queue, held for the whole wait: it is given back on every exit of `acquire`,
       an exception and a cancellation included, so the depth never counts a request that stopped waiting. */
    class Waiting final {
    public:
        explicit Waiting(JobGate& gate);
        ~Waiting();
        Waiting(const Waiting&) = delete;
        Waiting& operator=(const Waiting&) = delete;

    private:
        JobGate& gate_;
    };
    /* The request joins and leaves the waiting queue; the gauge follows the queue. */
    void enter_queue();
    void leave_queue();
    void release() noexcept;
    /* Jobs started inside the hour ending at `now`, with the ones older than the window forgotten. Under the mutex. */
    [[nodiscard]] std::size_t starts_in_window(std::chrono::steady_clock::time_point now);

    std::shared_ptr<core::ITelemetry> telemetry_;
    steady_clock_fn clock_;
    sleep_fn sleep_;
    std::mutex mutex_;
    bool active_ = false;
    std::deque<std::chrono::steady_clock::time_point> started_;
    std::size_t waiting_ = 0;
};

} // namespace aw::smlq_sfw::infra::comfy

#endif // INFRA_COMFY_SRC_JOB_GATE_HPP
