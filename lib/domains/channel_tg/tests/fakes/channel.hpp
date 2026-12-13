/** @file channel.hpp make_test_channel — test support, never public */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CHANNEL_TG_TESTS_FAKES_CHANNEL_HPP
#define CHANNEL_TG_TESTS_FAKES_CHANNEL_HPP

#include "channel/tg_channel_factory.hpp"
#include "core/storage/audit_store.hpp"
#include "core/trace_id.hpp"
#include "fakes/clock.hpp"
#include "fakes/td_client.hpp"
#include "platform/secret_string.hpp"

#include <chrono>
#include <memory>
#include <stop_token>

namespace aw::smlq_sfw::channel_tg::testing {

/* Every default is inert, so no test ever starts a process, reads stdin or builds the real client: a prompt reached
   by accident fails closed instead of hanging. Pass a shared FakeTdClient to observe what the channel sends and a
   FakeClock to drive the rate limits and a query's deadline; start() is what makes the channel open its client. The
   shutdown steps wait for nothing unless a test passes a budget — a frozen FakeClock would never let one pass. */
inline aw::smlq_sfw::core::channel::ChannelParts make_test_channel(
    std::shared_ptr<aw::tobus::IEventBus> bus, const aw::smlq_sfw::core::TelegramConfig& config,
    std::shared_ptr<aw::smlq_sfw::core::ITelemetry> telemetry,
    qr_renderer_fn qr_renderer = [](const std::string&) -> int { return 0; },
    auth_input_fn auth_input = [](AuthCredential, std::stop_token) -> std::optional<platform::SecretString> {
        return std::nullopt;
    },
    td_client_fn td_client = []() -> std::shared_ptr<ITdClient> { return std::make_shared<FakeTdClient>(); },
    steady_clock_fn clock = {}, trace_id_fn trace_id = core::make_trace_id_fn(std::make_shared<LockedTraceIdSource>()),
    std::chrono::milliseconds shutdown_step_timeout = std::chrono::milliseconds{0},
    const aw::smlq_sfw::core::MediaConfig& media = {},
    std::shared_ptr<aw::smlq_sfw::core::IAuditStore> audit_store = {}) {
    return make_channel(std::move(bus), config, std::move(telemetry), std::move(qr_renderer), std::move(auth_input),
                        std::move(td_client), std::move(clock), std::move(trace_id), shutdown_step_timeout, media,
                        std::move(audit_store));
}

} // namespace aw::smlq_sfw::channel_tg::testing

#endif // CHANNEL_TG_TESTS_FAKES_CHANNEL_HPP
