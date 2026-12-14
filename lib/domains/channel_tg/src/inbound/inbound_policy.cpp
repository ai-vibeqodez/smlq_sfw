/** @file inbound_policy.cpp decide(): the first failing inbound check as a DropReason, over facts the channel
    gathers — never logging */

#include "inbound/inbound_policy.hpp"

#include <utility>

namespace aw::smlq_sfw::channel_tg {

std::optional<DropReason> decide(const InboundFacts& facts, const FilterRules& rules) {
    /* Our own messages echo back as updateNewMessage; one from another TDLib session or device is still the account
       itself talking, not somebody to answer. */
    if (facts.is_outgoing) return DropReason::outgoing;
    if (facts.is_self) return DropReason::self_sent;

    /* A chat is what TDLib said it is in updateNewChat, which it guarantees to send before the chat id appears in
       any message; a chat it has not named is dropped, never guessed at from the id. A private chat is answered; a
       group or a channel — one kind to TDLib, a supergroup being either — is answered only when the operator opened
       it, because a reply there is a broadcast and never an accident (RULE-CHAT-12). A secret chat is not a scope this
       build answers, whatever the setting says. */
    if (!facts.chat_kind) return DropReason::chat_unknown;
    switch (*facts.chat_kind) {
    case ChatKind::private_chat:
        break;
    case ChatKind::basic_group:
    case ChatKind::supergroup:
        if (!rules.answer_groups) return DropReason::group_answering_off;
        break;
    case ChatKind::secret:
    case ChatKind::unknown:
        return DropReason::not_private;
    }

    /* Default-deny: only a user sender that is the husband or a loaded contact passes. The husband is in the set
       from construction, so the filter is never open while contacts load. */
    if (!facts.user_sender) return DropReason::non_user_sender;
    /* A bot or a deleted account is never answered, allowlist or not: a bot that is a contact would answer every
       reply with a message of its own, and the loop would never end. Like the chat, a sender TDLib has not named in
       updateUser is dropped rather than assumed to be a person — the same guarantee covers it. */
    if (!facts.sender_kind) return DropReason::sender_unknown;
    if (*facts.sender_kind != SenderKind::regular) return DropReason::not_regular;
    if (!facts.admitted) return DropReason::not_admitted;

    /* What the message carries: text, or one of the media this build answers. Service messages carry no content of
       either kind, and a kind core names but no phase reads — a video, a document, an untyped one — is still dropped as
       non-text; the phase that reads one adds its branch here, with its own caps. */
    if (!facts.has_text) {
        if (!facts.media) return DropReason::non_text;
        switch (facts.media->kind) {
        case core::channel::MediaKind::voice:
            /* Hearing is the owner's: a contact is admitted to talk to her, not to have his voice note transcribed. */
            if (!facts.husband) return DropReason::media_from_contact;
            /* No endpoint, no transcript: the feature is off until an operator names a server, and the note is dropped by
               name rather than answered from nothing. */
            if (!rules.transcriber) return DropReason::media_disabled;
            /* Both caps are Telegram's own numbers from the message, so they are checked before a byte is downloaded. */
            if (std::cmp_greater(facts.media->size_bytes, rules.max_file_bytes)) return DropReason::media_too_large;
            if (facts.media->duration_seconds > rules.voice_max_seconds) return DropReason::media_too_long;
            break;
        case core::channel::MediaKind::photo:
        case core::channel::MediaKind::sticker:
        case core::channel::MediaKind::video_note:
            /* Seeing is the owner's by default, for the same reason: a contact's picture is read only when the operator
               said so (media.analyse_contacts). */
            if (!facts.husband && !rules.analyse_contacts) return DropReason::image_from_contact;
            /* The switch is a flag, because the describer is the reply model and names no server of its own: off is a
               named drop, never a generation over nothing. */
            if (!rules.vision) return DropReason::vision_disabled;
            /* The cap is the message's own number, checked before a byte is downloaded. */
            if (std::cmp_greater(facts.media->size_bytes, rules.max_image_bytes)) return DropReason::image_too_large;
            break;
        default:
            return DropReason::non_text;
        }
    }

    /* Startup backlog, in Telegram's own seconds. The boundary is cut when the session becomes ready; a message that
       arrives before that is backlog by definition — TDLib delivers none before ready, so this is the filter's own
       decision, not an error. A message dated at the boundary itself is fresh: the comparison is strict. */
    if (!facts.backlog_boundary) return DropReason::before_ready;
    if (facts.date < *facts.backlog_boundary - kBacklogToleranceSec) return DropReason::backlog;

    if (facts.duplicate) return DropReason::duplicate;
    return std::nullopt;
}

} // namespace aw::smlq_sfw::channel_tg
