/** @file pending_queries.hpp PendingQueries — the slots a query coroutine waits in and the receive thread answers */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_QUERIES_PENDING_QUERIES_HPP
#define CHANNEL_TG_SRC_QUERIES_PENDING_QUERIES_HPP

#include "requests/request_tracker.hpp"

#include "core/error.hpp"

#include <td/telegram/td_api.h>

#include <chrono>
#include <coroutine>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aw::smlq_sfw::channel_tg {

namespace td_api = ::td::td_api;

/* How long one request may wait in its slot before the coroutine that asked gives up. The tool that asked is bounded
   too — its executor answers a call after ten seconds — so this is the narrower, inner deadline: a read is local to
   TDLib except for the history it fills from the network, and a caller of a dead session must not sit on it. */
/* ponytail: 5 s is a fixed value — a telegram.* setting only if an operator must tune it. */
inline constexpr std::chrono::milliseconds kAnswerTimeout{5000};

/* The answers a query waits for, by slot. A query coroutine opens a slot, sends its request under that slot's id and
   suspends; the receive thread hands the answer to the slot, and whoever answers resumes the coroutine on the pool.
   Nothing here blocks and no thread is held: the coroutine suspends, the answering thread only enqueues the resume.
   Bounded the way the request table is: a slot whose deadline passed is answered by expire(), so a TDLib that stops
   answering cannot keep a coroutine suspended, and fail_all() answers everything left when the session goes away.
   Thread-safe by its own mutex: the coroutine side runs on the pool and the answering side on the receive thread, and
   a stop() fails the whole table from the thread that called it. */
class PendingQueries {
public:
    /* The answer a slot carries: what TDLib sent, or the stable Error that stands for its absence — a refusal, the
       deadline, or a session that ended before the answer. */
    using Answer = std::expected<td_api::object_ptr<td_api::Object>, core::Error>;

    /* The coroutine's half: one slot, registered by its constructor and answered by awaiting it. The request must be
       sent after `id()` is known, so the receive thread can never see an answer to a slot that is not in the table. */
    class Wait {
    public:
        /* Not movable: it lives in the coroutine frame across its own suspension, which NRVO makes enough. */
        Wait(const Wait&) = delete;
        Wait& operator=(const Wait&) = delete;
        ~Wait() = default;

        [[nodiscard]] std::uint64_t id() const noexcept { return state_->slot; }

        /* The answer can beat the suspension, so nothing is ready here: await_suspend decides. */
        // NOLINTNEXTLINE(readability-convert-member-functions-to-static) — co_await calls it on the awaiter object
        [[nodiscard]] bool await_ready() noexcept { return false; }

        /* Suspends unless the slot was answered while the caller was still sending; returns whether it suspended. */
        bool await_suspend(std::coroutine_handle<> waiting);

        [[nodiscard]] Answer await_resume();

    private:
        friend class PendingQueries;

        struct State {
            State(std::uint64_t slot_id, RequestKind request_kind, core::TraceId request_trace,
                  std::chrono::steady_clock::time_point request_deadline);
            ~State() = default;
            State(const State&) = delete;
            State& operator=(const State&) = delete;
            State(State&&) = delete;
            State& operator=(State&&) = delete;

            std::uint64_t slot;
            RequestKind kind;
            core::TraceId trace_id;
            std::chrono::steady_clock::time_point deadline;
            /* The answer and the handle are written under it; the coroutine reads the answer under it too. */
            std::mutex mutex;
            bool answered = false;
            std::optional<Answer> answer;
            std::coroutine_handle<> waiting;
        };

        explicit Wait(std::shared_ptr<State> state)
            : state_(std::move(state)) {}

        std::shared_ptr<State> state_;
    };

    PendingQueries() = default;
    ~PendingQueries() = default;
    PendingQueries(const PendingQueries&) = delete;
    PendingQueries& operator=(const PendingQueries&) = delete;

    /* A slot with its deadline, on the caller's injected clock. */
    [[nodiscard]] Wait open(RequestKind kind, core::TraceId trace_id, std::chrono::steady_clock::time_point deadline);

    /* The receive thread: what the request of this slot was answered with. A slot that is already settled — expired,
       failed, dropped, or answered twice — is a no-op: the first answer wins. */
    void settle(std::uint64_t slot, Answer answer);

    /* Forgets a slot that was never sent; nothing is resumed, because its coroutine gave up before sending. */
    void drop(std::uint64_t slot);

    /* Every slot whose deadline passed is answered with channel_query_fail, on the receive thread each iteration. */
    void expire(std::chrono::steady_clock::time_point now);

    /* The session is gone: every slot still waiting is answered with `code` rather than left suspended for an answer
       that cannot come. The coroutine that asked logs the one line. */
    void fail_all(core::ErrorCode code, std::string_view reason);

private:
    using State = Wait::State;

    /* Hands the answer to the slot under its mutex and resumes the coroutine, on the pool: never blocks, never
       depends on this table. */
    static void answer_with(State& state, Answer answer);

    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, std::shared_ptr<State>> slots_;
    std::uint64_t next_slot_ = 1;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_QUERIES_PENDING_QUERIES_HPP
