/** @file chat_meta.cpp One getChat answer's title, kind, metadata and reactions — the one reading both halves use */

#include "queries/chat_meta.hpp"

#include <utility>

namespace aw::smlq_sfw::channel_tg {

/* What Telegram said the chat is, reduced to the kinds core names. */
core::channel::ChatKind chat_kind_of(const td_api::ChatType* type) {
    if (type == nullptr) return core::channel::ChatKind::unknown;
    switch (type->get_id()) {
    case td_api::chatTypePrivate::ID:
    case td_api::chatTypeSecret::ID:
        return core::channel::ChatKind::private_chat;
    case td_api::chatTypeBasicGroup::ID:
        return core::channel::ChatKind::group;
    case td_api::chatTypeSupergroup::ID: {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
        const auto& supergroup = static_cast<const td_api::chatTypeSupergroup&>(*type);
        return supergroup.is_channel_ ? core::channel::ChatKind::channel : core::channel::ChatKind::group;
    }
    default:
        return core::channel::ChatKind::unknown;
    }
}

core::channel::ChatInfo chat_info_of(const td_api::chat& chat) {
    core::channel::ChatInfo info;
    info.chat_id = chat.id_;
    info.title = chat.title_;
    info.kind = chat_kind_of(chat.type_.get());
    info.unread_count = chat.unread_count_ > 0 ? static_cast<std::uint32_t>(chat.unread_count_) : 0U;
    return info;
}

/* What a getChat answer says the chat takes as reactions: Telegram's own set, or the ones it names. A null, or a kind
   this build does not know, answers neither — the fail-closed reading, since a reaction nobody confirmed the chat
   offers would be refused by Telegram after the caller said it happened. */
core::channel::AvailableReactions reactions_of(const td_api::chat& chat) {
    core::channel::AvailableReactions reactions;
    if (chat.available_reactions_ == nullptr) return reactions;
    switch (chat.available_reactions_->get_id()) {
    case td_api::chatAvailableReactionsAll::ID:
        reactions.all = true;
        break;
    case td_api::chatAvailableReactionsSome::ID: {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
        const auto& some = static_cast<const td_api::chatAvailableReactionsSome&>(*chat.available_reactions_);
        for (const auto& reaction : some.reactions_) {
            if (reaction == nullptr || reaction->get_id() != td_api::reactionTypeEmoji::ID) continue;
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was checked
            reactions.emoji.push_back(static_cast<const td_api::reactionTypeEmoji&>(*reaction).emoji_);
        }
        break;
    }
    default:
        break;
    }
    return reactions;
}
} // namespace aw::smlq_sfw::channel_tg
