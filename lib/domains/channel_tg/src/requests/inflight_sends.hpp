/** @file inflight_sends.hpp MediaSend — what a media send carries from its request to its outcome — and the
    provisional sendMessage answers holding their trace until the outcome */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_INFLIGHT_SENDS_HPP
#define CHANNEL_TG_SRC_INFLIGHT_SENDS_HPP

#include "outbound/outbound_voice.hpp"

#include "core/storage/memory_store.hpp"
#include "core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

/* The media half of a send, carried from the request to the outcome: the kind the delivery is published under and the
bytes it counts in `generated_media_bytes`, a voice note's file — the one medium made in memory, written for TDLib and
removed once the send is over — and its words, which Telegram's message does not carry and the record needs. A photo's
file is the generator's and stays; its text is the caption Telegram echoes. A text send carries none of it, which is
also what tells the three apart when the outcome arrives: what was asked, never what came back. */
struct MediaSend {
    core::MessageKind kind = core::MessageKind::text;
    std::uint64_t bytes = 0;
    std::string note_path;
    std::string text;

    [[nodiscard]] bool operator==(const MediaSend&) const = default;
};

/* One send whose outcome TDLib has not reported yet: the trace id the outcome is logged and published under, and
what was asked of it. */
struct InflightSend {
    core::TraceId trace_id;
    MediaSend media;

    [[nodiscard]] bool operator==(const InflightSend&) const = default;
};

/* The outcome of a sent message arrives as an update keyed by the provisional message sendMessage answered with; its
entry waits here for that update. Bounded like the request table: a message whose outcome never arrives must not
keep its entry forever, and past the cap the oldest loses its entry — and the voice note it was written for, since
nobody else will remove it. Receive thread only — no mutex. */
class InflightSends {
public:
    static constexpr std::size_t kMaxInflightSends = 256;

    InflightSends() = default;
    /* A channel that goes down with sends unsettled takes their notes with it: TDLib is gone by then and will
       upload nothing more. */
    ~InflightSends() {
        for (const auto& entry : sends_)
            remove_voice_note(entry.send.media.note_path);
    }
    InflightSends(const InflightSends&) = delete;
    InflightSends& operator=(const InflightSends&) = delete;

    void remember(core::ChatId chat_id, core::MessageId provisional_id, core::TraceId trace_id, MediaSend media = {}) {
        if (sends_.size() >= kMaxInflightSends) {
            remove_voice_note(sends_.front().send.media.note_path);
            sends_.pop_front();
        }
        sends_.push_back(Entry{chat_id, provisional_id, InflightSend{std::move(trace_id), std::move(media)}});
    }

    /* The entry the provisional message was sent with, absent when it is not remembered. Forgets the entry — a
       voice note's file is the caller's to remove now, since only the caller knows how the send ended. */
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
