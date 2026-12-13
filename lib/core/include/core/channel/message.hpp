/** @file message.hpp IncomingMessage, OutgoingMessage, Attachment (MediaKind) */

#ifndef CORE_CHANNEL_MESSAGE_HPP
#define CORE_CHANNEL_MESSAGE_HPP

#include "core/types.hpp"

#include <optional>
#include <string>
#include <vector>

namespace aw::smlq_sfw::core::channel {

using core::ChatId;
using core::FileId;
using core::MessageId;
using core::Timestamp;
using core::TraceId;
using core::UserId;

/* What a message carries beyond text. An enum, not a string: the first media feature branches on this, and a
   typo in a string discriminator compiles and silently misses its branch. Values are the kinds Telegram sends
   and the channel can produce, appended as a phase begins to read one — their numbers are a pinned contract; a
   kind this build cannot handle is carried as Unknown, never dropped. */
enum class MediaKind : std::uint8_t { unknown, photo, voice, video, document, sticker, video_note };

/* One piece of media a message carries. `file_id` is Telegram's handle of it — what a download is asked by — and not a
   path: TDLib owns where the bytes land, so a path here would be a second authority on the file's location. `unique_id`
   is Telegram's stable identifier of the same file, which outlives a session and is what the speech phase's cache keys
   on. `size_bytes` and `duration_seconds` are Telegram's own numbers (0 when it reports none), and they are what the
   caps are checked against before anything is downloaded. An image — a photo's largest size, a still sticker's own
   file, otherwise Telegram's thumbnail of the sticker or of a video note — carries the same fields, with no duration. */
struct Attachment {
    MediaKind kind = MediaKind::unknown;
    FileId file_id = 0;
    std::string unique_id;
    std::uint64_t size_bytes = 0;
    std::int32_t duration_seconds = 0;
    std::string data; /* path or URL an outgoing message resolves; empty on an incoming one */
};

/* Exactly what a channel publishes: its filter has already made every message private, not self-sent, from a user
   sender and either text or one of the media this build reads (the husband's voice note, RULE-CHAT-13; an image
   RULE-CHAT-14 admits), so the struct carries no flag or list for what never varies — a phase that lifts one of
   those rules adds the field with its producer. received_at is the message's own date (TDLib date_, UTC), not the
   moment of delivery: it is the ordering and retention key, and must never be the epoch default. */
struct IncomingMessage {
    ChatId chat_id{};
    MessageId message_id{};
    UserId sender_user_id{};
    Timestamp received_at;
    std::string text;
    /* The media the message carries, when it carries a kind this build accepts. Today that is a voice note or an
       image (a photo, a sticker, a video-note thumbnail) and nothing else; the words the turn answers with — the
       transcript, the description — are the feature's, so `text` is empty beside it until then. */
    std::optional<Attachment> attachment;
    /* A text post the channel read as forwarded — TDLib's `forward_info_` on an accepted `messageText`. It is a mark,
       not the forward's origin: no name, id or channel travels with it, because none is needed to frame the words and
       none is the prompt's or a log line's business. It stays false for every media message: a forwarded photo or voice
       note is read as that medium, not as third-party text. */
    bool forwarded = false;
};

struct OutgoingMessage {
    ChatId chat_id{};
    std::string text;
    std::optional<MessageId> reply_to_message_id;
    std::vector<Attachment> attachments;
};

} // namespace aw::smlq_sfw::core::channel

#endif // CORE_CHANNEL_MESSAGE_HPP
