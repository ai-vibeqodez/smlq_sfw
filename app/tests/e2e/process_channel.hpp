/** @file process_channel.hpp make_process_channel — the real channel over the scripted client, for the e2e app */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef APP_TESTS_E2E_PROCESS_CHANNEL_HPP
#define APP_TESTS_E2E_PROCESS_CHANNEL_HPP

#include "core/channel/ichannel.hpp"
#include "core/channel/queries.hpp"
#include "core/config.hpp"
#include "core/storage/audit_store.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <aw/tobus/event_bus.hpp>

#include <memory>

namespace e2e {

/* The channel factory `smlq_sfw_e2e_app` passes to app::run: the production channel lifecycle over the file-driven
   ScriptedTdClient, so the real runtime, config, logger, telemetry and shutdown run with no Telegram account. */
[[nodiscard]] aw::smlq_sfw::core::channel::ChannelParts
make_process_channel(std::shared_ptr<aw::tobus::IEventBus> bus, const aw::smlq_sfw::core::TelegramConfig& config,
                     std::shared_ptr<aw::smlq_sfw::core::ITelemetry> telemetry,
                     const aw::smlq_sfw::core::MediaConfig& media,
                     std::shared_ptr<aw::smlq_sfw::core::IAuditStore> audit_store);

} // namespace e2e

#endif // APP_TESTS_E2E_PROCESS_CHANNEL_HPP
