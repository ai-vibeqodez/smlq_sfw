/** @file test_retention.cpp next_daily_run on a fixed calendar, and the job's cutoff after its first wake-up */

#include "core/storage/memory_store.hpp"
#include "wiring/retention.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace app = aw::smlq_sfw::app::wiring;
namespace tasks = aw::tpl::threading::tasks;
namespace plat = aw::smlq_sfw::platform;

namespace {

/* A fixed calendar: the fields are UTC, so the expected instants are the ones a reader can check by hand. */
std::optional<plat::LocalCalendar> utc_calendar(std::int64_t unix_seconds) {
    const auto instant = std::chrono::sys_seconds{std::chrono::seconds{unix_seconds}};
    const auto day = std::chrono::floor<std::chrono::days>(instant);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss parts{instant - day};
    return plat::LocalCalendar{static_cast<int>(date.year()),
                               static_cast<int>(static_cast<unsigned>(date.month())),
                               static_cast<int>(static_cast<unsigned>(date.day())),
                               static_cast<int>(parts.hours().count()),
                               static_cast<int>(parts.minutes().count()),
                               static_cast<int>(parts.seconds().count())};
}

/* Like mktime, a day field past the month's end carries into the next month: the job asks for "day + 1" and the
   host's inverse normalises it. */
std::optional<std::int64_t> utc_to_unix(const plat::LocalCalendar& local) {
    if (local.month < 1 || local.month > 12) return std::nullopt;
    const std::chrono::year_month_day first{
        std::chrono::year{local.year}, std::chrono::month{static_cast<unsigned>(local.month)}, std::chrono::day{1}};
    const auto instant = std::chrono::sys_days{first} + std::chrono::days{local.day - 1} +
                         std::chrono::hours{local.hour} + std::chrono::minutes{local.minute} +
                         std::chrono::seconds{local.second};
    return std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch()).count();
}

std::chrono::system_clock::time_point clock_at(std::int64_t unix_seconds) {
    return std::chrono::system_clock::time_point{std::chrono::seconds{unix_seconds}};
}

std::int64_t seconds_of(std::chrono::system_clock::time_point value) {
    return std::chrono::duration_cast<std::chrono::seconds>(value.time_since_epoch()).count();
}

/* 2025-12-09T02:00:00Z and its 03:00, the hour the cleanup runs at. */
constexpr std::int64_t kTwoAm = 1765245600;
constexpr std::int64_t kThreeAm = 1765249200;

