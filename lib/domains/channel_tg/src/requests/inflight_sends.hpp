/** @file inflight_sends.hpp Provisional sendMessage answers holding their trace — and a photo's bytes — until the
    outcome update */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_INFLIGHT_SENDS_HPP
#define CHANNEL_TG_SRC_INFLIGHT_SENDS_HPP

#include "core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

/* One send whose outcome TDLib has not reported yet: the trace id the outcome is logged and published under, and —
   for a photo, the only kind that carries one — the bytes its delivery counts in `generated_media_bytes`. A text
   send remembers 0, which is also what tells the two apart when the outcome arrives: what was asked, never what came
   back. A photo's file is never empty — TDLib refuses an empty one before any message exists — so 0 is a text's and
   only a text's. */
struct InflightSend {
    core::TraceId trace_id;
    std::uint64_t photo_bytes = 0;

    [[nodiscard]] bool operator==(const InflightSend&) const = default;
};

/* The outcome of a sent message arrives as an update keyed by the provisional message sendMessage answered with; its
   entry waits here for that update. Bounded like the request table: a message whose outcome never arrives must not
   keep its entry forever, and past the cap the oldest loses its entry. Receive thread only — no mutex. */
class InflightSends {
public:
    static constexpr std::size_t kMaxInflightSends = 256;

    void remember(core::ChatId chat_id, core::MessageId provisional_id, core::TraceId trace_id,
                  std::uint64_t photo_bytes = 0) {
        if (sends_.size() >= kMaxInflightSends) sends_.pop_front();
        sends_.push_back(Entry{chat_id, provisional_id, InflightSend{std::move(trace_id), photo_bytes}});
    }

    /* The entry the provisional message was sent with, absent when it is not remembered. Forgets the entry. */
    [[nodiscard]] std::optional<InflightSend> take(core::ChatId chat_id, core::MessageId provisional_id) {
        return take_if([&](const Entry& s) { return s.chat_id == chat_id && s.provisional_id == provisional_id; });
    }

    /* The same when the outcome arrived without the message, so the chat is unknown: the provisional id alone is the
       key, and the entry is freed instead of counting as a pending send for the rest of the session. */
    [[nodiscard]] std::optional<InflightSend> take_by_id(core::MessageId provisional_id) {
        return take_if([&](const Entry& s) { return s.provisional_id == provisional_id; });
    }

    [[nodiscard]] std::size_t size() const noexcept { return sends_.size(); }

private:
    template <typename Match>
    [[nodiscard]] std::optional<InflightSend> take_if(Match&& match) {
        const auto it = std::ranges::find_if(sends_, std::forward<Match>(match));
        if (it == sends_.end()) return std::nullopt;
        auto send = std::move(it->send);
        sends_.erase(it);
        return send;
    }

    struct Entry {
        core::ChatId chat_id;
        core::MessageId provisional_id;
        InflightSend send;
    };
    /* Oldest first. */
    std::deque<Entry> sends_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_INFLIGHT_SENDS_HPP
