/** @file turn_pipeline_confirmation.cpp The checkpoint's read of the owner's answer: the fixed confirmation resumes
    the pending row and the fixed cancellation removes it */

#include "brain/turn_pipeline.hpp"

#include "telemetry/logger.hpp"

#include <cctype>
#include <optional>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {

namespace {

/* The owner's explicit answer is exactly one of the two fixed words after the surrounding whitespace; anything else is
   an ordinary message and never authorizes or cancels a pending operation. */
bool owner_word(std::string_view text, std::string_view word) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0)
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0)
        text.remove_suffix(1);
    return text == word;
}

} // namespace

aw::tpl::threading::tasks::Task<CheckpointAnswer>
TurnPipeline::checkpoint_answer(std::string_view text, core::UserId sender_user_id, core::TraceId trace,
                                core::ChatId chat_id, core::MessageId message_id) {
    CheckpointAnswer answer;
    if (!confirmations_ || husband_user_id_ == 0 || sender_user_id != husband_user_id_) co_return answer;
    if (owner_word(text, kOwnerCancellation)) {
        auto cancelled = co_await confirmations_->cancel(trace, sender_user_id, chat_id);
        if (!cancelled) {
            tel::Warn("brain: confirmation cancel failed trace={} chat={} code={} — answering normally", trace, chat_id,
                      cancelled.error().code_name());
        } else if (*cancelled) {
            core::channel::SendMessageCommand notice;
            notice.trace_id = trace;
            notice.message.chat_id = chat_id;
            notice.message.reply_to_message_id = message_id;
            notice.message.text = style_.render("Отменил.");
            bus_->publish(notice);
            tel::Info("brain: confirmation cancelled trace={} chat={}", trace, chat_id);
            co_return CheckpointAnswer{
                .owner_confirmed = false,
                .ended = TurnOutcome{.answered = true, .confirmation_pending = false, .confirmation_tool = {}}};
        }
        co_return answer;
    }
    if (owner_word(text, kOwnerConfirmation)) {
        auto pending = co_await confirmations_->pending(trace, sender_user_id, chat_id);
        if (!pending) {
            tel::Warn("brain: confirmation lookup failed trace={} chat={} code={} — answering normally", trace, chat_id,
                      pending.error().code_name());
        } else if (pending->has_value()) {
            answer.owner_confirmed = true;
            tel::Debug("brain: confirmation answered trace={} chat={}", trace, chat_id);
        }
    }
    co_return answer;
}

} // namespace aw::smlq_sfw::brain
