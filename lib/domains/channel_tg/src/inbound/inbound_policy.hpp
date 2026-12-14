/** @file inbound_policy.hpp decide(): the first failing inbound check as a DropReason, over facts the channel
    gathers — never logging. The group branch reads RULE-CHAT-12, the media branches RULE-CHAT-13 (a voice note) and
    RULE-CHAT-14 (an image) */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_INBOUND_POLICY_HPP
#define CHANNEL_TG_SRC_INBOUND_POLICY_HPP

#include "inbound/roster.hpp"

#include "core/channel/message.hpp"

#include <cstdint>
#include <optional>

namespace aw::smlq_sfw::channel_tg {

/* Backlog tolerance in seconds: date_ is cut to whole seconds, so a message sent within the start-up second can carry
    the boundary itself and still be fresh under `<`. Nothing wider — wider slack would answer the last seconds of the
    backlog. */
inline constexpr std::int64_t kBacklogToleranceSec = 0;

/* The rules the channel derived from its config: whether a group or a channel is answered at all, then the media
   section's — whether a transcriber is configured and the two caps of a voice note, and whether vision is on, whether
   a contact's image is read and the cap of an image. Passed beside the facts and not inside them, because this
   describes the build and the facts describe the message. A cap of 0 never arrives — core's validation refuses one. */
struct FilterRules {
    bool answer_groups = false;
    bool transcriber = false;
    std::uint64_t max_file_bytes = 0;
    std::int32_t voice_max_seconds = 0;
    bool vision = false;
    bool analyse_contacts = false;
    std::uint64_t max_image_bytes = 0;
};

/* Everything the inbound decision needs about one message, as the channel read it off the td_api message, the roster
    and the dedup cache. Values only: the policy never sees TDLib, the clock or the channel. */
struct InboundFacts {
    bool is_outgoing;
    /* Sent by the account itself from another session; false when the sender is not a user. */
    bool is_self;
    std::optional<ChatKind> chat_kind;
    /* The sender is a user (messageSenderUser), not a chat; the sender facts below are false or empty otherwise. */
    bool user_sender;
    std::optional<SenderKind> sender_kind;
    bool admitted;
    bool has_text;
    /* Empty until the session was ready: there is nothing to date the message against. */
    std::optional<std::int64_t> backlog_boundary;
    std::int64_t date;
    bool duplicate;
    /* The sender is the husband himself. Admission (above) is what lets a sender talk at all; this is the narrower fact
       that lets a voice note be transcribed and, unless the operator opted in, an image be described — a contact's
       spoken message is not the owner's (RULE-CHAT-13, RULE-CHAT-14). */
    bool husband = false;
    /* The media the message carries, when its content is a kind this build names and TDLib gave a file for; empty for a
       text message and for anything this build cannot read. */
    std::optional<core::channel::Attachment> media = std::nullopt;
};

/* Why an inbound message is not answered — RULE-CHAT-01…12, 13 and 14, listed in the order the filter checks them. */
enum class DropReason : std::uint8_t {
    outgoing,
    self_sent,
    chat_unknown,
    not_private,
    /* The chat is a group or a channel and the operator did not open answering there (RULE-CHAT-12). */
    group_answering_off,
    non_user_sender,
    sender_unknown,
    not_regular,
    not_admitted,
    non_text,
    /* The voice branch's four, in the order they are checked: the sender is not the husband, no transcriber is
       configured, the file is over the byte cap, the note is over the seconds cap. */
    media_from_contact,
    media_disabled,
    media_too_large,
    media_too_long,
    /* The image branch's three, in the same order: the sender is a contact whose images are not analysed, vision is
       off, the file is over the image cap. */
    image_from_contact,
    vision_disabled,
    image_too_large,
    before_ready,
    backlog,
    duplicate
};

/* The first check the facts fail, or empty for a message to answer. The order is the contract (DOMAIN_RULES), and so
    is the strict backlog comparison: a message dated at the boundary less the tolerance is fresh, one second older is
    backlog. Decides, never logs — the channel owns every line. */
[[nodiscard]] std::optional<DropReason> decide(const InboundFacts& facts, const FilterRules& rules);

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_INBOUND_POLICY_HPP
