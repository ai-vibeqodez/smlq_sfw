/** @file test_web_chunks.cpp The poll's ingestion: the chunker's size, overlap, code-point bound and 16-chunk cap;
    a pass that stores at most five new documents and reads no feed after them; and a stored document's chunks stored
    under its row and embedded once each, a failed embedding being one Warn and a chunk that stays */

#include "log_capture.hpp"
#include "web_fixture.hpp"
#include "wiring/web_ingest.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace app = aw::smlq_sfw::app::wiring;
namespace wfix = aw::smlq_sfw::app::testing::web;

namespace {

using wfix::after;
using wfix::document;
using wfix::Documents;
using wfix::EventSink;
using wfix::FakeLlm;
using wfix::FakeSource;
using wfix::FakeStore;
using wfix::kInterval;
using wfix::kWindow;
using wfix::Recorder;
using wfix::run_to_cancel;
using wfix::ScriptedSleep;
using wfix::StepClock;

std::vector<std::size_t> sizes(const std::vector<std::string>& chunks) {
    std::vector<std::size_t> result;
    result.reserve(chunks.size());
    for (const auto& chunk : chunks)
        result.push_back(chunk.size());
    return result;
}

/* The poll over the rig's scripted source, store, client and telemetry; `llm` empty is the shape that embeds
   nothing. The clock and the sleeper are the rig's, set by the case before `run_to_cancel`. */
app::WebIngest make_ingest(const std::shared_ptr<FakeSource>& source, const std::shared_ptr<FakeStore>& store,
                           std::shared_ptr<core::llm::ILLMClient> llm, const std::shared_ptr<Recorder>& telemetry,
                           const std::shared_ptr<aw::tobus::InProcessBus>& bus, const std::shared_ptr<StepClock>& clock,
                           const ScriptedSleep& sleep, std::vector<std::string> feeds = {"https://example.com/feed"}) {
    return app::WebIngest{source,         store,
                          std::move(llm), bus,
                          telemetry,      std::move(feeds),
                          kWindow,        [clock] { return (*clock)(); },
                          sleep,          core::make_trace_id_fn(std::make_shared<core::SequentialTraceIdSource>())};
}

} // namespace

/* The pieces are 800 code points, the next one 120 code points inside the last, and a long text keeps its first 16
   pieces and no more: 12,000 code points — a document's cap — end at 11,000, so the tail of a full-length document is
   left out by design rather than cut into a short piece. */
TEST_CASE("app: web text is chunked into 800-character pieces 120 apart, at most 16", "[app][web]") {
    CHECK(app::chunk_web_text("").empty());

    const std::string exact(app::kWebChunkChars, 'a');
    const auto one = app::chunk_web_text(exact);
    REQUIRE(one.size() == 1);
    CHECK(one.at(0) == exact);

    const std::string two_thousand(2000, 'x');
    const auto three = app::chunk_web_text(two_thousand);
    REQUIRE(three.size() == 3);
    CHECK(sizes(three) == std::vector<std::size_t>{800, 800, 640});
    /* The overlap: each piece after the first starts 120 characters before where the last one ended. */
    CHECK(three.at(1) == two_thousand.substr(680, 800));
    CHECK(three.at(1).substr(0, 120) == three.at(0).substr(680));
    CHECK(three.at(2) == two_thousand.substr(1360));

    const std::string full(12000, 'y');
    const auto sixteen = app::chunk_web_text(full);
    REQUIRE(sixteen.size() == 16);
    CHECK(sixteen.back() == full.substr(std::size_t{15} * 680, 800));

    /* Code points, as the document cap counts them: 800 Cyrillic letters are one piece of 1,600 bytes, and the piece
       after them starts 680 letters in — never inside a two-byte character. */
    std::string cyrillic;
    for (std::size_t index = 0; index < 801; ++index)
        cyrillic += "\xd1\x8f";
    const auto two = app::chunk_web_text(cyrillic);
    REQUIRE(two.size() == 2);
    CHECK(two.at(0).size() == 1600);
    CHECK(two.at(1) == cyrillic.substr(std::size_t{2} * 680));
    CHECK(two.at(1).size() == 242);
}

/* A pass stores at most kWebDocumentsPerPoll new documents: the sixth is never offered to the store, and no feed after
   the one that filled the pass is read — the rest wait for the next poll, which the dedup window lets skip what the
   last one took. */
TEST_CASE("app: a poll stores at most five new documents and reads no feed after them", "[app][web]") {
    auto source = std::make_shared<FakeSource>();
    auto store = std::make_shared<FakeStore>();
    auto telemetry = std::make_shared<Recorder>();
    auto clock = std::make_shared<StepClock>();
    clock->instants = {after(kInterval), after(2 * kInterval)};
    ScriptedSleep sleep;
    sleep.allowed = 2;
    const std::vector<core::web::ContentDocument> seven{document("a", "1"), document("b", "2"), document("c", "3"),
                                                        document("d", "4"), document("e", "5"), document("f", "6"),
                                                        document("g", "7")};
    source->script = {Documents{seven}, Documents{seven}};
    auto ingest = make_ingest(source, store, nullptr, telemetry, std::make_shared<aw::tobus::InProcessBus>(), clock,
                              sleep, {"https://example.com/feed", "https://example.org/rss"});
    run_to_cancel(ingest);

    CHECK(telemetry->stored.load() == 10);
    CHECK(telemetry->duplicate.load() == 0);
    /* Two passes of five: the second feed is read in neither, and the seventh document is offered in neither. */
    REQUIRE(store->offered.size() == 10);
    CHECK(source->asked == std::vector<std::string>{"https://example.com/feed", "https://example.com/feed"});
    for (const auto& offered : store->offered) {
        CHECK(offered.document.canonical_url != "https://example.com/g");
    }
    CHECK(store->offered.at(4).document.excerpt == "5");
}

