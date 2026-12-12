/** @file ichannel.hpp IChannel interface (lifecycle only: start / stop / stop_accepting) */

#ifndef CORE_CHANNEL_ICHANNEL_HPP
#define CORE_CHANNEL_ICHANNEL_HPP

#include <aw/tpl/threading/tasks/task.hpp>

#include "core/channel/message.hpp"

namespace aw::smlq_sfw::core::channel {

/* Lifecycle only. Traffic crosses the boundary on the event bus: a channel publishes MessageReceivedEvent and
   ChannelErrorEvent and subscribes to SendMessageCommand / SendTypingCommand / SendPhotoCommand / SendVoiceCommand,
   so every outbound message is visible on the bus exactly once and a channel cannot be driven around it.

   The shutdown order is the composition root's, and these three calls are its channel steps in that order:
   stop_accepting() → (the root stops every consumer and drains the bus) → stop(). */
class IChannel {
public:
    virtual ~IChannel() = default;

    /* Both are single-shot and safe to call from any thread, repeatedly and concurrently: a repeated call is a
        logged no-op, and stop() waits for a start() still in flight. A channel cannot be started again once it
        stopped. */
    virtual aw::tpl::threading::tasks::Task<void> start() = 0;
    virtual aw::tpl::threading::tasks::Task<void> stop() = 0;

    /* The first step of an orderly shutdown: no new MessageReceivedEvent is published from now on, so the root can
        stop the consumers knowing nothing further enters the bus. Commands already published are still executed —
        the drain that delivers them comes after this — and a terminal failure from here on is not reported, since
        the process is already stopping. Synchronous, idempotent; a repeated call is a logged no-op. */
    virtual void stop_accepting() = 0;
};

} // namespace aw::smlq_sfw::core::channel

#endif // CORE_CHANNEL_ICHANNEL_HPP
