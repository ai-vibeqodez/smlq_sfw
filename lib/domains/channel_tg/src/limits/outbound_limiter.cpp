/** @file outbound_limiter.cpp The outbound gate: flood pause, per-chat quota, process-wide ceiling — on one lock,
    never logging */

#include "limits/outbound_limiter.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

namespace aw::smlq_sfw::channel_tg {

namespace {

/* Parses "Too Many Requests: retry after N"; falls back to 30s when the number is missing, and never pauses longer
   than OutboundLimiter::kMaxFloodWait: the number is Telegram's, and one millisecond short of a year must not be a
   pause this process sits in. */
[[nodiscard]] FloodWait parse_retry_after(const std::string& message) {
    constexpr std::string_view kMarker = "retry after ";
    constexpr std::int64_t kDefaultSeconds = 30;
    std::int64_t seconds = kDefaultSeconds;
    if (const auto pos = message.find(kMarker); pos != std::string::npos) {
        const char* first = message.data() + pos + kMarker.size();
        const char* last = message.data() + message.size();
        std::int64_t parsed = 0;
        if (const auto [ptr, ec] = std::from_chars(first, last, parsed); ec == std::errc{} && parsed > 0) {
            seconds = parsed;
        }
    }
    const auto asked = std::chrono::seconds{seconds};
    const auto cap = OutboundLimiter::kMaxFloodWait;
    return {std::min(asked, cap), asked > cap};
}

/* Time left on a flood-wait deadline; none once it has passed. */
[[nodiscard]] std::optional<std::chrono::milliseconds>
time_left(const std::optional<std::chrono::steady_clock::time_point>& until, std::chrono::steady_clock::time_point t) {
    if (!until || t >= *until) return std::nullopt;
    return std::chrono::duration_cast<std::chrono::milliseconds>(*until - t);
}

} // namespace

OutboundLimiter::OutboundLimiter(const core::TelegramConfig& config,
                                 std::function<std::chrono::steady_clock::time_point()> clock)
    : clock_(std::move(clock)),
      message_rate_(config.message_rate),
      outbound_bucket_(config.outbound_rate, now()) {}

/* The account-wide flood pause refuses first and costs no token; sendMessage then draws on its chat's quota before
   the global ceiling, so a chat over its own quota costs the shared bucket nothing and one chatty chat cannot starve
   the others. */
std::optional<Refusal> OutboundLimiter::allow(std::optional<core::ChatId> chat_id) {
    std::scoped_lock lock(mutex_);
    const auto t = now();
    if (const auto left = time_left(flood_until_, t)) return Refusal{"flood-wait cooldown", *left};
    if (chat_id) {
        if (const auto wait = chat_bucket(*chat_id, t).try_acquire(t)) return Refusal{"chat quota", *wait};
    }
    if (const auto wait = outbound_bucket_.try_acquire(t)) return Refusal{"global ceiling", *wait};
    return std::nullopt;
}

/* The owner-command path's own throttle: the flood pause refuses before the operation is claimed, a chat the operation
   names spends that chat's quota, and each method spends only its own tokens. The flood pause is checked here as well as
   before a message, because a management operation asks TDLib something the account-wide pause covers too. */
std::optional<Refusal> OutboundLimiter::allow_management(core::ManagementOp op, core::ChatId chat_id) {
    std::scoped_lock lock(mutex_);
    const auto t = now();
    if (const auto left = time_left(flood_until_, t)) return Refusal{"flood-wait cooldown", *left};
    if (chat_id > 0) {
        if (const auto wait = chat_bucket(chat_id, t).try_acquire(t)) return Refusal{"chat quota", *wait};
    }
    /* The method's budget, full on first use. */
    auto it = op_buckets_.find(op);
    if (it == op_buckets_.end()) it = op_buckets_.emplace(op, TokenBucket(kManagementRate, t)).first;
    if (const auto wait = it->second.try_acquire(t)) return Refusal{"management quota", *wait};
    return std::nullopt;
}

TokenBucket& OutboundLimiter::chat_bucket(core::ChatId chat_id, std::chrono::steady_clock::time_point t) {
    auto it = chat_buckets_.find(chat_id);
    if (it != chat_buckets_.end()) return it->second;
    if (chat_buckets_.size() >= kMaxChatBuckets) chat_buckets_.erase(chat_buckets_.begin());
    return chat_buckets_.emplace(chat_id, TokenBucket(message_rate_, t)).first->second;
}

/* A flood wait throttles the whole account: every outbound request waits for the stated time. A wait already in
   force is only ever extended — a shorter 429 answering a request sent before the pause must not lift it. */
FloodWait OutboundLimiter::pause_for(const std::string& tdlib_message) {
    const auto cooldown = parse_retry_after(tdlib_message);
    std::scoped_lock lock(mutex_);
    const auto t = now();
    flood_until_ = std::max(flood_until_.value_or(t), t + cooldown.applied);
    return cooldown;
}

std::chrono::steady_clock::time_point OutboundLimiter::now() const {
    return clock_ ? clock_() : std::chrono::steady_clock::now();
}

} // namespace aw::smlq_sfw::channel_tg
