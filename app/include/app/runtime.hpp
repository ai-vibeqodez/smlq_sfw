/** @file runtime.hpp run_configured / run_with_signals, StopSource, ChannelFactory, exit codes */

#ifndef APP_RUNTIME_HPP
#define APP_RUNTIME_HPP

#include "core/channel/ichannel.hpp"
#include "core/channel/queries.hpp"
#include "core/config.hpp"
#include "core/llm/illm_client.hpp"
#include "core/media/imedia.hpp"
#include "core/storage/audit_store.hpp"
#include "core/telemetry/itelemetry.hpp"

#include "storage/history_importer.hpp"

#include <aw/tobus/event_bus.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace aw::smlq_sfw::app {

/* Exit codes of run_configured(), the README's "Exit codes" table: 0 a requested shutdown, 1 a configuration
   error (including a metrics_bind that cannot be bound), 2 the channel terminated on its own, 3 a start-up
   failure or an exception that escaped a handler. */
inline constexpr int kExitOk = 0;
inline constexpr int kExitConfig = 1;
inline constexpr int kExitChannelTerminated = 2;
inline constexpr int kExitFatal = 3;

/* How the host says "stop": a GUI's quit action, a TUI's key, a test's manual trigger. request_stop() is the
   only method called from the runtime's own threads; it must be safe to call from any thread. brain_stopped()
   is a hook the shutdown order exposes so a test can observe that the brain stops before the channel. */
class StopSource {
public:
    virtual ~StopSource() = default;
    [[nodiscard]] virtual bool stop_requested() const noexcept = 0;
    virtual void request_stop() noexcept = 0;
    virtual void brain_stopped() noexcept {}
    [[nodiscard]] virtual int signal_number() const noexcept { return 0; }
};

/* Builds the channel for the configured graph: the lifecycle half, the read side and — when the run's audit store is
   the production one and the factory builds it — the owner-command half over the same session. Production passes
   channel_tg::create_channel; a test passes a fake, which answers with no read side and no management half. This is
   the one slot a different frontend may want to fill differently. */
using ChannelFactory = std::function<core::channel::ChannelParts(
    std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&, std::shared_ptr<core::ITelemetry>,
    const core::MediaConfig&, std::shared_ptr<core::IAuditStore>)>;

/* What the host asks of the run besides serving the channel. `import_history` is `--import-history`'s export path:
   the run imports it once, before anything subscribes, so the operator sees what landed before the bot answers.
   `history_importer` is the importer that command runs — absent in production, where the storage module's own is
   opened on `storage.path`, and a fake in a test that pins the summary without a database. It is only read when
   `import_history` is set. `llm` and `tts` are the run's model client and its synthesizer: empty, the production
   choice, the graph builds both from the config; a test passes scripted ones, so a turn can be made to call a tool
   and to hold it for as long as the case needs. */
struct RunOptions {
    std::optional<std::string> import_history;
    std::shared_ptr<infra::storage::IHistoryImporter> history_importer;
    /* The file this run's configuration was read from — `--config`, `SMLQ_CONFIG_PATH` or `./config.json` resolved by
       `app::load_config`. The reload thread watches it, so the run applies an edit of the same file it started from;
       empty means no watcher and every setting restart-only, which is what a host that builds a `Config` itself
       gets. */
    std::string config_path;
    std::shared_ptr<core::llm::ILLMClient> llm;
    std::shared_ptr<core::media::ITTSClient> tts;
};

/* Runs the configured application graph — bus, channel, brain, telemetry — until the host asks it to stop, a
   signal arrives, the channel dies, or start-up fails. Takes no argv and performs no process-level side effect
   beyond the logger's level: a CLI, a TUI, a GUI or a library host all call this with their own StopSource. The
   caller owns the stop source and the channel factory; both must outlive the call. The config is read, never
   modified: a host that keeps it wipes its secret strings with `app::wipe_config_secrets` when the run returns —
   `app::run` does, from a scope guard that covers the exception path too. A `RunOptions::import_history` export is
   imported after the graph is built and before the channel starts; a failed import returns `kExitFatal` with the
   channel never started. Returns an exit code. */
int run_configured(const core::Config& config, ChannelFactory channel_factory, StopSource& stop_source,
                   const RunOptions& options = {});

/* The production signal adapter: SIGINT/SIGTERM set a flag the runtime observes, and a second signal during
   shutdown terminates the process as the default disposition would. Exposed so the bounded-signal test drives
   the same path with a fake channel. `options` is `run_configured`'s. */
int run_with_signals(const core::Config& config, ChannelFactory channel_factory, const RunOptions& options = {});

} // namespace aw::smlq_sfw::app

#endif // APP_RUNTIME_HPP
