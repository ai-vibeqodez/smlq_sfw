/** @file turn_pipeline_events.cpp The turn's own bus publications, its sleep-gate queue and its suppression record: the
    three things a turn does around the pipeline's stages rather than inside them */

#include "brain/turn_pipeline.hpp"

#include "core/events/memory.hpp"

#include "telemetry/logger.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {

aw::tpl::threading::tasks::Task<bool> TurnPipeline::defer_until_wake(core::TraceId trace, TurnInput input) {
    const auto now = wall_();
    const auto due = next_quiet_end_ ? next_quiet_end_(now) : std::optional<core::Timestamp>{};
    if (!due) {
        /* A due time the host's calendar cannot name is not a reason to hold a message: it is answered now, which is
           what she did before the queue existed. */
        tel::Warn("deferred: no quiet-window end trace_id={} chat_id={} — answering now", trace, input.chat_id);
        telemetry_->turn_deferred(core::DeferredStatus::failed);
        co_return false;
    }
    const auto created = std::chrono::time_point_cast<core::Timestamp::duration>(now);
    std::vector<core::DeferredTurn> saved;
    saved.reserve(input.current.size());
    for (const auto& message : input.current) {
        core::DeferredTurn row;
        row.chat_id = message.chat_id;
        row.message_id = message.message_id;
        row.sender_user_id = message.sender_user_id;
        row.trace_id = trace;
        row.text = message.text;
        row.received_at = message.received_at;
        row.due_at = *due;
        row.created_at = created;
        auto stored = co_await deferred_->save(trace, row);
        if (!stored) {
            /* A burst is stored whole or answered now: the rows already written are given back, so the queue can never
               answer a message this turn is about to answer. */
            tel::Warn("deferred: schedule failed trace_id={} chat_id={} code={} — answering now", trace, input.chat_id,
                      stored.error().code_name());
            telemetry_->turn_deferred(core::DeferredStatus::failed);
            if (!saved.empty()) {
                auto removed = co_await deferred_->remove(trace, std::move(saved));
                if (!removed) {
                    tel::Warn("deferred: schedule cleanup failed trace_id={} chat_id={} code={}", trace, input.chat_id,
                              removed.error().code_name());
                }
            }
            co_return false;
        }
        saved.push_back(std::move(row));
    }
    /* One row per message, and the same due time for the burst: the tick answers them as one turn, unless a newer
       message of the chat makes them stale first. The trace, the chat and the due time are the whole line. */
    for (std::size_t index = 0; index < saved.size(); ++index) {
        telemetry_->turn_deferred(core::DeferredStatus::scheduled);
    }
    tel::Info("deferred: scheduled trace_id={} chat_id={} messages={} due_at={}", trace, input.chat_id, saved.size(),
              std::chrono::duration_cast<std::chrono::seconds>(due->time_since_epoch()).count());
    co_return true;
}

void TurnPipeline::publish_media_text(core::TraceId trace, const core::channel::IncomingMessage& message,
                                      core::MessageKind kind, std::string_view text) const {
    bus_->publish(core::events::MediaTextEvent{.trace_id = trace,
                                               .chat_id = message.chat_id,
                                               .message_id = message.message_id,
                                               .sender_user_id = message.sender_user_id,
                                               .received_at = message.received_at,
                                               .kind = kind,
                                               .text = std::string{text}});
}

void TurnPipeline::suppress(core::TraceId trace, core::ChatId chat_id, core::MessageId sequence,
                            core::ProactiveSuppression reason) const {
    /* One record and one increment per suppressed occurrence, and never a text: a suppression is known by its reason,
       not by the words that would have been said. */
    tel::Debug("proactive: intent suppressed trace_id={} chat_id={} sequence={} reason={}", trace, chat_id, sequence,
               core::proactive_suppression_name(reason));
    telemetry_->proactive_suppressed(reason);
}

} // namespace aw::smlq_sfw::brain