/* A stored document is split under its row and every chunk is embedded once, in order; one failed embedding is one
   Warn naming the chunk's place and the code — never its text — and the chunk stays stored for the next one to be
   asked. The document itself was published before any of it. */
TEST_CASE("app: a stored document is chunked and each chunk embedded once; a failed embedding leaves the chunk",
          "[app][web][e2e][E2E-WEB-16]") {
    smlq_test::LogCapture logs;
    auto source = std::make_shared<FakeSource>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<Recorder>();
    auto clock = std::make_shared<StepClock>();
    clock->instants = {after(kInterval)};
    ScriptedSleep sleep;
    sleep.allowed = 1;
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    EventSink sink;
    const auto subscription = bus->subscribe<core::events::WebContentEvent>(sink);
    llm->fail_at = {1};
    const std::string text(2000, 'z');
    source->script = {Documents{std::vector<core::web::ContentDocument>{document("a", text)}}};
    auto ingest = make_ingest(source, store, llm, telemetry, bus, clock, sleep);

    run_to_cancel(ingest);
    bus->drain().wait();

    REQUIRE(store->chunks.size() == 1);
    CHECK(store->chunks.at(0).document_id == 7);
    REQUIRE(store->chunks.at(0).texts.size() == 3);
    CHECK(sizes(store->chunks.at(0).texts) == std::vector<std::size_t>{800, 800, 640});
    CHECK(llm->inputs == store->chunks.at(0).texts);
    /* The second chunk's vector was never offered; the first's and the third's were, under their row ids. */
    CHECK(store->chunk_embeddings ==
          std::vector<std::pair<std::int64_t, std::string>>{{700, "scripted-embed"}, {702, "scripted-embed"}});
    CHECK(telemetry->embeddings_ok.load() == 2);
    CHECK(telemetry->embeddings_error.load() == 1);
    CHECK(telemetry->stored.load() == 1);
    {
        std::scoped_lock lock(sink.received->mu);
        REQUIRE(sink.received->events.size() == 1);
    }

    const auto warn = logs.warn_containing("WEB_CHUNK_UNEMBEDDED");
    REQUIRE_FALSE(warn.empty());
    CHECK(warn.find("trace_id=0000000000000001") != std::string::npos);
    CHECK(warn.find("chunk=2") != std::string::npos);
    CHECK(warn.find("code=llm_unavailable") != std::string::npos);
    CHECK(logs.count_warnings_containing("WEB_CHUNK_UNEMBEDDED") == 1);
    /* The text is in no line at any level. */
    CHECK_FALSE(logs.any_line_contains("zzzz"));
}

/* A shutdown during the embeddings ends the stage between two chunks: the one in flight is stored with its vector, the
   rest are not asked for, and every chunk of the document stays stored. */
TEST_CASE("app: a cancellation between two chunks leaves the rest stored and unembedded", "[app][web]") {
    auto source = std::make_shared<FakeSource>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<Recorder>();
    auto clock = std::make_shared<StepClock>();
    clock->instants = {after(kInterval)};
    ScriptedSleep sleep;
    sleep.allowed = 1;
    source->script = {Documents{std::vector<core::web::ContentDocument>{document("a", std::string(2000, 'q'))}}};
    auto ingest = make_ingest(source, store, llm, telemetry, std::make_shared<aw::tobus::InProcessBus>(), clock, sleep);
    aw::tpl::threading::CancellationTokenSource cancel;
    llm->on_embed = [&cancel] { cancel.cancel(); };

    wfix::run_to_cancel(ingest, cancel);

    REQUIRE(store->chunks.size() == 1);
    CHECK(store->chunks.at(0).texts.size() == 3);
    CHECK(llm->inputs.size() == 1);
    CHECK(store->chunk_embeddings.size() == 1);
    CHECK(telemetry->embeddings_ok.load() == 1);
    /* The next poll never comes: the loop saw the cancellation and ended. */
    CHECK(sleep.waits->size() == 1);
}

/* Without a client the chunks are still stored and nothing is embedded or warned: the shape a rig that is not about
   embeddings gets, and the one the dedup case over the real store runs with. */
TEST_CASE("app: with no embedding client the chunks are stored and nothing is embedded", "[app][web]") {
    smlq_test::LogCapture logs;
    auto source = std::make_shared<FakeSource>();
    auto store = std::make_shared<FakeStore>();
    auto telemetry = std::make_shared<Recorder>();
    auto clock = std::make_shared<StepClock>();
    clock->instants = {after(kInterval)};
    ScriptedSleep sleep;
    sleep.allowed = 1;
    source->script = {Documents{std::vector<core::web::ContentDocument>{document("a", "short text")}}};
    auto ingest =
        make_ingest(source, store, nullptr, telemetry, std::make_shared<aw::tobus::InProcessBus>(), clock, sleep);

    run_to_cancel(ingest);

    REQUIRE(store->chunks.size() == 1);
    CHECK(store->chunks.at(0).texts == std::vector<std::string>{"short text"});
    CHECK(store->chunk_embeddings.empty());
    CHECK(telemetry->embeddings_ok.load() == 0);
    CHECK(logs.count_warnings_containing("WEB_CHUNK") == 0);
}
