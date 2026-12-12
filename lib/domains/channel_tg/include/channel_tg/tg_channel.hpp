/** @file tg_channel.hpp create_channel — the only public header, and it is TDLib-free */

#ifndef CHANNEL_TG_TG_CHANNEL_HPP
#define CHANNEL_TG_TG_CHANNEL_HPP

#include "core/channel/ichannel.hpp"
#include "core/channel/queries.hpp"
#include "core/config.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <aw/tobus/event_bus.hpp>

#include <memory>

namespace aw::smlq_sfw::channel_tg {

/** Creates a TgChannel backed by TDLib, with its read side. The channel is a full bus participant: start() subscribes
 *  it to SendMessageCommand, SendTypingCommand, SetReactionCommand, SendPhotoCommand and SendVoiceCommand, and it
 *  publishes MessageReceivedEvent, MessageSentEvent and ChannelErrorEvent.
 *  `telemetry` receives auth state and message counters; the composition root passes the real object (a plain
 *  core::ITelemetry is the no-op). The returned queries read the same session the channel owns — one client, one
 *  receive thread, one request table — so a caller keeps them for the life of the channel and answers
 *  channel_query_fail once it is gone. */
aw::smlq_sfw::core::channel::ChannelParts create_channel(std::shared_ptr<aw::tobus::IEventBus> bus,
                                                         const aw::smlq_sfw::core::TelegramConfig& config,
                                                         std::shared_ptr<aw::smlq_sfw::core::ITelemetry> telemetry,
                                                         const aw::smlq_sfw::core::MediaConfig& media);

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_TG_CHANNEL_HPP
