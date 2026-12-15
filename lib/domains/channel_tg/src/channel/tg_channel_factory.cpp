/** @file tg_channel_factory.cpp The production factories and the console sources they wire: the QR renderer, the
    credential prompt, create_channel and make_channel. */

#include "channel_tg/tg_channel.hpp"

#include "channel/tg_channel_impl.hpp"

#include "platform/console_line.hpp"
#include "platform/secret_string.hpp"
#include "platform/terminal_echo.hpp"
#include "qr/qr_code.hpp"

#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace platform = aw::smlq_sfw::platform;

/* The operator's QR: the code, then the plain link under it as the fallback for a terminal that cannot show the
   half blocks or a scanner that will not read them. Both go to stderr — the operator's channel — and never to
   tel::*: the link is a bearer credential, whoever opens it first is the account this client is authorized as,
   and the log is persisted and shipped. The encoder is the qr domain's; the wording here is Telegram's.
   Returns 0 when a QR was drawn, 1 when only the link could be printed (no QR version holds it). */
int print_login_qr(const std::string& link) {
    const auto code = qr::encode_qr(link);
    std::cerr << "\n[AUTH] Scan this QR in Telegram: Settings → Devices → Link Desktop Device\n";
    if (code.size == 0) {
        std::cerr << "[AUTH] Or open: " << link << "\n\n";
        return 1;
    }
    std::cerr << qr::render_qr(code) << "\n[AUTH] Or open: " << link << "\n\n";
    return 0;
}

/* Production credential source: the operator's terminal. Prompts go to stderr — the operator's channel, same as the
   QR fallback — and the answer goes only to TDLib, never to the log, in the container whose destructor wipes it. */
std::optional<platform::SecretString> console_auth_input(AuthCredential kind, std::stop_token stop) {
    const bool password = kind == AuthCredential::password;
    std::cerr << (password ? "[AUTH] Enter 2FA password: " : "[AUTH] Enter SMS/Telegram code: ");
    std::optional<platform::SecretString> value;
    {
        const platform::ScopedEchoOff quiet(password);
        value = platform::read_console_line(stop);
    }
    if (value && password) std::cerr << '\n'; /* the un-echoed Enter leaves the prompt line open */
    return value;
}

} // namespace

core::channel::ChannelParts create_channel(std::shared_ptr<aw::tobus::IEventBus> bus,
                                           const core::TelegramConfig& config,
                                           std::shared_ptr<core::ITelemetry> telemetry, const core::MediaConfig& media,
                                           std::shared_ptr<core::IAuditStore> audit_store) {
    return make_channel(std::move(bus), config, std::move(telemetry), print_login_qr, console_auth_input,
                        make_td_client, {}, core::make_random_trace_id_fn(), kShutdownStepTimeout, media,
                        std::move(audit_store));
}

core::channel::ChannelParts make_channel(std::shared_ptr<aw::tobus::IEventBus> bus, const core::TelegramConfig& config,
                                         std::shared_ptr<core::ITelemetry> telemetry, qr_renderer_fn qr_renderer,
                                         auth_input_fn auth_input, td_client_fn td_client, steady_clock_fn clock,
                                         trace_id_fn trace_id, std::chrono::milliseconds shutdown_step_timeout,
                                         const core::MediaConfig& media,
                                         std::shared_ptr<core::IAuditStore> audit_store) {
    auto channel =
        std::make_unique<TgChannel>(std::move(bus), config, std::move(telemetry), std::move(qr_renderer),
                                    std::move(auth_input), std::move(td_client), std::move(clock), std::move(trace_id),
                                    shutdown_step_timeout, media, std::move(audit_store));
    /* Every half comes from the one session: they share its send, its clock and the table it answers slots in, so a
       caller must never pair one half with another channel's. */
    auto queries = channel->queries();
    auto management = channel->management();
    std::shared_ptr<core::IConfirmationCheckpoint> confirmations;
    if (management) confirmations = management;
    return {std::move(channel), std::move(queries), std::move(management), std::move(confirmations)};
}

} // namespace aw::smlq_sfw::channel_tg
