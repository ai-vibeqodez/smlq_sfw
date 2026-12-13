/** @file test_memory_writer.cpp The app's MemoryWriter: both facts persist with their direction and their embedding —
    a sent photo with its kind —
    a failure is left to the store, the media text attaches to its message and is embedded after it, an empty
    placeholder is stored without one, start/stop are idempotent, and the embedding half it shares with History
    import attaches to a row someone else stored */

#include "core/events/channel.hpp"
#include "core/events/memory.hpp"
#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/trace_id.hpp"
#include "log_capture.hpp"
#include "wiring/memory_writer.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace app = aw::smlq_sfw::app::wiring;
namespace tasks = aw::tpl::threading::tasks;

namespace {

/* Records what the writer asked it to store; `fail` turns every save into the store's own failure and `fail_attach`
   the media attach into its own. The call order is the contract the writer promises: the message is stored — or its
   media text attached — before its embedding is attached. */
struct FakeStore final : core::IMemoryStore {
    std::mutex mu;
    std::vector<core::MemoryMessage> saved;
    std::vector<core::MemoryMessage> attached;
    std::vector<core::MessageId> embedding_ids;
    std::vector<std::string> embedding_models;
    std::vector<std::vector<float>> embedding_vectors;
    std::vector<std::string> order;
    int reads = 0;
    bool fail = false;
    bool fail_attach = false;

    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save(core::TraceId trace_id,
                                                                     core::MemoryMessage message) override {
        std::scoped_lock lock(mu);
        order.emplace_back("save");
        saved.push_back(std::move(message));
        if (fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    attach_media_text(core::TraceId trace_id, core::MemoryMessage message) override {
        std::scoped_lock lock(mu);
        order.emplace_back("attach");
        attached.push_back(std::move(message));
        if (fail_attach) {
            co_return std::unexpected(core::Error{core::ErrorCode::memory_schema_error, "scripted", trace_id});
        }
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save_embedding(core::TraceId, core::ChatId,
                                                                               core::MessageId message_id,
                                                                               std::string model,
                                                                               std::vector<float> vector) override {
        std::scoped_lock lock(mu);
        order.emplace_back("embedding");
        embedding_ids.push_back(message_id);
        embedding_models.push_back(std::move(model));
        embedding_vectors.push_back(std::move(vector));
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t) override {
        ++reads;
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

/* The model as far as the writer sees it: one vector, or a scripted failure. */
struct FakeLlm final : core::llm::ILLMClient {
    std::mutex mu;
    std::vector<std::string> embedded;
    std::atomic<int> embed_calls{0};
    std::optional<core::ErrorCode> fail_with;

    aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        co_return std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "unused", request.trace_id});
    }
    aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest request) override {
        ++embed_calls;
        std::scoped_lock lock(mu);
        embedded.push_back(request.input);
        if (fail_with) {
            co_return std::unexpected(core::Error{*fail_with, "scripted", request.trace_id});
        }
        co_return core::llm::EmbeddingResponse{.model = "nomic-embed-test", .vector = {1.0F, 0.0F}};
    }
};

/* The embedding counter the writer reports: one per call, with the bounded label. */
struct RecordingTelemetry final : core::ITelemetry {
    std::atomic<int> ok{0};
    std::atomic<int> error{0};
    std::atomic<int> mismatch{0};

