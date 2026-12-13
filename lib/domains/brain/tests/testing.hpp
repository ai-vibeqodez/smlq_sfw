/** @file testing.hpp FixedDelay, RecordingSleep, FakeClock, the runner's shared fixtures, make_echo_orchestrator */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_TESTING_HPP
#define BRAIN_TESTS_TESTING_HPP

/* Test support for brain. Lives in tests/, not include/: it is the production set of injected collaborators with
   every real-time and random element replaced by a deterministic one. */

#include "brain/activity.hpp"
#include "brain/mood.hpp"
#include "brain/orchestrator.hpp"
#include "brain/prompt_source.hpp"
#include "core/storage/memory_store.hpp"
#include "handlers/echo_handler.hpp"

#include <aw/tpl/threading/tasks/async_sleep.hpp>

#include <fmt/core.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain::testing {

/* Captures what a handler or the runner logs for one test: telemetry::Logger writes to spdlog's default logger, so
   a logger with this sink installed as the default sees every line. Declare it before the Orchestrator, so the
   runner is stopped before the sink goes away. */
class LogCapture final {
public:
    LogCapture()
        : sink_(std::make_shared<Sink>()),
          previous_(spdlog::default_logger()) {
        auto logger = std::make_shared<spdlog::logger>("capture", sink_);
        logger->set_level(spdlog::level::trace);
        spdlog::set_default_logger(std::move(logger));
    }
    ~LogCapture() { spdlog::set_default_logger(previous_); }

    /* The first line logged at `level` that contains `what`, or empty: a Warn is asserted as a Warn, not merely as
       some line. */
    [[nodiscard]] std::string line_containing(spdlog::level::level_enum level, std::string_view what) {
        for (const auto& line : sink_->lines()) {
            if (line.contains(what) && line.starts_with(fmt::format("[{}] ", spdlog::level::to_string_view(level))))
                return line;
        }
        return {};
    }

    /* Every captured line as `[level] payload`, for a case that counts the lines rather than finds the first. */
    [[nodiscard]] std::vector<std::string> lines() { return sink_->lines(); }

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

/* Every pick returns the same delay; zero makes the sleeper below never suspend. */
struct FixedDelay final : EchoDelayPolicy {
    std::chrono::milliseconds value;
    explicit FixedDelay(std::chrono::milliseconds v)
        : value(v) {}
    [[nodiscard]] std::chrono::milliseconds pick() override { return value; }
};

/* Records the durations the handler asked for and returns an already-ready awaiter: await_ready() is true for a
   zero duration, so the coroutine never suspends and a test never waits. Echo tasks run on pool threads at the same
   time, so the record is guarded; the lock is shared because sleep_fn requires a copyable callable. */
struct RecordingSleep {
    std::shared_ptr<std::vector<std::chrono::milliseconds>> asked =
        std::make_shared<std::vector<std::chrono::milliseconds>>();
    std::shared_ptr<std::mutex> mu = std::make_shared<std::mutex>();

