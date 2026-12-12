/** @file messaging.hpp commands a channel executes: SendMessageCommand, SendTypingCommand, SetReactionCommand,
    SendPhotoCommand */

#ifndef CORE_EVENTS_MESSAGING_HPP
#define CORE_EVENTS_MESSAGING_HPP

/* Commands — orders Brain publishes for the channel to execute. Exactly one executor subscribes to each; a
   second subscriber is a wiring error, since a command would then run twice. */

#include "core/channel/message.hpp"
#include "core/events/envelope.hpp"
#include "core/types.hpp"

#include <optional>
#include <string>

namespace aw::smlq_sfw::core::channel {

/* Send a message, optionally as a reply. */
struct SendMessageCommand {
    TraceId trace_id;
    OutgoingMessage message;
};
static_assert(events::HasTraceFirst<SendMessageCommand>);

/* Show the typing indicator in a chat; no text is implied. */
struct SendTypingCommand {
    TraceId trace_id;
    ChatId chat_id{};
};
static_assert(events::HasTraceFirst<SendTypingCommand>);

/* Put one reaction on one message. A reaction is not a message: it writes no text and adds nothing to the history,
   and it goes through a command like every other Telegram state change, so the composition root holds no channel
   handle a tool could drive. `emoji` is a single one the command's publisher has already checked against the chat. */
struct SetReactionCommand {
    TraceId trace_id;
    ChatId chat_id{};
    MessageId message_id{};
    std::string emoji;
};
static_assert(events::HasTraceFirst<SetReactionCommand>);

/* Send one file of this process's own disk into the chat as a photo. `path` arrives whole from the producer that wrote
   the file — the image generator, under its output directory — and never from a message or a model: the channel adds
   nothing to it, and it checks the file before anything is asked of TDLib. `caption` is the photo's own text under the
   photo, absent for none; it is the only text the conversation keeps for the turn. A photo is not a SendMessageCommand
   with an attachment: that one is still refused whole, because its publisher could not see the media it named. */
struct SendPhotoCommand {
    TraceId trace_id;
    ChatId chat_id{};
    std::string path;
    std::optional<std::string> caption;
};
static_assert(events::HasTraceFirst<SendPhotoCommand>);

} // namespace aw::smlq_sfw::core::channel

#endif // CORE_EVENTS_MESSAGING_HPP
