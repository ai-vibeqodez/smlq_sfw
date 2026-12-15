/** @file process_channel.cpp the real channel factory over ScriptedTdClient */

#include "process_channel.hpp"

#include "core/trace_id.hpp"

#include "scripted_td_client.hpp"

#include "fakes/channel.hpp"
#include "fakes/clock.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <stop_token>
#include <utility>

namespace e2e {

namespace core = aw::smlq_sfw::core;
namespace ctg = aw::smlq_sfw::channel_tg;

core::channel::ChannelParts make_process_channel(std::shared_ptr<aw::tobus::IEventBus> bus,
                                                 const core::TelegramConfig& config,
                                                 std::shared_ptr<core::ITelemetry> telemetry,
                                                 const core::MediaConfig& media,
                                                 std::shared_ptr<core::IAuditStore> audit_store) {
    auto td = std::make_shared<ScriptedTdClient>();
    return ctg::testing::make_test_channel(
        std::move(bus), config, std::move(telemetry), [](const std::string&) -> int { return 0; },
        [](ctg::AuthCredential, std::stop_token) -> std::optional<aw::smlq_sfw::platform::SecretString> {
            return std::nullopt;
        },
        [td]() -> std::shared_ptr<ctg::ITdClient> { return td; }, {},
        core::make_trace_id_fn(std::make_shared<ctg::testing::LockedTraceIdSource>()), std::chrono::milliseconds{0},
        media, std::move(audit_store));
}

} // namespace e2e
