/** @file outbound_limiter.hpp The outbound gate: flood pause, per-chat quota, process-wide ceiling — on one lock,
    never logging */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_OUTBOUND_LIMITER_HPP
#define CHANNEL_TG_SRC_OUTBOUND_LIMITER_HPP

#include "limits/token_bucket.hpp"

#include "core/channel/management.hpp"
#include "core/config.hpp"
#include "core/types.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::channel_tg {

/* Why the limiter refused a request, and for how long: the gate is named in the log so a drop is attributable. */
struct Refusal {
    std::string_view gate;
    std::chrono::milliseconds wait;
    [[nodiscard]] bool operator==(const Refusal&) const = default;
};

/* What applying a 429 did: the pause the limiter holds every request for, and whether Telegram asked for more than
   the cap — the caller logs the second fact, the limiter never logs. */
struct FloodWait {
    std::chrono::seconds applied;
    bool capped;
    [[nodiscard]] bool operator==(const FloodWait&) const = default;
};

/* The limiter behind every throttled outbound request (sendMessage, sendChatAction, viewMessages): the account-wide
   flood pause, the per-chat sendMessage quota and the process-wide ceiling, in that order, all on the injected clock
   and under one lock — the bus pool and the receive thread both reach it. Logs nothing: the channel owns every line. */
class OutboundLimiter {
public:
    /* An empty clock means the real steady clock, as the channel's steady_clock_fn. */
    explicit OutboundLimiter(const core::TelegramConfig& config,
                             std::function<std::chrono::steady_clock::time_point()> clock = {});

    /* Draws one token for a throttled request — on its chat's quota first when chat_id is set, which a sendMessage
       does — and returns the gate that refused it, or empty when the request may go. */
    [[nodiscard]] std::optional<Refusal> allow(std::optional<core::ChatId> chat_id);

    /* A TDLib 429 pauses every outbound request for the stated `retry after N` seconds (30 when the number is
       missing, clamped to kMaxFloodWait) and returns the pause so the caller can log it. */
    [[nodiscard]] FloodWait pause_for(const std::string& tdlib_message);

    /* One management operation's turn at the account (RULE-ACCESS-08): the flood pause first — a paused account refuses
       the operation before it is even claimed — then that method's own budget, and then, when the operation names one
       chat (a join or a leave), that chat's quota. Each method has its own budget, so the two calls of one confirmed
       operation pass together and a burst of one cannot spend another's; a chat's quota is the one a message to it draws
       (RULE-RATE-03), because joining and leaving one chat is traffic to that chat and a loop of joins must not look like
       one conversation. `chat_id` is 0 for an operation that names no chat — a contact, the profile, the files and a
       creation, which has no id until Telegram makes one. */
    [[nodiscard]] std::optional<Refusal> allow_management(core::ManagementOp op, core::ChatId chat_id = 0);

    /* The longest a 429 may silence the bot: Telegram states any number, and one absurd value would block every
       answer for years. An hour of flood wait is already an account in trouble. */
    static constexpr std::chrono::seconds kMaxFloodWait{3600};

    /* One management method's budget: burst 2, so the call that opens a confirmation and the call that repeats it with
       the nonce both pass, then one every fifteen seconds. An owner command is rare by nature, so this is a bound on a
       loop or a bug rather than on a person. */
    /* ponytail: a fixed budget per method — a telegram.* setting only if an operator must tune it. */
    static constexpr core::RateLimit kManagementRate{2.0, 1.0 / 15.0};

    /* sendMessage quotas by chat. Bounded: a command may name any chat, so the map cannot lean on the allowlist. */
    static constexpr std::size_t kMaxChatBuckets = 1024;

private:
    [[nodiscard]] std::chrono::steady_clock::time_point now() const;

    /* The chat's quota, full on first use, and past kMaxChatBuckets the smallest id forgotten so the map cannot lean on
       the allowlist. The caller holds the lock. */
    [[nodiscard]] TokenBucket& chat_bucket(core::ChatId chat_id, std::chrono::steady_clock::time_point t);

    std::function<std::chrono::steady_clock::time_point()> clock_;
    core::RateLimit message_rate_;
    mutable std::mutex mutex_;
    TokenBucket outbound_bucket_;
    /* Ordered by chat id, so "the first row" is a defined chat: past kMaxChatBuckets the smallest id is forgotten and
       that chat starts over with a full bucket. */
    std::map<core::ChatId, TokenBucket> chat_buckets_;
    /* One per management method that has been tried, created full on its first use. Bounded by ManagementOp's own
       values, so nothing is ever forgotten here. */
    std::map<core::ManagementOp, TokenBucket> op_buckets_;
    std::optional<std::chrono::steady_clock::time_point> flood_until_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_OUTBOUND_LIMITER_HPP
