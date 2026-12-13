/** @file chat_meta.hpp One getChat answer as core's ChatInfo, and as the reactions that chat offers */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_QUERIES_CHAT_META_HPP
#define CHANNEL_TG_SRC_QUERIES_CHAT_META_HPP

#include "core/channel/queries.hpp"

#include <td/telegram/td_api.h>

namespace aw::smlq_sfw::channel_tg {

namespace td_api = ::td::td_api;

/* What Telegram said the chat is, reduced to the kinds core names; anything else is `unknown`. */
[[nodiscard]] core::channel::ChatKind chat_kind_of(const td_api::ChatType* type);

/* The title and metadata a chat query or a management read reports, from the same answer: one reading for both, so a
   chat cannot look like a group to one half and a channel to the other. */
[[nodiscard]] core::channel::ChatInfo chat_info_of(const td_api::chat& chat);

/* What the chat takes as reactions: Telegram's own set, or the ones it names. A null, or a kind this build does not
   know, answers neither — the fail-closed reading, since a reaction nobody confirmed the chat offers would be refused by
   Telegram after the caller said it happened. */
[[nodiscard]] core::channel::AvailableReactions reactions_of(const td_api::chat& chat);

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_QUERIES_CHAT_META_HPP