    [[nodiscard]] aw::tpl::threading::tasks::detail::CancelableSleepAwaiter
    operator()(std::chrono::milliseconds d, aw::tpl::threading::CancellationToken token) const {
        std::scoped_lock lock(*mu);
        asked->push_back(d);
        return {std::chrono::milliseconds{0}, token};
    }
};

/* A steady clock the test advances by hand; the processing-time observation is whatever it says it is. */
struct FakeClock {
    std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
    [[nodiscard]] std::chrono::steady_clock::time_point operator()() const { return t; }
    void advance(std::chrono::milliseconds d) { t += d; }
};

/* The wall clock a rig fixes: the activity gate measures a stored message against it, so a case that is not about
   that gate leaves it at the epoch and every stored message is old enough. A case about the gate sets it itself. */
struct FixedWallClock {
    std::chrono::system_clock::time_point t;
    [[nodiscard]] std::chrono::system_clock::time_point operator()() const { return t; }
};

/* What the runner reports: the gauge's last value and both drop counters, written from a pool thread and read by
   the test, so they are atomics. */
struct RecordingTelemetry final : core::ITelemetry {
    std::atomic<int> waiting_chats{-1};
    std::atomic<int> lane_full_drops{0};
    std::atomic<int> inflight_drops{0};
    /* What the personality engine reported: the version of the last load and how much one pass removed. */
    std::atomic<int> profile_loads{0};
    std::atomic<std::int64_t> loaded_version{-1};
    std::atomic<int> redacted{0};
    /* What the mood engine and the reply's proposal reported: the updates each label was left in (`error` included),
       the state reads and the proposal outcomes, plus the state the gauges were told. */
    std::array<std::atomic<int>, 4> mood_updates{};
    std::atomic<int> mood_loads{0};
    std::array<std::atomic<int>, 5> mood_proposals{};
    std::atomic<int> mood_sets{0};
    std::atomic<int> mood_band{-1};
    std::atomic<double> mood_valence{0.0};
    /* What the personality gauges were told: the version the reply path holds and how many examples it carries. */
    std::atomic<std::int64_t> profile_version{-1};
    std::atomic<int> profile_examples{-1};
    /* What the proactive engine and its intent's handler reported: the ticks that asked the policy, the suppressions by
       reason and the messages that reached the bus. One slot per `core::ProactiveSuppression`. */
    std::atomic<int> proactive_attempts{0};
    std::atomic<int> proactive_sends{0};
    std::array<std::atomic<int>, 7> proactive_refusals{};
    /* What the activity engine answered: one slot per `core::ActivityState`, so a case reads the same series
       `/metrics` carries. */
    std::array<std::atomic<int>, 3> activity_states{};
    /* What the deferred queue reported: one slot per `core::DeferredStatus`, and the pending gauge's last value. */
    std::array<std::atomic<int>, 5> deferred_statuses{};
    std::atomic<int> deferred_pending{-1};
    /* The tool loop's one observation: the last round count a turn reported. */
    std::atomic<int> tool_rounds{-1};
    /* The metatool's own calls and lookups, one slot per bounded label, and every executor call by its label: ten
       labels in this build, `take_photo` included — the count grows in the same commit as `core::ToolName`. */
    std::array<std::atomic<int>, 10> tool_calls{};
    std::array<std::atomic<int>, 10> tool_latencies{};
    std::array<std::atomic<int>, 3> tool_lookups{};

    void tool_call(core::ToolName tool, core::ToolStatus) override {
        tool_calls.at(static_cast<std::size_t>(tool)).fetch_add(1);
    }
    void observe_tool_execution(core::ToolName tool, std::chrono::duration<double>) override {
        tool_latencies.at(static_cast<std::size_t>(tool)).fetch_add(1);
    }
    void tool_lookup(core::ToolLookupStatus status) override {
        tool_lookups.at(static_cast<std::size_t>(status)).fetch_add(1);
    }

    void personality_profile_load(std::int64_t version) override {
        profile_loads.fetch_add(1);
        loaded_version.store(version);
    }
    void personality_redaction(std::size_t removed) override { redacted.fetch_add(static_cast<int>(removed)); }

    void mood_update(core::MoodLabel label) override { mood_updates.at(static_cast<std::size_t>(label)).fetch_add(1); }
    void mood_state_load() override { mood_loads.fetch_add(1); }
    void mood_proposal(core::MoodProposal outcome) override {
        mood_proposals.at(static_cast<std::size_t>(outcome)).fetch_add(1);
    }
    void set_mood(core::MoodLabel band, double valence, double, double) override {
        mood_sets.fetch_add(1);
        mood_band.store(static_cast<int>(band));
        mood_valence.store(valence);
    }
    void set_personality_profile(std::int64_t version, std::size_t examples, core::Timestamp) override {
        profile_version.store(version);
        profile_examples.store(static_cast<int>(examples));
    }

