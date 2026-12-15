/** @file test_import_history.cpp --import-history at the run's seam: the summary record it logs, and a refused
    import ending the run with the channel never started */

#include "app/runtime.hpp"

#include "storage/history_importer.hpp"
#include "telemetry/logger.hpp"

#include "test_env.hpp"

#include <aw/tobus/tobus.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;

/* The host's side of a run: the case ends it when it has seen what it needed. */
struct ManualStop final : aw::smlq_sfw::app::StopSource {
    std::atomic<bool> requested{false};
    [[nodiscard]] bool stop_requested() const noexcept override { return requested.load(); }
    void request_stop() noexcept override { requested.store(true); }
};

/* A channel that only records its lifecycle: the import is what these cases are about, and this is enough for a run
   that starts and stops. */
struct RecordingChannel final : aw::smlq_sfw::core::channel::IChannel {
    RecordingChannel(std::atomic<bool>& started_value, std::atomic<bool>& stopped_value)
        : started(started_value),
          stopped(stopped_value) {}

    std::atomic<bool>& started;
    std::atomic<bool>& stopped;

    aw::tpl::threading::tasks::Task<void> start() override {
        started.store(true);
        co_return;
    }
    aw::tpl::threading::tasks::Task<void> stop() override {
        stopped.store(true);
        co_return;
    }
    void stop_accepting() override {}
};

/* The importer seam: what the app asked of it, without a database or a model. The hook is recorded, never called —
   one real embedding needs a server, and test_memory_writer.cpp owns that half. */
struct FakeImporter final : aw::smlq_sfw::infra::storage::IHistoryImporter {
    std::string path;
    bool got_hook = false;
    std::optional<aw::smlq_sfw::core::Error> fail_with;
    aw::smlq_sfw::infra::storage::ImportSummary answer;

    aw::tpl::threading::tasks::Task<
        std::expected<aw::smlq_sfw::infra::storage::ImportSummary, aw::smlq_sfw::core::Error>>
    import(aw::smlq_sfw::core::TraceId, std::string export_path,
           aw::smlq_sfw::infra::storage::HistoryEmbedHook embed) override {
        path = std::move(export_path);
        got_hook = static_cast<bool>(embed);
        if (fail_with) co_return std::unexpected(*fail_with);
        co_return answer;
    }
};

/* The run's own log, in the directory the test tree scopes TMPDIR to: opened before the run and read after it. The
   logger appends, so the file starts empty. */
fs::path fresh_log() {
    const auto path = fs::temp_directory_path() / "smlq_import_history_test.log";
    fs::create_directories(path.parent_path());
    fs::remove(path);
    return path;
}

std::string slurp(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

/* --import-history runs after the graph is built and before anything subscribes: the summary record carries the
   import's own counts, and the channel then serves as usual. */
TEST_CASE("app: --import-history imports before the channel starts and logs the summary", "[app][run][E2E-CLI-08]") {
    smlq_test::ScratchDatabase db{"import"};
    aw::smlq_sfw::core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    auto importer = std::make_shared<FakeImporter>();
    importer->answer = aw::smlq_sfw::infra::storage::ImportSummary{
        .source = "export.json", .file_hash = "abc123", .imported = 3, .skipped = 2, .quarantined = 1, .batches = 2};
    const auto log_path = fresh_log();
    aw::smlq_sfw::telemetry::Logger::Init("import-test");
    aw::smlq_sfw::telemetry::Logger::OpenFile(log_path, 16, 3);

    ManualStop stop;
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<int> result{-1};
    std::thread worker([&] {
        const aw::smlq_sfw::app::ChannelFactory factory =
            [&](std::shared_ptr<aw::tobus::IEventBus>, const aw::smlq_sfw::core::TelegramConfig&,
                std::shared_ptr<aw::smlq_sfw::core::ITelemetry>, const aw::smlq_sfw::core::MediaConfig&,
                std::shared_ptr<aw::smlq_sfw::core::IAuditStore>) {
                return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<RecordingChannel>(started, stopped),
                                                                 nullptr, nullptr};
            };
        aw::smlq_sfw::app::RunOptions options;
        options.import_history = "export.json";
        options.history_importer = importer;
        result.store(aw::smlq_sfw::app::run_configured(config, factory, stop, options));
    });

    /* A start-up is never bounded by wall-clock: the case waits for the channel's start for as long as the run
       lives, and gives up only when the run has already returned. */
    while (!started.load() && result.load() == -1)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(started.load());
    stop.request_stop();
    worker.join();
    REQUIRE(result.load() == 0);
    /* The channel starts only after the import returned, so the fake has both by the time start() has run. */
    REQUIRE(importer->path == "export.json");
    REQUIRE(importer->got_hook);
    aw::smlq_sfw::telemetry::Logger::Shutdown();

    const auto log = slurp(log_path);
    REQUIRE(log.contains("app: history import done"));
    CHECK(log.contains("source=export.json"));
    CHECK(log.contains("hash=abc123"));
    CHECK(log.contains("imported=3"));
    CHECK(log.contains("skipped=2"));
    CHECK(log.contains("quarantined=1"));
    CHECK(log.contains("batches=2"));
    CHECK(log.contains("elapsed_ms="));
}

/* A refused import is one Error naming the code and exit 3, with the channel never started: the bot does not run on a
   memory the operator believed had imported. */
TEST_CASE("app: a failed --import-history ends the run before the channel starts", "[app][run]") {
    smlq_test::ScratchDatabase db{"import-fail"};
    aw::smlq_sfw::core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    auto importer = std::make_shared<FakeImporter>();
    importer->fail_with =
        aw::smlq_sfw::core::Error{aw::smlq_sfw::core::ErrorCode::memory_import_invalid, "the export has no chats"};
    const auto log_path = fresh_log();
    aw::smlq_sfw::telemetry::Logger::Init("import-fail-test");
    aw::smlq_sfw::telemetry::Logger::OpenFile(log_path, 16, 3);

    ManualStop stop;
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    const aw::smlq_sfw::app::ChannelFactory factory =
        [&](std::shared_ptr<aw::tobus::IEventBus>, const aw::smlq_sfw::core::TelegramConfig&,
            std::shared_ptr<aw::smlq_sfw::core::ITelemetry>, const aw::smlq_sfw::core::MediaConfig&,
            std::shared_ptr<aw::smlq_sfw::core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<RecordingChannel>(started, stopped),
                                                             nullptr, nullptr};
        };
    aw::smlq_sfw::app::RunOptions options;
    options.import_history = "broken.json";
    options.history_importer = importer;
    /* No worker thread: the run returns before its loop, which is exactly what this case pins. */
    REQUIRE(aw::smlq_sfw::app::run_configured(config, factory, stop, options) == 3);
    aw::smlq_sfw::telemetry::Logger::Shutdown();
    REQUIRE_FALSE(started.load());
    REQUIRE_FALSE(stopped.load());

    const auto log = slurp(log_path);
    REQUIRE(log.contains("app: history import failed"));
    CHECK(log.contains("source=broken.json"));
    CHECK(log.contains("memory_import_invalid"));
    CHECK(log.contains("the export has no chats"));
}
