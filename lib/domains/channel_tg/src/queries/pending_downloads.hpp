/** @file pending_downloads.hpp PendingDownloads — the local path a download coroutine waits for, settled by the
    receive thread when TDLib reports the file complete */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_QUERIES_PENDING_DOWNLOADS_HPP
#define CHANNEL_TG_SRC_QUERIES_PENDING_DOWNLOADS_HPP

#include "core/error.hpp"
#include "core/types.hpp"

#include <chrono>
#include <coroutine>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aw::smlq_sfw::channel_tg {

/* How long a download may take: the 5 s request deadline is for a TDLib answer, and twenty megabytes over a slow link is
   not one. The bound is the wait for TDLib's completion update, not what the caller does with the bytes. */
/* ponytail: 30 s is a fixed value — a media.* setting only if an operator must tune it. */
inline constexpr std::chrono::milliseconds kDownloadTimeout{30000};

/* One file's priority in TDLib's 1-32 range: above a background sync, below nothing this build sends. The upload and the
   download move a file of the owner's, so they share the one number. */
inline constexpr std::int32_t kTransferPriority = 16;

/* The other half of a download. `downloadFile` answers immediately with the file's state, and the bytes arrive later
    as updateFile, which names no request: this is the slot such a coroutine waits in, keyed by the file id TDLib
    numbers the file by — the same register-before-send, answer-once, expire-on-deadline contract PendingQueries has,
    for a mechanism TDLib reports by update instead of by answer.
    Thread-safe by its own mutex: the coroutine side runs on the pool, the settling side on the receive thread, and a
    stop() fails the whole table from the thread that called it. */
class PendingDownloads {
public:
    /* What a slot carries: the local path TDLib wrote the file to, or the stable Error that stands for its absence —
       a failed download, the deadline, or a session that ended first. */
    using Answer = std::expected<std::string, core::Error>;

    /* The coroutine's half: one slot, registered before the download is asked for. */
    class Wait {
    public:
        Wait(const Wait&) = delete;
        Wait& operator=(const Wait&) = delete;
        ~Wait() = default;

        /* Nothing is ready here: an update can beat the suspension, so await_suspend decides. */
        // NOLINTNEXTLINE(readability-convert-member-functions-to-static) — co_await calls it on the awaiter object
        [[nodiscard]] bool await_ready() noexcept { return false; }

        /* Suspends unless the file was completed while the caller was still sending; returns whether it suspended. */
        bool await_suspend(std::coroutine_handle<> waiting);

        [[nodiscard]] Answer await_resume();

    private:
        friend class PendingDownloads;

        struct State {
            State(core::FileId download_file_id, core::TraceId download_trace,
                  std::chrono::steady_clock::time_point download_deadline);
            ~State() = default;
            State(const State&) = delete;
            State& operator=(const State&) = delete;
            State(State&&) = delete;
            State& operator=(State&&) = delete;

            core::FileId file_id;
            core::TraceId trace_id;
            std::chrono::steady_clock::time_point deadline;
            /* Set by an update that reported the download running: only then does a later "stopped" update mean the
               download failed, rather than describe a file nobody asked this slot to download. Guarded by the table's
               mutex, like the slot's membership. */
            bool started = false;
            std::mutex mutex;
            bool answered = false;
            std::optional<Answer> answer;
            std::coroutine_handle<> waiting;
        };

        explicit Wait(std::shared_ptr<State> state)
            : state_(std::move(state)) {}

        std::shared_ptr<State> state_;
    };

    PendingDownloads() = default;
    ~PendingDownloads() = default;
    PendingDownloads(const PendingDownloads&) = delete;
    PendingDownloads& operator=(const PendingDownloads&) = delete;

    /* A slot for one file, with its deadline on the caller's injected clock. Two callers downloading the same file are
       two slots, because one updateFile completes both. */
    [[nodiscard]] Wait open(core::FileId file_id, core::TraceId trace_id,
                            std::chrono::steady_clock::time_point deadline);

    /* The receive thread, once per updateFile: a download that finished answers every slot of that file with the path
       it was written to; one that reports itself running marks the slots so a later stop is read as a failure; one
       that stopped without finishing fails the slots that saw it run. Never resumes a coroutine synchronously here. */
    void on_file(core::FileId file_id, bool active, bool completed, const std::string& path);

    /* Forgets this slot, and only it — the downloadFile answer already carried the finished file, or the request never
       went out. Another coroutine may be waiting for the same file, and its slot is not this call's to answer. */
    void drop(const Wait& wait);

    /* Every slot past its deadline is answered with channel_query_fail, once per receive iteration. */
    void expire(std::chrono::steady_clock::time_point now);

    /* The session is gone: every slot still waiting is answered rather than left suspended for an update that cannot
       come. The coroutine that asked logs the one line. */
    void fail_all(core::ErrorCode code, std::string_view reason);

private:
    using State = Wait::State;

    /* Takes this file's slots out of the table, all of them or only those that saw the download running. */
    [[nodiscard]] std::vector<std::shared_ptr<State>> take(core::FileId file_id, bool started_only);

    /* Hands one answer to one slot and resumes its coroutine on the pool. */
    static void answer_with(State& state, Answer answer);

    mutable std::mutex mutex_;
    std::unordered_map<core::FileId, std::vector<std::shared_ptr<State>>> slots_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_QUERIES_PENDING_DOWNLOADS_HPP