    void proactive_attempt() override { proactive_attempts.fetch_add(1); }
    void proactive_suppressed(core::ProactiveSuppression reason) override {
        proactive_refusals.at(static_cast<std::size_t>(reason)).fetch_add(1);
    }
    void proactive_sent() override { proactive_sends.fetch_add(1); }
    void activity_state(core::ActivityState state) override {
        activity_states.at(static_cast<std::size_t>(state)).fetch_add(1);
    }
    void turn_deferred(core::DeferredStatus status) override {
        deferred_statuses.at(static_cast<std::size_t>(status)).fetch_add(1);
    }
    void set_deferred_pending(std::size_t turns) override { deferred_pending.store(static_cast<int>(turns)); }
    void observe_tool_rounds(std::size_t rounds) override { tool_rounds.store(static_cast<int>(rounds)); }

    void set_waiting_chats(std::size_t chats) override { waiting_chats.store(static_cast<int>(chats)); }
    void brain_message_dropped(core::BrainDropReason reason) override {
        if (reason == core::BrainDropReason::lane_full) {
            lane_full_drops.fetch_add(1);
        } else {
            inflight_drops.fetch_add(1);
        }
    }
};

/* The `core::IMemoryStore` surface a Brain test does not script: every read is empty and every write succeeds. A
   fake in a test file derives from it and overrides the one or two calls its case is about, so a new store method is
   answered here once instead of in every fake. */
struct NullMemoryStore : core::IMemoryStore {
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> save(core::TraceId,
                                                                                         core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    attach_media_text(core::TraceId, core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_embedding(core::TraceId, core::ChatId, core::MessageId, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t) override {
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::SearchHit>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::size_t, core::Error>>
    remove_older_than(core::TraceId, core::Timestamp) override {
        co_return std::size_t{0};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    upsert_fact(core::TraceId, core::UserFact) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId, core::ChatId, double, std::size_t) override {
        co_return std::vector<core::UserFact>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::PersonalityProfile>, core::Error>>
    current_personality(core::TraceId) override {
        co_return std::optional<core::PersonalityProfile>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_personality_profile(core::TraceId, core::ProfileVersion, std::vector<core::StyleExample>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId, core::ChatId) override {
        co_return std::optional<core::MoodRecord>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_mood_state(core::TraceId, core::MoodRecord) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::int64_t, core::Error>>
    save_note(core::TraceId, core::ChatId, std::string) override {
        co_return std::int64_t{0};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_note_embedding(core::TraceId, std::int64_t, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
    notes_matching(core::TraceId, core::ChatId, std::string, std::size_t) override {
        co_return std::vector<core::Note>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
    similar_notes(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::NoteHit>{};
    }
    /* The web documents: not what this case scripts, so a document is "stored" and the read is empty. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    save_web_document(core::TraceId, core::web::ContentDocument, core::Timestamp) override {
        co_return true;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    recent_web_documents(core::TraceId, std::size_t) override {
        co_return std::vector<core::web::ContentDocument>{};
    }
};

/* What a scripted model answers the mood proposal with when the case is about something else: the state it asks for is
   the one the chat is already in. The shape is the schema's own, so the handler's parse accepts it. */
inline constexpr std::string_view kNeutralMoodAnswer =
    R"({"valence_delta": 0.0, "arousal_delta": 0.0, "energy_delta": 0.0})";

/* The mood engine over the rig's own store and telemetry: the reply's second tail asks one on every reply, so a case
   that does not script the mood still has one and its state is whatever that store answers. The clock is the epoch, so
   the elapsed-time step is zero — a case about time owns its own engine, as test_mood.cpp's do. */
inline std::shared_ptr<IMoodEngine> make_mood_engine(const std::shared_ptr<core::IMemoryStore>& store,
                                                     const std::shared_ptr<core::ITelemetry>& telemetry) {
    return create_mood_engine(store, telemetry, [] { return core::Timestamp{}; });
}

/* The test's zone is UTC, so an instant a case names is the local time a reader can check by hand: `utc_at` builds
   one from 2026-01-<day> at the hour and minute the case writes, and `utc_calendar` reads it back the way
   `platform::local_calendar` reads a host's zone. A month that is always 31 days long keeps the arithmetic between two
   cases simple. */
inline std::chrono::system_clock::time_point utc_at(int day, int hour, int minute) {
    const auto instant = std::chrono::sys_days{std::chrono::year{2026} / 1 / day} + std::chrono::hours{hour} +
                         std::chrono::minutes{minute};
    return std::chrono::system_clock::time_point{
        std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch())};
}

/* The inverse of `utc_calendar`, in the same zone: a day field past the month's end carries into the next month, the
   way the host's own mktime normalises it, because `next_quiet_end` asks for "day + 1". */
inline std::optional<std::int64_t> utc_to_unix(const platform::LocalCalendar& local) {
    if (local.month < 1 || local.month > 12) return std::nullopt;
    const std::chrono::year_month_day first{
        std::chrono::year{local.year}, std::chrono::month{static_cast<unsigned>(local.month)}, std::chrono::day{1}};
    const auto instant = std::chrono::sys_days{first} + std::chrono::days{local.day - 1} +
                         std::chrono::hours{local.hour} + std::chrono::minutes{local.minute} +
                         std::chrono::seconds{local.second};
    return std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch()).count();
}

inline std::optional<platform::LocalCalendar> utc_calendar(std::int64_t unix_seconds) {
    const auto instant = std::chrono::sys_seconds{std::chrono::seconds{unix_seconds}};
    const auto day = std::chrono::floor<std::chrono::days>(instant);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss parts{instant - day};
    return platform::LocalCalendar{static_cast<int>(date.year()),
                                   static_cast<int>(static_cast<unsigned>(date.month())),
                                   static_cast<int>(static_cast<unsigned>(date.day())),
                                   static_cast<int>(parts.hours().count()),
                                   static_cast<int>(parts.minutes().count()),
                                   static_cast<int>(parts.seconds().count())};
}

/* The activity engine over that zone and the production windows: the quiet hours and the chatting window at their
   documented defaults unless a case passes its own, so a case that is not about the state still has one. */
[[nodiscard]] inline std::shared_ptr<IActivityEngine>
make_activity_engine(const std::shared_ptr<core::ITelemetry>& telemetry, core::QuietHoursConfig quiet_hours = {},
                     core::PresenceConfig presence = {}) {
    return create_activity_engine(quiet_hours, presence, telemetry, utc_calendar);
}

/* The persona the reply is built on, as a value a test may replace between generations — which is exactly what the
   app's holder does when a reload swaps `llm.system_prompt`. `current()` copies, like every implementation has to:
   the reply hands the text to the prompt builder while another thread may be replacing it. */
class TestPromptSource final : public IPromptSource {
public:
    explicit TestPromptSource(std::string prompt)
        : prompt_(std::move(prompt)) {}

    [[nodiscard]] std::string current() const override {
        std::scoped_lock lock(mu_);
        return prompt_;
    }

    /* What a reload does to the app's holder: the next generation reads this. */
    void set(std::string prompt) {
        std::scoped_lock lock(mu_);
        prompt_ = std::move(prompt);
    }

private:
    mutable std::mutex mu_;
    std::string prompt_;
};

/* The sender id the lane tests call the husband; the predicate is the test's, exactly as it is `create_orchestrator`'s
   in production. Any nonzero id would do. */
inline constexpr core::UserId kHusbandUserId = 424242;
inline bool is_husband(const core::channel::MessageReceivedEvent& m) {
    return m.message.sender_user_id == kHusbandUserId;
}

/* A gate a handler can wait on and the test opens; a test that never opens it is still ended by stop()'s cancel. */
struct Gate {
    std::atomic<bool> open{false};
    [[nodiscard]] bool passed() const { return open.load(); }
    void release() { open.store(true); }
};

/* The order of the things a runner is responsible for; the pool thread pushes, the test reads under the mutex. */
struct OrderLog {
    mutable std::mutex mu;
    std::vector<std::string> items;
    void push(std::string what) {
        std::scoped_lock lock(mu);
        items.push_back(std::move(what));
    }
    [[nodiscard]] std::size_t size() const {
        std::scoped_lock lock(mu);
        return items.size();
    }
};

/* What a gated handler counts and what the test watches. A struct the test owns and passes in, so the observation
   outlives the move of the handler into the orchestrator. */
struct GateState {
    std::atomic<int> entered{0};
    std::atomic<int> peak{0};
    std::shared_ptr<Gate> gate = std::make_shared<Gate>();
};

/* Parks in short sleeps until its gate opens, then records the message's trace. Each handled message increments
   `entered` first, so a test can wait until a message is really inside handle() — counted and running — before it
   publishes the next one. `peak` is the most handle() bodies running at once: two means the lane let a second chat
   in, which is the one thing RULE-BRAIN-01 forbids. */
class GatedHandler final : public Handler<core::channel::MessageReceivedEvent> {
public:
    GatedHandler(std::shared_ptr<OrderLog> order, std::shared_ptr<GateState> state)
        : order_(std::move(order)),
          state_(std::move(state)) {}

    [[nodiscard]] aw::tpl::threading::tasks::Task<void> handle(core::channel::MessageReceivedEvent evt,
                                                               aw::tpl::threading::CancellationToken cancel) override {
        state_->entered.fetch_add(1);
        enter();
        try {
            while (!state_->gate->passed())
                co_await aw::tpl::threading::tasks::async_sleep(std::chrono::milliseconds{1}, cancel);
        } catch (const aw::tpl::OperationCanceledException&) {
            leave();
            co_return;
        }
        order_->push(evt.trace_id);
        leave();
    }

private:
    void enter() {
        const int now = inside_.fetch_add(1) + 1;
        for (int seen = state_->peak.load(); now > seen; seen = state_->peak.load()) {
            if (state_->peak.compare_exchange_weak(seen, now)) break;
        }
    }
    void leave() { inside_.fetch_sub(1); }

    std::shared_ptr<OrderLog> order_;
    std::shared_ptr<GateState> state_;
    std::atomic<int> inside_{0};
};

/* `id` is the message's own sequence within the chat: the order the runner keeps. `sender` defaults to an id no
   test pins as the husband's. */
inline core::channel::MessageReceivedEvent event_for(std::string_view trace, core::ChatId chat, core::MessageId id,
                                                     std::string_view text, core::UserId sender = 0) {
    core::channel::MessageReceivedEvent evt;
    evt.trace_id = trace;
    evt.message.chat_id = chat;
    evt.message.message_id = id;
    evt.message.text = text;
    evt.message.sender_user_id = sender;
    return evt;
}

/* Polls until `pred` holds or the deadline passes; a handler runs on a pool thread, so this is the only hand-off. */
inline bool wait_until(const std::function<bool()>& pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (!pred() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    return pred();
}

/* The production shape with every seam in the test's hands: an Orchestrator whose one handler is the real
   EchoHandler, built with the rig's delay policy, sleeper and clock. What the old Orchestrator constructor hid in
   one call is now two injected pieces, which is the point of the split. */
inline std::unique_ptr<Orchestrator> make_echo_orchestrator(std::shared_ptr<aw::tobus::IEventBus> bus,
                                                            std::shared_ptr<core::ITelemetry> telemetry,
                                                            std::shared_ptr<EchoDelayPolicy> delay, sleep_fn sleep,
                                                            steady_clock_fn clock, HandlerLimits limits = {}) {
    auto orchestrator = std::make_unique<Orchestrator>(bus, telemetry);
    orchestrator->add_handler<core::channel::MessageReceivedEvent>(
        std::make_unique<EchoHandler>(std::move(bus), std::move(telemetry), std::move(delay), std::move(sleep),
                                      std::move(clock)),
        limits);
    return orchestrator;
}

} // namespace aw::smlq_sfw::brain::testing

#endif // BRAIN_TESTS_TESTING_HPP