/* Stores what retention asked for; no other call is made by the job. */
struct FakeStore final : core::IMemoryStore {
    std::mutex mu;
    std::vector<core::Timestamp> cutoffs;

    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save(core::TraceId, core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> attach_media_text(core::TraceId,
                                                                                  core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_embedding(core::TraceId, core::ChatId, core::MessageId, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t) override {
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::SearchHit>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    context_around(core::TraceId, core::ChatId, core::MessageId, std::size_t, std::size_t) override {
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::size_t, core::Error>>
    remove_older_than(core::TraceId, core::Timestamp cutoff) override {
        std::scoped_lock lock(mu);
        cutoffs.push_back(cutoff);
        co_return std::size_t{3};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> upsert_fact(core::TraceId, core::UserFact) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId, core::ChatId, double, std::size_t) override {
        co_return std::vector<core::UserFact>{};
    }
    /* Personality arrives with its own phase: the profile is not what this case scripts, so the surface answers the
       empty store and a save that stores nothing. */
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

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AttitudeRecord>, core::Error>>
    attitude(core::TraceId, core::ChatId) override {
        co_return std::optional<core::AttitudeRecord>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_attitude(core::TraceId, core::AttitudeRecord) override {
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
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<std::int64_t>, core::Error>>
    save_web_document(core::TraceId, core::web::ContentDocument, core::Timestamp) override {
        co_return std::optional<std::int64_t>{1};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    recent_web_documents(core::TraceId, std::size_t) override {
        co_return std::vector<core::web::ContentDocument>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<std::int64_t>, core::Error>>
    save_web_chunks(core::TraceId, std::int64_t, std::vector<std::string>) override {
        co_return std::vector<std::int64_t>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_web_chunk_embedding(core::TraceId, std::int64_t, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::WebChunkHit>, core::Error>>
    search_web_chunks(core::TraceId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::WebChunkHit>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::ProviderUsage>, core::Error>>
    provider_usage(core::TraceId, std::string, std::string) override {
        co_return std::optional<core::ProviderUsage>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    add_provider_usage(core::TraceId, std::string, std::string, core::ProviderUsage) override {
        co_return std::expected<void, core::Error>{};
    }
};

/* A clock the test advances by hand: the job reads it before the wait and after it. */
struct StepClock {
    std::chrono::system_clock::time_point operator()() const { return clock_at(calls++ == 0 ? kTwoAm : kThreeAm); }
    mutable int calls = 0;
};

/* The first wait is already over (no suspension); the second throws, which is how shutdown cancels a sleeper. */
struct CancelOnSecondSleep {
    tasks::detail::CancelableSleepAwaiter operator()(std::chrono::milliseconds,
                                                     aw::tpl::threading::CancellationToken token) const {
        if (++calls > 1) throw aw::tpl::OperationCanceledException{};
        return {std::chrono::milliseconds{0}, token};
    }
    mutable int calls = 0;
};

} // namespace

TEST_CASE("app: the cleanup runs at the next local 03:00, never now and never yesterday", "[app][memory][RETENTION]") {
    const auto local = &utc_calendar;
    const auto inverse = &utc_to_unix;
    SECTION("before 03:00 the same day") {
        REQUIRE(seconds_of(app::next_daily_run(clock_at(kTwoAm), 3, local, inverse)) == kThreeAm);
    }
    SECTION("after 03:00 the following day") {
        REQUIRE(seconds_of(app::next_daily_run(clock_at(kThreeAm + 3600), 3, local, inverse)) == kThreeAm + 86400);
    }
    SECTION("a month end rolls into the next month") {
        const auto now = utc_to_unix(plat::LocalCalendar{.year = 2025, .month = 12, .day = 31, .hour = 4});
        const auto expected = utc_to_unix(plat::LocalCalendar{.year = 2026, .month = 1, .day = 1, .hour = 3});
        REQUIRE(now.has_value());
        REQUIRE(expected.has_value());
        if (!now || !expected) return;
        REQUIRE(seconds_of(app::next_daily_run(clock_at(*now), 3, local, inverse)) == *expected);
    }
    SECTION("a host with no local zone waits a day rather than running at a wrong hour") {
        const auto no_zone = [](std::int64_t) -> std::optional<plat::LocalCalendar> { return std::nullopt; };
        REQUIRE(seconds_of(app::next_daily_run(clock_at(kTwoAm), 3, no_zone, inverse)) == kTwoAm + 86400);
    }
}

TEST_CASE("app: the retention job deletes what is older than storage.retention_days when 03:00 arrives",
          "[app][memory][RULE-MEMORY-03][E2E-MEMORY-12]") {
    auto store = std::make_shared<FakeStore>();
    auto trace_cutoffs = std::make_shared<std::vector<core::Timestamp>>();
    const auto prune = [trace_cutoffs](core::Timestamp cutoff) -> std::expected<std::size_t, core::Error> {
        trace_cutoffs->push_back(cutoff);
        return std::size_t{4};
    };
    app::RetentionJob job{store, 365, 7, prune, StepClock{}, &utc_calendar, &utc_to_unix, CancelOnSecondSleep{}};
    aw::tpl::threading::CancellationTokenSource cancel;
    tasks::TaskGroup group;
    std::exception_ptr error;
    tasks::co_spawn(group, job.run(cancel.token()), [&error](std::exception_ptr ep) { error = ep; });
    group.wait();
    REQUIRE(!error);

    std::scoped_lock lock(store->mu);
    REQUIRE(store->cutoffs.size() == 1);
    const auto expected = std::chrono::floor<std::chrono::milliseconds>(clock_at(kThreeAm) - std::chrono::days{365});
    REQUIRE(store->cutoffs.at(0) == expected);
    REQUIRE(trace_cutoffs->size() == 1);
    const auto expected_trace =
        std::chrono::floor<std::chrono::milliseconds>(clock_at(kThreeAm) - std::chrono::days{7});
    REQUIRE(trace_cutoffs->at(0) == expected_trace);
}
