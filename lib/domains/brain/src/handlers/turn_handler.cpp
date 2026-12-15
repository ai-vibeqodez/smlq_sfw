/** @file turn_handler.cpp The turn's Handler: the batch of requests as one TurnInput, handed to TurnPipeline */

#include "handlers/turn_handler.hpp"

#include <utility>

namespace aw::smlq_sfw::brain {

aw::tpl::threading::tasks::Task<void> TurnHandler::handle(core::events::TurnRequestEvent request,
                                                          aw::tpl::threading::CancellationToken cancel) {
    std::deque<core::events::TurnRequestEvent> batch;
    batch.push_back(std::move(request));
    co_await handle_batch(std::move(batch), cancel);
}

/* One batch, one turn: the trace, the chat and the ordering id come from the batch's last request — the one the reply
   answers — and every message of every request is the burst, in the order the runner sorted it. A proactive request
   carries no message, so its batch is one request and the turn has nothing to answer. */
aw::tpl::threading::tasks::Task<void> TurnHandler::handle_batch(std::deque<core::events::TurnRequestEvent> batch,
                                                                aw::tpl::threading::CancellationToken cancel) {
    if (batch.empty()) co_return;
    TurnInput input;
    input.trace_id = batch.back().trace_id;
    input.chat_id = batch.back().chat_id;
    input.sequence = batch.back().sequence;
    input.trigger = batch.back().trigger;
    for (auto& request : batch)
        for (auto& message : request.messages)
            input.current.push_back(std::move(message));
    (void)co_await pipeline_->run(std::move(input), cancel);
}

} // namespace aw::smlq_sfw::brain
