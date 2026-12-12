/** @file memory_writer.hpp MemoryWriter — the app's bus consumer that persists both directions of the conversation and
    attaches each message's embedding once it is stored */

#ifndef APP_SRC_WIRING_MEMORY_WRITER_HPP
#define APP_SRC_WIRING_MEMORY_WRITER_HPP

#include "core/events/channel.hpp"
#include "core/events/memory.hpp"
#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"

#include "storage/history_importer.hpp"

#include <aw/tobus/event_bus.hpp>
#include <aw/tobus/subscription.hpp>

#include <memory>
#include <optional>

namespace aw::smlq_sfw::app::wiring {

/* Persists the conversation as ordinary bus deliveries: MessageReceivedEvent as 'in', MessageSentEvent as 'out' (a
   sent photo's with the kind its fact carries, so the row keeps its provenance), and
   MediaTextEvent as the text and kind of a media message that already has a row or is about to.
   It is not a Brain handler, so a message Brain's lane caps drops is still remembered, and the reply lane's
   `brain_waiting_chats` gauge stays its own. A failed save is the store's own Error line and counter; the writer
   never retries and never blocks a reply. The embedding follows the save, always after it: a failed embedding is one
   Warn and one counter and the message stays stored. The callbacks own the store and the model, not this object, so
   an in-flight delivery cannot outlive them. The subscriptions unsubscribe when they are destroyed, so the writer
   needs no destructor: stop() is the explicit shutdown, and it is idempotent. */
class MemoryWriter {
public:
    MemoryWriter(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::IMemoryStore> store,
                 std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<core::ITelemetry> telemetry);
    MemoryWriter(const MemoryWriter&) = delete;
    MemoryWriter& operator=(const MemoryWriter&) = delete;

    /* Subscribes all three facts. Idempotent while running. */
    void start();
    /* Cancels the subscriptions; a delivery already in flight finishes on its own and needs nothing from this
       object. Idempotent. */
    void stop();

private:
    std::shared_ptr<aw::tobus::IEventBus> bus_;
    std::shared_ptr<core::IMemoryStore> store_;
    std::shared_ptr<core::llm::ILLMClient> llm_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::optional<aw::tobus::Subscription> incoming_;
    std::optional<aw::tobus::Subscription> outgoing_;
    std::optional<aw::tobus::Subscription> media_;
};

/* The embedding half of the writer's `remember`, for a caller that stored its own message already: one embed of the
   message's text and the vector attached to that (chat, message) row. A failed embedding is one `Warn` and one
   counter, and the stored message is untouched. History import's per-message hook is exactly this, which is why it
   is not private to the writer. */
[[nodiscard]] infra::storage::HistoryEmbedHook make_embed_hook(std::shared_ptr<core::IMemoryStore> store,
                                                               std::shared_ptr<core::llm::ILLMClient> llm,
                                                               std::shared_ptr<core::ITelemetry> telemetry);

} // namespace aw::smlq_sfw::app::wiring

#endif // APP_SRC_WIRING_MEMORY_WRITER_HPP
