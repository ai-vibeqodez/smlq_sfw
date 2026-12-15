/** @file test_graph.cpp the built graph's tool executor, image generator and synthesizer: the three `infra` products
    the root injects as `core` queries and commands, one with the catalog of a build whose channel has no read side */

#include "wiring/graph.hpp"

#include "comfy/comfy_client.hpp"
#include "mcp/mcp_client.hpp"
#include "core/channel/ichannel.hpp"
#include "core/config.hpp"
#include "core/image/iimage_generator.hpp"
#include "core/media/imedia.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/tools/executor.hpp"

#include <aw/tobus/event_bus.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

#include "speech/wyoming_tts_client.hpp"
#include "web/web_content_source.hpp"

#include "test_env.hpp"

namespace app = aw::smlq_sfw::app;
namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;

namespace {

/* build_graph builds, never starts: nothing is ever called on this channel, and the graph's disposal is what the
   case checks did not crash. */
struct IdleChannel final : core::channel::IChannel {
    tasks::Task<void> start() override { co_return; }
    tasks::Task<void> stop() override { co_return; }
    void stop_accepting() override {}
};

/* The host's stop seam, which the graph only stores. */
struct NoStop final : app::StopSource {
    [[nodiscard]] bool stop_requested() const noexcept override { return false; }
    void request_stop() noexcept override {}
};

} // namespace

TEST_CASE("app: the graph builds with the tool executor, the image generator and the synthesizer injected", "[app]") {
    smlq_test::ScratchDatabase db{"graph"};
    core::Config config;
    /* No /metrics endpoint: a case must not bind a port the other tests or a parallel binary may hold. */
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    /* The synthesizer reads its cache directory when it is built: a case must not look at a real one. */
    config.voice.cache_dir = (std::filesystem::path{db.path()}.parent_path() / "tts-cache").string();

    NoStop stop;
    const auto graph = app::wiring::build_graph(
        config,
        [](std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&, std::shared_ptr<core::ITelemetry>,
           const core::MediaConfig&, std::shared_ptr<core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<IdleChannel>(), nullptr, nullptr};
        },
        std::make_shared<app::wiring::RunState>(stop));
    INFO("build_graph exit code " << (graph ? 0 : graph.error()));
    REQUIRE(graph.has_value());

    /* The executor is the tools domain's own product, held as `core`'s query so the root links no provider and Brain
       the domain not at all. This channel has no read side, so the channel family registers nothing — and the notes
       tools still do, because they need only the store and the client the graph already built. The picture family
       registers too: the graph built the character spec, the generator and — vision being on by default — the
       describer, and injected all three with the husband's id. */
    REQUIRE((*graph)->tools != nullptr);
    const auto catalog = (*graph)->tools->list_tools("0123456789abcdef");
    REQUIRE(catalog.version == 4);
    REQUIRE(catalog.specs.size() == 4);
    REQUIRE(catalog.specs.at(0).name == "remember_note");
    REQUIRE(catalog.specs.at(1).name == "search_notes");
    REQUIRE(catalog.specs.at(2).name == "take_photo");
    REQUIRE(catalog.specs.at(3).name == "record_audio");
    /* And it reached Brain: the graph's factory built the orchestrator over the pipeline that holds it. */
    REQUIRE((*graph)->orchestrator != nullptr);

    /* The image generator is the ComfyUI client the `image` section configures — `infra::comfy`'s own product behind
       `core`'s query — present in every graph, asked by `take_photo` alone. */
    const auto& image = (*graph)->image_generator;
    REQUIRE(image != nullptr);
    REQUIRE(dynamic_cast<const aw::smlq_sfw::infra::comfy::ComfyClient*>(image.get()) != nullptr);

    /* The synthesizer is the Wyoming client the `voice` section configures — present while voice is on, which is the
       default, and absent when the section turns it off: nothing is then built that could speak. */
    const auto& tts = (*graph)->tts;
    REQUIRE(tts != nullptr);
    REQUIRE(dynamic_cast<const aw::smlq_sfw::infra::speech::WyomingTtsClient*>(tts.get()) != nullptr);

    /* The web source is absent while `web.enabled` is off — the default, and the documented "no web": nothing is
       built that could fetch, and no poll is built that could ask it. On, with a feed, it is `infra::web`'s client
       reading the section, and the poll that reads the feeds into the store is built beside it. */
    REQUIRE((*graph)->web == nullptr);
    REQUIRE((*graph)->web_ingest == nullptr);
    core::Config reading = config;
    reading.web.enabled = true;
    reading.web.feeds = {"https://example.com/feed"};
    const auto reader = app::wiring::build_graph(
        reading,
        [](std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&, std::shared_ptr<core::ITelemetry>,
           const core::MediaConfig&, std::shared_ptr<core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<IdleChannel>(), nullptr, nullptr};
        },
        std::make_shared<app::wiring::RunState>(stop));
    INFO("build_graph exit code " << (reader ? 0 : reader.error()));
    REQUIRE(reader.has_value());
    REQUIRE(dynamic_cast<const aw::smlq_sfw::infra::web::WebContentSource*>((*reader)->web.get()) != nullptr);
    REQUIRE((*reader)->web_ingest != nullptr);

    /* The MCP client is absent while `mcp.enabled` is off — the default, the documented "no MCP". On, configured
       from the section, it is infra::mcp's client; the tool executor starts its refresh thread, and a stdio server
       that cannot be started contributes nothing rather than failing the graph. */
    REQUIRE((*graph)->mcp == nullptr);
    core::Config speaking_mcp = config;
    speaking_mcp.mcp.enabled = true;
    core::McpServerSettings mcp_server;
    mcp_server.name = "local";
    mcp_server.transport = "stdio";
    mcp_server.command = "fake-server";
    mcp_server.args = {"--flag", "two words"};
    mcp_server.env.emplace("TOKEN", "env-secret");
    speaking_mcp.mcp.servers = {mcp_server};
    const auto with_mcp = app::wiring::build_graph(
        speaking_mcp,
        [](std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&, std::shared_ptr<core::ITelemetry>,
           const core::MediaConfig&, std::shared_ptr<core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<IdleChannel>(), nullptr, nullptr};
        },
        std::make_shared<app::wiring::RunState>(stop));
    INFO("build_graph exit code " << (with_mcp ? 0 : with_mcp.error()));
    REQUIRE(with_mcp.has_value());
    REQUIRE(dynamic_cast<const aw::smlq_sfw::infra::mcp::McpClient*>((*with_mcp)->mcp.get()) != nullptr);
    /* A server that cannot answer contributes no tool: the local catalog is still the four tools of this build. */
    REQUIRE((*with_mcp)->tools->list_tools("0123456789abcdef").specs.size() == 4);

    core::Config silent = config;
    silent.voice.enabled = false;
    const auto muted = app::wiring::build_graph(
        silent,
        [](std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&, std::shared_ptr<core::ITelemetry>,
           const core::MediaConfig&, std::shared_ptr<core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<IdleChannel>(), nullptr, nullptr};
        },
        std::make_shared<app::wiring::RunState>(stop));
    INFO("build_graph exit code " << (muted ? 0 : muted.error()));
    REQUIRE(muted.has_value());
    REQUIRE((*muted)->tts == nullptr);
    /* And the catalog follows: with no synthesizer there is no `record_audio` for the model to ask for. */
    const auto muted_catalog = (*muted)->tools->list_tools("0123456789abcdef");
    REQUIRE(muted_catalog.specs.size() == 3);
    REQUIRE(std::ranges::none_of(muted_catalog.specs, [](const auto& spec) { return spec.name == "record_audio"; }));
}
