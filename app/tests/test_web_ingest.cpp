/** @file test_web_ingest.cpp WebIngest: the poll cadence on an injected clock — one wake-up every fifteen minutes, each
    feed once — the dedup window the store is asked with, a repeat that stores and publishes nothing, a store failure
    that is one Warn and one counter while the poll goes on at its next interval, and one WebContentEvent per stored
    document */

#include "core/events/web.hpp"
#include "core/storage/memory_store.hpp"
#include "core/trace_id.hpp"
#include "log_capture.hpp"
#include "storage/memory_store_factory.hpp"
#include "test_env.hpp"
#include "wiring/web_ingest.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace app = aw::smlq_sfw::app::wiring;
namespace tasks = aw::tpl::threading::tasks;
namespace storage = aw::smlq_sfw::infra::storage;

namespace {

/* 2025-12-09T00:00:00Z, and the instants the clock answers in call order. */
constexpr std::int64_t kT0 = 1765238400;
constexpr auto kInterval = std::chrono::minutes{15};
constexpr auto kWindow = std::chrono::minutes{60};

core::Timestamp at(std::int64_t unix_seconds) {
    return core::Timestamp{std::chrono::seconds{unix_seconds}};
}

std::chrono::system_clock::time_point after(std::chrono::minutes offset) {
    return std::chrono::system_clock::time_point{std::chrono::seconds{kT0}} + offset;
}

/* One document of `path` under example.com with the given text. */
core::web::ContentDocument document(std::string path, std::string excerpt) {
    core::web::ContentDocument doc;
    doc.title = "T";
    doc.source_url = "https://example.com/feed";
    doc.canonical_url = "https://example.com/" + path;
    doc.excerpt = std::move(excerpt);
    doc.fetched_at = at(kT0);
    return doc;
}

using Documents = std::expected<std::vector<core::web::ContentDocument>, core::Error>;

/* The source as far as the poll sees it: every fetch answered from a script, one entry per call in order; past the
   script a fetch fails like a feed that is down. */
struct FakeSource final : core::web::IWebContentSource {
    std::vector<Documents> script;
    std::vector<std::string> asked;
    std::size_t next = 0;

    [[nodiscard]] tasks::Task<Documents> fetch(std::string url, core::TraceId) override {
        asked.push_back(std::move(url));
        if (next >= script.size()) {
            co_return std::unexpected(core::Error{core::ErrorCode::web_fetch_fail, "script exhausted"});
        }
        co_return std::move(script.at(next++));
    }
};

/* Records every document the poll offered the store with the cutoff it judged it by; `fail_next` makes the next save
   the store's own failure, and `answer` is what every other save says — stored or a repeat. */
struct FakeStore final : core::IMemoryStore {
    struct Offered {
        core::web::ContentDocument document;
        core::Timestamp cutoff;
    };
    std::vector<Offered> offered;
    bool fail_next = false;
    bool answer = true;

