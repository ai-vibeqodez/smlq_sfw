/** @file tg_channel_queries.cpp TgChannel's answering side: a coroutine's request goes out under its slot, and what the
    receive thread hears for that slot is handed to the coroutine waiting in it */

#include "channel/tg_channel_impl.hpp"

#include "core/error.hpp"

#include <fmt/core.h>

#include <cstdint>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

using aw::smlq_sfw::core::ChatId;
using aw::smlq_sfw::core::TraceId;

bool TgChannel::send_slotted_request(RequestKind kind, const TraceId& trace_id, std::uint64_t slot,
                                     td_api::object_ptr<td_api::Function> request) {
    /* A refusal is the coroutine's to report — its one line — so nothing is logged here, and a channel that is
       closing/stopped answers false instead of reaching TDLib. */
    if (closing_) return false;
    return register_and_send(kind, trace_id, 0, slot, std::move(request));
}

void TgChannel::settle_query(std::uint64_t slot, td_api::object_ptr<td_api::Object> result) {
    /* The answer leaves the channel here: a coroutine's reply is the caller's, never the channel's state — which is why
       the receive thread hands it over instead of applying it. The table is the session's, so the read side's question
       and the owner-command half's are answered by the same call. */
    if (slots_) slots_->settle(slot, PendingQueries::Answer{std::move(result)});
}

void TgChannel::reject_query(std::uint64_t slot, std::int32_t tdlib_code) {
    /* TDLib refused it: the coroutine's answer names the code, never TDLib's own text. A 429 is the account's rate
       limit under its own name (RULE-RATE-06); anything else is the failure the request's kind means, and the coroutine
       reads it from the table. */
    if (!slots_) return;
    const auto code = tdlib_code == 429 ? core::ErrorCode::channel_rate_limit : core::ErrorCode::channel_query_fail;
    slots_->settle(slot, PendingQueries::Answer{std::unexpected(
                             core::Error{code, fmt::format("refused by TDLib with code {}", tdlib_code)})});
}

} // namespace aw::smlq_sfw::channel_tg
