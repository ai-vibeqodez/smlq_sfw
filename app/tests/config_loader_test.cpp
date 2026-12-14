/** @file config_loader_test.cpp The path policy load_config() applies before a config is read: --config beats
    SMLQ_CONFIG_PATH beats ./config.json, a flag without a value or an explicit missing path fails at once, and an
    absent default reads the built-in defaults, which are then rejected for carrying no credentials. */

#include "app/config_loader.hpp"

#include "log_capture.hpp"
#include "test_env.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace app = aw::smlq_sfw::app;
using aw::smlq_sfw::core::Config;
using aw::smlq_sfw::core::ErrorCode;
using aw::smlq_sfw::core::McpServerSettings;

namespace {

constexpr const char* kPathEnv = "SMLQ_CONFIG_PATH";
/* Valid credentials; the loader rejects anything without them. */
constexpr const char* kCredentials =
    R"("api_id": 1, "api_hash": "abcdef0123456789abcdef0123456789", "husband_user_id": 1)";

/* Unsets the only env var the loader reads so tests are independent of the host environment. */
struct CleanEnv {
    CleanEnv() { smlq_test::unset_env(kPathEnv); }
    ~CleanEnv() { smlq_test::unset_env(kPathEnv); }
};

std::string write_file(const char* name, const std::string& body) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << body;
    return path.string();
}

std::expected<aw::smlq_sfw::core::Config, aw::smlq_sfw::core::Error> load(std::vector<std::string> args) {
    std::vector<std::string> storage{"smlq_sfw"};
    storage.insert(storage.end(), args.begin(), args.end());
    std::vector<char*> argv(storage.size());
    std::ranges::transform(storage, argv.begin(), [](std::string& a) { return a.data(); });
    return app::load_config(std::span<char*>{argv});
}

} // namespace

TEST_CASE("config_loader: --config flag beats SMLQ_CONFIG_PATH", "[app][config]") {
    CleanEnv env;
    const auto flag_file =
        write_file("smlq_cfg_flag.json",
                   std::string{R"({"logging": {"file": "from-flag.log"}, "telegram": {)"} + kCredentials + "}}");
    const auto env_file =
        write_file("smlq_cfg_env.json",
                   std::string{R"({"logging": {"file": "from-env.log"}, "telegram": {)"} + kCredentials + "}}");
    smlq_test::set_env(kPathEnv, env_file);

    REQUIRE(load({})->logging.file == "from-env.log");
    REQUIRE(load({"--config", flag_file})->logging.file == "from-flag.log");
    REQUIRE(load({"--config=" + flag_file})->logging.file == "from-flag.log");
}

TEST_CASE("config_loader: an overlay merges the base it extends", "[app][config]") {
    CleanEnv env;
    write_file("smlq_cfg_extends_base.json", R"({"logging": {"level": "DEBUG"}})");
    const auto overlay = write_file(
        "smlq_cfg_extends_overlay.json",
        std::string{R"({"extends": "smlq_cfg_extends_base.json", "logging": {"max_size_mb": 8}, "telegram": {)"} +
            kCredentials + "}}");
    smlq_test::set_env(kPathEnv, overlay);

    auto cfg = load({});
    REQUIRE(cfg);
    CHECK(cfg->logging.level == "DEBUG"); /* the base */
    CHECK(cfg->logging.max_size_mb == 8); /* the overlay */
    CHECK(cfg->telegram.api_id == 1);     /* the overlay's credentials satisfy validation */
}

TEST_CASE("config_loader: explicit missing path fails, missing default path fails closed", "[app][config]") {
    CleanEnv env;
    auto missing = load({"--config", "/nonexistent/smlq.json"});
    REQUIRE_FALSE(missing);
    REQUIRE(missing.error().code == ErrorCode::config_read_fail);

    REQUIRE_FALSE(load({"--config"})); /* flag without a value */

    /* No flag, no env, no ./config.json in an empty cwd: built-in defaults carry no credentials and must not start. */
    const auto old_cwd = std::filesystem::current_path();
    const auto empty_dir = std::filesystem::temp_directory_path() / "smlq_empty_cwd";
    std::filesystem::create_directories(empty_dir);
    std::filesystem::current_path(empty_dir);
    auto defaults = load({});
    std::filesystem::current_path(old_cwd);
    REQUIRE_FALSE(defaults);
    REQUIRE(defaults.error().code == ErrorCode::config_invalid);
    REQUIRE(defaults.error().message == "telegram.api_id must be > 0");
}