    [[nodiscard]] tasks::Task<std::expected<bool, core::Error>>
    save_web_document(core::TraceId, core::web::ContentDocument document, core::Timestamp cutoff) override {
        offered.push_back(Offered{std::move(document), cutoff});
        if (fail_next) {
            fail_next = false;
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted"});
        }
        co_return answer;
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    recent_web_documents(core::TraceId, std::size_t) override {
        co_return std::vector<core::web::ContentDocument>{};
    }
    /* Nothing else is what these cases script: every other call answers an empty store and a save that stores
       nothing. */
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
    [[nodiscard]] tasks::Task<std::expected<std::size_t, core::Error>> remove_older_than(core::TraceId,
                                                                                         core::Timestamp) override {
        co_return std::size_t{0};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> upsert_fact(core::TraceId, core::UserFact) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId, core::ChatId, double, std::size_t) override {
        co_return std::vector<core::UserFact>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::optional<core::PersonalityProfile>, core::Error>>
    current_personality(core::TraceId) override {
        co_return std::optional<core::PersonalityProfile>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_personality_profile(core::TraceId, core::ProfileVersion, std::vector<core::StyleExample>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId, core::ChatId) override {
        co_return std::optional<core::MoodRecord>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save_mood_state(core::TraceId,
                                                                                core::MoodRecord) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::int64_t, core::Error>> save_note(core::TraceId, core::ChatId,
                                                                                  std::string) override {
        co_return std::int64_t{0};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_note_embedding(core::TraceId, std::int64_t, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
    notes_matching(core::TraceId, core::ChatId, std::string, std::size_t) override {
        co_return std::vector<core::Note>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
    similar_notes(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::NoteHit>{};
    }
};

struct Recorder final : core::ITelemetry {
    std::atomic<int> stored{0};
    std::atomic<int> duplicate{0};
    std::atomic<int> error{0};

    void web_item(core::WebItemStatus status) override {
        switch (status) {
        case core::WebItemStatus::stored:
            ++stored;
            break;
        case core::WebItemStatus::duplicate:
            ++duplicate;
            break;
        case core::WebItemStatus::error:
            ++error;
            break;
        }
    }
};

/* The bus's one subscriber: a handler object, so the state it records into outlives the call by construction, and a
   coroutine that never suspends. */
struct EventSink {
    struct Received {
        std::mutex mu;
        std::vector<core::events::WebContentEvent> events;
    };
    std::shared_ptr<Received> received = std::make_shared<Received>();

    [[nodiscard]] tasks::Task<void> operator()(core::events::WebContentEvent event) const {
        std::scoped_lock lock(received->mu);
        received->events.push_back(std::move(event));
        co_return;
    }
};

/* A clock the test sets: the n-th read answers the n-th instant, the last one for every read after. */
struct StepClock {
    std::vector<std::chrono::system_clock::time_point> instants;
    mutable std::size_t calls = 0;

    [[nodiscard]] std::chrono::system_clock::time_point operator()() const {
        const auto index = calls < instants.size() ? calls : instants.size() - 1;
        ++calls;
        return instants.at(index);
    }
};

/* The sleeper never waits: the first `allowed` sleeps return at once, the one after them throws, which is how
   shutdown cancels the loop. Every wait asked for is recorded. */
struct ScriptedSleep {
    /* Shared: the poll holds a copy of this object inside its std::function, and the case reads the copy's record. */
    std::shared_ptr<std::vector<std::chrono::milliseconds>> waits =
        std::make_shared<std::vector<std::chrono::milliseconds>>();
    std::size_t allowed = 0;

    [[nodiscard]] tasks::detail::CancelableSleepAwaiter operator()(std::chrono::milliseconds delay,
                                                                   aw::tpl::threading::CancellationToken token) const {
        waits->push_back(delay);
        if (waits->size() > allowed) throw aw::tpl::OperationCanceledException{};
        return {std::chrono::milliseconds{0}, token};
    }
};

std::vector<std::string> canonicals(const std::vector<core::events::WebContentEvent>& events) {
    std::vector<std::string> result;
    result.reserve(events.size());
    for (const auto& event : events) {
        result.push_back(event.document.canonical_url);
    }
    return result;
}

/* Runs the loop to its cancellation and checks it ended without an error escaping. */
void run_to_cancel(app::WebIngest& ingest) {
    aw::tpl::threading::CancellationTokenSource cancel;
    tasks::TaskGroup group;
    std::exception_ptr error;
    tasks::co_spawn(group, ingest.run(cancel.token()), [&error](std::exception_ptr ep) { error = ep; });
    group.wait();
    REQUIRE(!error);
}

} // namespace

/* The cadence is the contract: the first poll is one interval after start, every poll reads each configured feed once
   in order, and the store judges every document of a poll against the wake-up less the window. Each stored document
   is one event, under the poll's trace. */
TEST_CASE("app: the web poll reads every feed every fifteen minutes and publishes each stored document",
          "[app][web][e2e][E2E-WEB-13]") {
    auto source = std::make_shared<FakeSource>();
    auto store = std::make_shared<FakeStore>();
    auto telemetry = std::make_shared<Recorder>();
    auto clock = std::make_shared<StepClock>();
    ScriptedSleep sleep;
    sleep.allowed = 2;
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    EventSink sink;
    auto subscription = bus->subscribe<core::events::WebContentEvent>(sink);
    const std::vector<std::string> feeds{"https://example.com/feed", "https://example.org/rss"};
    app::WebIngest ingest{source,
                          store,
                          bus,
                          telemetry,
                          feeds,
                          kWindow,
                          [clock] { return (*clock)(); },
                          sleep,
                          core::make_trace_id_fn(std::make_shared<core::SequentialTraceIdSource>())};
    clock->instants = {after(kInterval), after(2 * kInterval)};
    for (int poll = 0; poll < 2; ++poll) {
        source->script.emplace_back(
            std::vector<core::web::ContentDocument>{document("a", "one"), document("b", "two")});
        source->script.emplace_back(std::vector<core::web::ContentDocument>{document("c", "three")});
    }

    run_to_cancel(ingest);

    /* Two polls, each one wake-up in: three sleeps asked for, the third cancelled. */
    REQUIRE(sleep.waits->size() == 3);
    CHECK(sleep.waits->at(0) == kInterval);
    CHECK(sleep.waits->at(1) == kInterval);
    CHECK(sleep.waits->at(2) == kInterval);
    const std::vector<std::string> each_twice{feeds.at(0), feeds.at(1), feeds.at(0), feeds.at(1)};
    CHECK(source->asked == each_twice);
    REQUIRE(store->offered.size() == 6);
    CHECK(store->offered.at(0).cutoff == after(kInterval) - kWindow);
    CHECK(store->offered.at(3).cutoff == after(2 * kInterval) - kWindow);
    CHECK(store->offered.at(1).document.excerpt == "two");
    CHECK(telemetry->stored.load() == 6);
    CHECK(telemetry->duplicate.load() == 0);
    CHECK(telemetry->error.load() == 0);

    /* The bus delivers to a handler on the pool, concurrently and in no order of its own, so the six events are a
       set; the poll's order is the store's record above. */
    bus->drain().wait();
    std::scoped_lock lock(sink.received->mu);
    REQUIRE(sink.received->events.size() == 6);
    auto received = canonicals(sink.received->events);
    std::ranges::sort(received);
    CHECK(received == std::vector<std::string>{"https://example.com/a", "https://example.com/a",
                                               "https://example.com/b", "https://example.com/b",
                                               "https://example.com/c", "https://example.com/c"});
    /* One trace per poll, on its fetches, its saves and its events alike: three under each. */
    std::array<int, 2> per_poll{};
    for (const auto& event : sink.received->events) {
        CHECK(core::is_trace_id(event.trace_id));
        ++per_poll.at(event.trace_id == "0000000000000002" ? 1 : 0);
    }
    CHECK(per_poll == std::array<int, 2>{3, 3});
}

/* The dedup window, end to end over the real store: a repeat inside `web.dedup_minutes` stores nothing and publishes
   nothing; outside it, an unchanged excerpt is still the same document and a changed one is new. */
TEST_CASE("app: a repeat inside the dedup window adds nothing and a changed excerpt outside it is a new document",
          "[app][web][e2e][E2E-WEB-14]") {
    smlq_test::ScratchDatabase db{"web_ingest"};
    auto source = std::make_shared<FakeSource>();
    auto telemetry = std::make_shared<Recorder>();
    auto clock = std::make_shared<StepClock>();
    ScriptedSleep sleep;
    sleep.allowed = 4;
    auto created = storage::create_memory_store(db.path(), telemetry);
    REQUIRE(created);
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    EventSink sink;
    auto subscription = bus->subscribe<core::events::WebContentEvent>(sink);
    app::WebIngest ingest{source,
                          *created,
                          bus,
                          telemetry,
                          std::vector<std::string>{"https://example.com/feed"},
                          kWindow,
                          [clock] { return (*clock)(); },
                          sleep,
                          core::make_trace_id_fn(std::make_shared<core::SequentialTraceIdSource>())};
    clock->instants = {after(std::chrono::minutes{15}), after(std::chrono::minutes{30}),
                       after(std::chrono::minutes{135}), after(std::chrono::minutes{255})};
    /* Poll 1 holds two new documents; polls 2 and 3 the same two; poll 4 the first one changed. */
    const auto two = std::vector<core::web::ContentDocument>{document("a", "alpha"), document("b", "beta")};
    const auto revised =
        std::vector<core::web::ContentDocument>{document("a", "alpha, revised"), document("b", "beta")};
    source->script = {Documents{two}, Documents{two}, Documents{two}, Documents{revised}};

    run_to_cancel(ingest);

    CHECK(telemetry->stored.load() == 3);
    CHECK(telemetry->duplicate.load() == 5);
    CHECK(telemetry->error.load() == 0);
    bus->drain().wait();
    auto recent = (*created)->recent_web_documents(core::SequentialTraceIdSource::for_index(9), 10).result();
    REQUIRE(recent);
    REQUIRE(recent->size() == 3);
    CHECK(recent->at(0).excerpt == "alpha, revised");
    CHECK(recent->at(1).source_url == "https://example.com/feed");
    /* The changed document under the fourth poll's trace, the first poll's two under the first: the bus's delivery
       order is its own, so each event is judged by what it carries. */
    std::scoped_lock lock(sink.received->mu);
    REQUIRE(sink.received->events.size() == 3);
    std::vector<std::string> first_poll;
    first_poll.reserve(2);
    for (const auto& event : sink.received->events) {
        if (event.document.excerpt == "alpha, revised") {
            CHECK(event.document.canonical_url == "https://example.com/a");
            CHECK(event.trace_id == "0000000000000004");
            continue;
        }
        CHECK(event.trace_id == "0000000000000001");
        first_poll.push_back(event.document.canonical_url);
    }
    REQUIRE(first_poll.size() == 2);
    std::ranges::sort(first_poll);
    CHECK(first_poll == std::vector<std::string>{"https://example.com/a", "https://example.com/b"});
}

/* A store refusal is the store's Error line and the poll's one Warn, counted once; the document is not published, the
   feed is not fetched again until the next interval, and the next poll stores what it brings. */
TEST_CASE("app: a store failure is one Warn and the poll goes on at the next interval", "[app][web][e2e][E2E-WEB-15]") {
    smlq_test::LogCapture logs;
    auto source = std::make_shared<FakeSource>();
    auto store = std::make_shared<FakeStore>();
    auto telemetry = std::make_shared<Recorder>();
    auto clock = std::make_shared<StepClock>();
    ScriptedSleep sleep;
    sleep.allowed = 2;
    store->fail_next = true;
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    EventSink sink;
    auto subscription = bus->subscribe<core::events::WebContentEvent>(sink);
    app::WebIngest ingest{source,
                          store,
                          bus,
                          telemetry,
                          std::vector<std::string>{"https://example.com/feed"},
                          kWindow,
                          [clock] { return (*clock)(); },
                          sleep,
                          core::make_trace_id_fn(std::make_shared<core::SequentialTraceIdSource>())};
    clock->instants = {after(kInterval), after(2 * kInterval)};
    const auto one = std::vector<core::web::ContentDocument>{document("a", "private words")};
    source->script = {Documents{one}, Documents{one}};

    run_to_cancel(ingest);
    bus->drain().wait();

    CHECK(telemetry->error.load() == 1);
    CHECK(telemetry->stored.load() == 1);
    CHECK(telemetry->duplicate.load() == 0);
    /* One fetch per poll — the failed document was not retried, the poll waited its interval out — and the second
       poll's document was published. */
    CHECK(source->asked.size() == 2);
    REQUIRE(sleep.waits->size() == 3);
    CHECK(sleep.waits->at(1) == kInterval);
    REQUIRE(store->offered.size() == 2);
    {
        std::scoped_lock lock(sink.received->mu);
        REQUIRE(sink.received->events.size() == 1);
        CHECK(sink.received->events.at(0).trace_id == "0000000000000002");
    }
    const std::string warn = logs.warn_containing("WEB_DOCUMENT_UNSTORED");
    REQUIRE_FALSE(warn.empty());
    CHECK(warn.find("trace_id=0000000000000001") != std::string::npos);
    CHECK(warn.find("code=storage_query_fail") != std::string::npos);
    /* One Warn for one refusal; and the address, the title and the text are in no line. */
    CHECK(logs.count_warnings_containing("WEB_DOCUMENT_UNSTORED") == 1);
    CHECK_FALSE(logs.any_line_contains("example.com/a"));
    CHECK_FALSE(logs.any_line_contains("private words"));
}
