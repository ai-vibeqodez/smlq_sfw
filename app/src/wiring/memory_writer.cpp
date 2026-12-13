/** @file memory_writer.cpp The three subscriptions and their field mapping; the store owns the failure reporting, and
    the embedding follows the save — the same embedding half History import calls per imported message */

#include "wiring/memory_writer.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <expected>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app::wiring {
namespace {

/* The embedding half of the write: the message row is already there, and the vector hangs off it. The returned error
   is the embedding's, for the caller's own Warn — History import counts it with the record's source, the writer with
   the message's ids — and there is no retry: the next message is a better use of the embedding server than a second
   attempt at this one. */
aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
attach_embedding(std::shared_ptr<core::IMemoryStore> store, std::shared_ptr<core::llm::ILLMClient> llm,
                 std::shared_ptr<core::ITelemetry> telemetry, core::TraceId trace, core::ChatId chat_id,
                 core::MessageId message_id, std::string text) {
    auto embedding = co_await llm->embed(core::llm::EmbeddingRequest{.trace_id = trace, .input = text});
    telemetry->embedding_request(embedding ? core::EmbeddingStatus::ok
                                           : core::embedding_status(embedding.error().code));
    if (!embedding) co_return std::unexpected(std::move(embedding.error()));
    (void)co_await store->save_embedding(trace, chat_id, message_id, embedding->model, std::move(embedding->vector));
    co_return std::expected<void, core::Error>{};
}

/* The write order is the contract: the message is stored first, so a missing or mismatched embedding can only cost
   the recall of that message, never the message itself. An empty text is the media placeholder: its embedding would
   be the embedding of nothing, and the MediaTextEvent that follows is the text's real input, so it is skipped without
   a Warn — silence here is the design, not a failure. */
aw::tpl::threading::tasks::Task<void> remember(std::shared_ptr<core::IMemoryStore> store,
                                               std::shared_ptr<core::llm::ILLMClient> llm,
                                               std::shared_ptr<core::ITelemetry> telemetry, core::TraceId trace,
                                               core::MemoryMessage message) {
    const auto chat_id = message.chat_id;
    const auto message_id = message.message_id;
    const auto text = message.text;
    if (!co_await store->save(trace, std::move(message))) co_return;
    if (text.empty()) co_return;
    if (auto attached = co_await attach_embedding(store, llm, telemetry, trace, chat_id, message_id, text); !attached) {
        tel::Warn("app: embedding skipped trace={} chat={} msg={} code={} — the message stays stored", trace, chat_id,
                  message_id, attached.error().code_name());
    }
}

/* The media text's own write: the row may already be there (the ordinary path) or not yet (the event won the race
   with the message subscription), so the store upserts it and the embedding follows exactly as it does for a typed
   message. A failed attach ends the delivery with one Warn and no embedding — the vector would have no text to stand
   for. */
aw::tpl::threading::tasks::Task<void> remember_media_text(std::shared_ptr<core::IMemoryStore> store,
                                                          std::shared_ptr<core::llm::ILLMClient> llm,
                                                          std::shared_ptr<core::ITelemetry> telemetry,
                                                          core::TraceId trace, core::MemoryMessage message) {
    const auto chat_id = message.chat_id;
    const auto message_id = message.message_id;
    auto text = message.text;
    if (auto attached = co_await store->attach_media_text(trace, std::move(message)); !attached) {
        tel::Warn("app: media text skipped trace={} chat={} msg={} code={} — the text is lost, the reply is not", trace,
                  chat_id, message_id, attached.error().code_name());
        co_return;
    }
    if (text.empty()) co_return;
    if (auto embedded = co_await attach_embedding(store, llm, telemetry, trace, chat_id, message_id, std::move(text));
        !embedded) {
        tel::Warn("app: embedding skipped trace={} chat={} msg={} code={} — the message stays stored", trace, chat_id,
                  message_id, embedded.error().code_name());
    }
}

} // namespace

infra::storage::HistoryEmbedHook make_embed_hook(std::shared_ptr<core::IMemoryStore> store,
                                                 std::shared_ptr<core::llm::ILLMClient> llm,
                                                 std::shared_ptr<core::ITelemetry> telemetry) {
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — by value, and they outlive the hook
    return [store = std::move(store), llm = std::move(llm), telemetry = std::move(telemetry)](
               core::TraceId trace,
               core::MemoryMessage message) -> aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> {
        co_return co_await attach_embedding(store, llm, telemetry, trace, message.chat_id, message.message_id,
                                            std::move(message.text));
    };
}

MemoryWriter::MemoryWriter(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::IMemoryStore> store,
                           std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<core::ITelemetry> telemetry)
    : bus_(std::move(bus)),
      store_(std::move(store)),
      llm_(std::move(llm)),
      telemetry_(std::move(telemetry)) {}

void MemoryWriter::start() {
    if (incoming_) return;
    const auto store = store_;
    const auto llm = llm_;
    const auto telemetry = telemetry_;
    incoming_ = bus_->subscribe<core::channel::MessageReceivedEvent>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — by value, and they outlive it
        [store, llm, telemetry](core::channel::MessageReceivedEvent evt) -> aw::tpl::threading::tasks::Task<void> {
            core::MemoryMessage message;
            message.chat_id = evt.message.chat_id;
            message.message_id = evt.message.message_id;
            message.sender_user_id = evt.message.sender_user_id;
            message.direction = core::MessageDirection::incoming;
            message.text = evt.message.text;
            message.created_at = evt.message.received_at;
            /* A forwarded post keeps its mark in the kind: the row is what a prompt months later reads to know whose
               words these are, and the channel's flag does not outlive the event. */
            message.kind = evt.message.forwarded ? core::MessageKind::forwarded : core::MessageKind::text;
            co_await remember(store, llm, telemetry, evt.trace_id, std::move(message));
            co_return;
        });
    media_ = bus_->subscribe<core::events::MediaTextEvent>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — by value, and they outlive it
        [store, llm, telemetry](core::events::MediaTextEvent evt) -> aw::tpl::threading::tasks::Task<void> {
            core::MemoryMessage message;
            message.chat_id = evt.chat_id;
            message.message_id = evt.message_id;
            message.sender_user_id = evt.sender_user_id;
            message.direction = core::MessageDirection::incoming;
            message.text = std::move(evt.text);
            message.created_at = evt.received_at;
            message.kind = evt.kind;
            co_await remember_media_text(store, llm, telemetry, evt.trace_id, std::move(message));
            co_return;
        });
    outgoing_ = bus_->subscribe<core::channel::MessageSentEvent>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — by value, and they outlive it
        [store, llm, telemetry](core::channel::MessageSentEvent evt) -> aw::tpl::threading::tasks::Task<void> {
            core::MemoryMessage message;
            message.chat_id = evt.chat_id;
            message.message_id = evt.message_id;
            message.sender_user_id = evt.sender_user_id;
            message.direction = core::MessageDirection::outgoing;
            message.text = std::move(evt.text);
            message.created_at = evt.sent_at;
            message.kind = evt.kind;
            co_await remember(store, llm, telemetry, evt.trace_id, std::move(message));
            co_return;
        });
}

void MemoryWriter::stop() {
    if (incoming_) {
        incoming_->cancel();
        incoming_.reset();
    }
    if (outgoing_) {
        outgoing_->cancel();
        outgoing_.reset();
    }
    if (media_) {
        media_->cancel();
        media_.reset();
    }
}

} // namespace aw::smlq_sfw::app::wiring