/* argv may be empty: a library host builds one without a program name. Computing begin() + 1 on it would read past
   the end, so the flag scan starts at index 1 only when there is one, and no argument at all is the default path:
   the Warn, then the fresh config that fails closed. The Warn is read from a capture that replaces the default logger:
   on Win32 spdlog's console sink takes the output handle when it is built, so a stdout capture opened after the logger
   is not where the line goes. */
TEST_CASE("config_loader: an empty argv falls back to the default path", "[app][config]") {
    CleanEnv env;
    const auto old_cwd = std::filesystem::current_path();
    const auto empty_dir = std::filesystem::temp_directory_path() / "smlq_empty_argv_cwd";
    std::filesystem::create_directories(empty_dir);
    std::filesystem::current_path(empty_dir);

    smlq_test::LogCapture capture;
    auto defaults = app::load_config(std::span<char*>{});
    std::filesystem::current_path(old_cwd);

    std::filesystem::remove_all(empty_dir);
    REQUIRE_FALSE(defaults);
    REQUIRE(defaults.error().code == ErrorCode::config_invalid);
    CHECK_FALSE(capture.warn_containing("not found, using built-in defaults").empty());
}

TEST_CASE("config_loader: invalid file fails startup", "[app][config]") {
    CleanEnv env;
    auto bad = load({"--config", write_file("smlq_cfg_bad.json",
                                            R"({"telegram": {"contact_rate": {"burst": 0, "refill_per_sec": 1}}})")});
    REQUIRE_FALSE(bad);
    REQUIRE(bad.error().code == ErrorCode::config_invalid);
}

TEST_CASE("config_loader: wiping the config empties the Telegram secrets and MCP header and env values and nothing "
          "else",
          "[app][config]") {
    Config config;
    config.telegram.api_id = 1;
    config.telegram.api_hash = "abcdef0123456789abcdef0123456789";
    config.telegram.phone = "+15551234567";
    config.telegram.proxy = "tg://socks?server=10.0.0.1&port=1080&user=u&pass=p";
    config.telegram.tdlib_db_key = "0a1b2c3d4e5f60718293a4b5c6d7e8f9";
    config.telegram.tdlib_db_path = "/tmp/smlq_tdlib_db";
    config.llm.providers.front().api_key = "provider-chat-secret";
    config.llm.embedding_providers.front().api_key = "provider-embed-secret";
    McpServerSettings server;
    server.name = "docs";
    server.endpoint = "https://mcp.example.com/mcp";
    server.headers.emplace("Authorization", "Bearer secret-token");
    server.headers.emplace("X-Api-Key", "another-secret");
    server.env.emplace("MCP_TOKEN", "env-secret");
    config.mcp.servers = {server};

    app::wipe_config_secrets(config);

    REQUIRE(config.telegram.api_hash.empty());
    REQUIRE(config.telegram.phone.empty());
    REQUIRE(config.telegram.proxy.empty());
    REQUIRE(config.telegram.tdlib_db_key.empty());
    REQUIRE(config.llm.providers.front().api_key.empty());
    REQUIRE(config.llm.embedding_providers.front().api_key.empty());
    /* A configured header or env value is a secret and is wiped; the names, the endpoint and the server's name are
       not. */
    for (const auto& [name, value] : config.mcp.servers.at(0).headers) {
        INFO(name);
        REQUIRE(value.empty());
    }
    for (const auto& [name, value] : config.mcp.servers.at(0).env) {
        INFO(name);
        REQUIRE(value.empty());
    }
    REQUIRE(config.mcp.servers.at(0).name == "docs");
    REQUIRE(config.mcp.servers.at(0).endpoint == "https://mcp.example.com/mcp");
    /* Not secrets: a caller that re-reads the config after the run still finds them. */
    REQUIRE(config.telegram.api_id == 1);
    REQUIRE(config.telegram.tdlib_db_path == "/tmp/smlq_tdlib_db");
}