    void embedding_request(core::EmbeddingStatus status) override {
        switch (status) {
        case core::EmbeddingStatus::ok:
            ++ok;
            break;
        case core::EmbeddingStatus::dimension_mismatch:
            ++mismatch;
            break;
        case core::EmbeddingStatus::error:
            ++error;
            break;
        }
    }
};

core::Timestamp at(std::int64_t unix_seconds) {
    return core::Timestamp{std::chrono::seconds{unix_seconds}};
}

} // namespace

TEST_CASE("app: both conversation facts are stored with their direction and Telegram ids", "[app][memory]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();
    writer.start(); /* idempotent */

    bus->publish(core::channel::MessageReceivedEvent{core::SequentialTraceIdSource::for_index(1),
                                                     core::channel::IncomingMessage{.chat_id = 7,
                                                                                    .message_id = 100,
                                                                                    .sender_user_id = 11,
                                                                                    .received_at = at(1765000000),
                                                                                    .text = "from the husband",
                                                                                    .attachment = std::nullopt}});
    bus->drain().wait();
    writer.stop();
    writer.stop(); /* idempotent */

    std::scoped_lock lock(store->mu);
    REQUIRE(store->saved.size() == 1);
    REQUIRE(store->saved.front().message_id == 100);
    REQUIRE(store->saved.front().text == "from the husband");
    REQUIRE(store->saved.front().sender_user_id == 11);
    REQUIRE(store->saved.front().direction == core::MessageDirection::incoming);
    REQUIRE(store->saved.front().created_at == at(1765000000));
    REQUIRE(store->saved.front().source == "live");
}

/* A reply's id and direction come from the sent fact, and its embedding follows its save like every other message. */
TEST_CASE("app: a delivered reply is stored as out and embedded after its save", "[app][memory][RULE-MEMORY-01]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();

    bus->publish(core::channel::MessageSentEvent{core::SequentialTraceIdSource::for_index(2), 7, 101, 11,
                                                 at(1765000001), "the reply"});
    bus->drain().wait();
    writer.stop();

    std::scoped_lock lock(store->mu);
    REQUIRE(store->saved.size() == 1);
    REQUIRE(store->saved.front().message_id == 101);
    REQUIRE(store->saved.front().direction == core::MessageDirection::outgoing);
    REQUIRE(store->saved.front().text == "the reply");
    REQUIRE(store->order == std::vector<std::string>{"save", "embedding"});
    REQUIRE(store->embedding_ids == std::vector<core::MessageId>{101});
    REQUIRE(store->embedding_models == std::vector<std::string>{"nomic-embed-test"});
    REQUIRE(store->embedding_vectors == std::vector<std::vector<float>>{{1.0F, 0.0F}});
    std::scoped_lock llm_lock(llm->mu);
    REQUIRE(llm->embedded == std::vector<std::string>{"the reply"});
    REQUIRE(telemetry->ok.load() == 1);
}

/* A photo she sent is a delivered turn too: the channel's sent fact carries the photo's kind, so the stored row keeps
   its provenance and a prompt renders it behind `[photo] `, and its caption — the fact's text — is embedded like any
   other. One without a caption is the media placeholder, stored without an embedding. */
TEST_CASE("app: a delivered photo is stored as out with its kind, and embedded only with its caption",
          "[app][memory][RULE-MEMORY-01]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();

    /* One at a time: two deliveries of one handler run concurrently, so their rows reach the store in no order. */
    bus->publish(core::channel::MessageSentEvent{core::SequentialTraceIdSource::for_index(2), 7, 101, 11,
                                                 at(1765000001), "look", core::MessageKind::image});
    bus->drain().wait();
    bus->publish(core::channel::MessageSentEvent{core::SequentialTraceIdSource::for_index(3), 7, 102, 11,
                                                 at(1765000002), "", core::MessageKind::image});
    bus->drain().wait();
    writer.stop();

    std::scoped_lock lock(store->mu);
    REQUIRE(store->saved.size() == 2);
    REQUIRE(store->saved.at(0).kind == core::MessageKind::image);
    REQUIRE(store->saved.at(0).direction == core::MessageDirection::outgoing);
    REQUIRE(store->saved.at(0).text == "look");
    REQUIRE(store->saved.at(1).kind == core::MessageKind::image);
    REQUIRE(store->saved.at(1).text.empty());
    REQUIRE(store->embedding_ids == std::vector<core::MessageId>{101});
}

/* A store that refuses every write is the store's own Error line and metric: the writer neither retries nor lets
   the failure escape the delivery, which is what keeps a reply independent of persistence. */
TEST_CASE("app: a failed write is left to the store and does not stop the writer",
          "[app][memory][RULE-MEMORY-02][E2E-MEMORY-04]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    store->fail = true;
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();

    bus->publish(core::channel::MessageReceivedEvent{core::SequentialTraceIdSource::for_index(3),
                                                     core::channel::IncomingMessage{.chat_id = 7,
                                                                                    .message_id = 1,
                                                                                    .sender_user_id = 11,
                                                                                    .received_at = at(1),
                                                                                    .text = {},
                                                                                    .attachment = std::nullopt}});
    bus->drain().wait();
    writer.stop();

    std::scoped_lock lock(store->mu);
    REQUIRE(store->saved.size() == 1);
    /* No save, no embedding: the vector would have nothing to hang off. */
    REQUIRE(store->embedding_ids.empty());
    REQUIRE(llm->embed_calls.load() == 0);
}

/* An embedding failure is one Warn and one counter; the message that caused it is already stored, and the next
   message is still embedded. The label separates the one failure an operator fixes in config. */
TEST_CASE("app: a failed embedding never loses the stored message", "[app][memory][RULE-MEMORY-05][E2E-MEMORY-06]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    llm->fail_with = core::ErrorCode::embedding_dimension_mismatch;
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();

    bus->publish(core::channel::MessageReceivedEvent{core::SequentialTraceIdSource::for_index(4),
                                                     core::channel::IncomingMessage{.chat_id = 7,
                                                                                    .message_id = 2,
                                                                                    .sender_user_id = 11,
                                                                                    .received_at = at(2),
                                                                                    .text = "first",
                                                                                    .attachment = std::nullopt}});
    bus->drain().wait();

    {
        std::scoped_lock lock(store->mu);
        REQUIRE(store->saved.size() == 1);
        REQUIRE(store->embedding_ids.empty());
    }
    REQUIRE(telemetry->mismatch.load() == 1);

    llm->fail_with.reset();
    bus->publish(core::channel::MessageReceivedEvent{core::SequentialTraceIdSource::for_index(5),
                                                     core::channel::IncomingMessage{.chat_id = 7,
                                                                                    .message_id = 3,
                                                                                    .sender_user_id = 11,
                                                                                    .received_at = at(3),
                                                                                    .text = "second",
                                                                                    .attachment = std::nullopt}});
    bus->drain().wait();
    writer.stop();

    std::scoped_lock lock(store->mu);
    REQUIRE(store->saved.size() == 2);
    REQUIRE(store->embedding_ids == std::vector<core::MessageId>{3});
    REQUIRE(telemetry->ok.load() == 1);
}

/* The hoisted embedding half, as History import binds it: the vector hangs off the row the caller already stored, and
   a failed embed is the returned error — one Warn at the caller — with no second write. */
TEST_CASE("app: the embedding hook attaches a stored message's vector", "[app][memory]") {
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    const auto hook = app::make_embed_hook(store, llm, telemetry);
    core::MemoryMessage message;
    message.chat_id = 7;
    message.message_id = 55;
    message.sender_user_id = 11;
    message.direction = core::MessageDirection::incoming;
    message.text = "imported";
    message.created_at = at(1);

    REQUIRE(hook(core::SequentialTraceIdSource::for_index(6), message).result());
    {
        std::scoped_lock lock(store->mu);
        /* No save: the importer owns the row, and the hook only attaches the vector to it. */
        REQUIRE(store->saved.empty());
        REQUIRE(store->order == std::vector<std::string>{"embedding"});
        REQUIRE(store->embedding_ids == std::vector<core::MessageId>{55});
        REQUIRE(store->embedding_models == std::vector<std::string>{"nomic-embed-test"});
        REQUIRE(store->embedding_vectors == std::vector<std::vector<float>>{{1.0F, 0.0F}});
    }
    {
        std::scoped_lock lock(llm->mu);
        REQUIRE(llm->embedded == std::vector<std::string>{"imported"});
    }
    REQUIRE(telemetry->ok.load() == 1);

    llm->fail_with = core::ErrorCode::llm_unavailable;
    message.message_id = 56;
    message.text = "second";
    const auto refused = hook(core::SequentialTraceIdSource::for_index(7), message).result();
    REQUIRE_FALSE(refused);
    REQUIRE(refused.error().code == core::ErrorCode::llm_unavailable);
    {
        std::scoped_lock lock(store->mu);
        REQUIRE(store->embedding_ids == std::vector<core::MessageId>{55});
    }
    REQUIRE(telemetry->error.load() == 1);
}

/* The two subscriptions are unordered, so the text may arrive before or after its message row did; either way the
   store upserts it and the embedding follows the same order as for a typed message. */
TEST_CASE("app: a media text is attached to its message and embedded after it",
          "[app][memory][RULE-MEMORY-01][E2E-MEMORY-03]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();

    bus->publish(core::events::MediaTextEvent{core::SequentialTraceIdSource::for_index(8), 7, 100, 11, at(1765000000),
                                              core::MessageKind::voice, "his spoken words"});
    bus->drain().wait();
    writer.stop();

    std::scoped_lock lock(store->mu);
    REQUIRE(store->attached.size() == 1);
    REQUIRE(store->attached.front().chat_id == 7);
    REQUIRE(store->attached.front().message_id == 100);
    REQUIRE(store->attached.front().sender_user_id == 11);
    REQUIRE(store->attached.front().direction == core::MessageDirection::incoming);
    REQUIRE(store->attached.front().created_at == at(1765000000));
    REQUIRE(store->attached.front().kind == core::MessageKind::voice);
    REQUIRE(store->attached.front().text == "his spoken words");
    /* No `save`: the row is the arrival's, and the event only fills in its text. */
    REQUIRE(store->saved.empty());
    REQUIRE(store->order == std::vector<std::string>{"attach", "embedding"});
    REQUIRE(store->embedding_ids == std::vector<core::MessageId>{100});
    std::scoped_lock llm_lock(llm->mu);
    REQUIRE(llm->embedded == std::vector<std::string>{"his spoken words"});
    REQUIRE(telemetry->ok.load() == 1);
}

/* A store that cannot take the text is one Warn and no embedding: the vector would have no text to stand for, and the
   reply is not involved. */
TEST_CASE("app: a failed media attach is one Warn and no embedding", "[app][memory][RULE-MEMORY-01]") {
    smlq_test::LogCapture capture;
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    store->fail_attach = true;
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();

    bus->publish(core::events::MediaTextEvent{core::SequentialTraceIdSource::for_index(9), 7, 101, 11, at(1765000000),
                                              core::MessageKind::voice, "lost words"});
    bus->drain().wait();
    writer.stop();

    {
        std::scoped_lock lock(store->mu);
        REQUIRE(store->attached.size() == 1);
        REQUIRE(store->embedding_ids.empty());
    }
    REQUIRE(llm->embed_calls.load() == 0);
    REQUIRE_FALSE(capture.warn_containing("app: media text skipped").empty());
}

/* The arrival of a voice note stores its row with no text yet: an embedding of nothing is not a failure to report,
   and the MediaTextEvent that follows is the text's real input. */
TEST_CASE("app: a media message's empty placeholder is stored without an embedding", "[app][memory][RULE-MEMORY-01]") {
    smlq_test::LogCapture capture;
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    auto store = std::make_shared<FakeStore>();
    auto llm = std::make_shared<FakeLlm>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    app::MemoryWriter writer{bus, store, llm, telemetry};
    writer.start();

    const core::channel::Attachment note{.kind = core::channel::MediaKind::voice,
                                         .file_id = 900,
                                         .unique_id = "unique-1",
                                         .size_bytes = 8'192,
                                         .duration_seconds = 42,
                                         .data = {}};
    bus->publish(core::channel::MessageReceivedEvent{core::SequentialTraceIdSource::for_index(10),
                                                     core::channel::IncomingMessage{.chat_id = 7,
                                                                                    .message_id = 102,
                                                                                    .sender_user_id = 11,
                                                                                    .received_at = at(1765000002),
                                                                                    .text = {},
                                                                                    .attachment = note}});
    bus->drain().wait();
    writer.stop();

    std::scoped_lock lock(store->mu);
    REQUIRE(store->saved.size() == 1);
    REQUIRE(store->saved.front().text.empty());
    REQUIRE(store->order == std::vector<std::string>{"save"});
    REQUIRE(llm->embed_calls.load() == 0);
    /* Silence is the design: the skip is no Warn at all. */
    REQUIRE(capture.warn_containing("embedding skipped").empty());
}
