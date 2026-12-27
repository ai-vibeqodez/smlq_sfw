/** @file config_extends_test.cpp load_config_file's one-level `extends`: the merge rules, the file each error names and
    the failure modes (a missing base, a base that extends, a wrong root, the size cap). */

#include "core/config.hpp"
#include "scratch_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::core {

namespace {

/* The credential block every document in this file needs to pass validate_config(). */
constexpr std::string_view kTelegram =
    R"({"api_id": 12345, "api_hash": "abcdef0123456789abcdef0123456789", "husband_user_id": 1})";

/* The telegram block appended just before the closing brace of an otherwise complete document. */
std::string with_telegram(std::string document) {
    const auto close = document.rfind('}');
    const bool empty = close != std::string::npos && close > 0 && document.at(close - 1) == '{';
    std::string entry = empty ? "" : ", ";
    entry += "\"telegram\": ";
    entry += kTelegram;
    document.insert(close, entry);
    return document;
}

} // namespace

TEST_CASE("config extends: the child overrides one key and keeps the base's siblings", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_merge");
    dir.write(
        "config.base.json",
        with_telegram(R"({"logging": {"level": "DEBUG", "file": "base.log", "max_size_mb": 16, "max_files": 3}})"));
    dir.write("config.local.json", R"({
        "extends": "config.base.json",
        "logging": {"max_size_mb": 8}
    })");

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(cfg);
    REQUIRE(cfg->logging.level == "DEBUG");         /* base-only */
    REQUIRE(cfg->logging.file == "base.log");       /* base-only */
    REQUIRE(cfg->logging.max_size_mb == 8);         /* the child wins */
    REQUIRE(cfg->logging.max_files == 3);           /* not repeated by the child */
    REQUIRE(cfg->telegram.api_id == 12345);         /* the base's credentials survive */
    REQUIRE(cfg->metrics_bind == "127.0.0.1:9090"); /* a key neither file names keeps its default */
}

TEST_CASE("config extends: credentials may come from the child", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_creds");
    dir.write("config.base.json", R"({"logging": {"level": "DEBUG"}})");
    std::string child_document = R"({"extends": "config.base.json", "telemetry_enabled": false, "telegram": )";
    child_document += kTelegram;
    child_document += "}";
    dir.write("config.local.json", child_document);

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(cfg);
    REQUIRE(cfg->logging.level == "DEBUG");
    REQUIRE(!cfg->telemetry_enabled); /* set by the child alone */
    REQUIRE(cfg->telegram.api_id == 12345);
}

TEST_CASE("config extends: the base is resolved beside the file that names it", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_relative");
    dir.write("config.base.json", with_telegram("{}"));
    dir.write("nested/config.local.json", R"({"extends": "../config.base.json", "logging": {"level": "WARN"}})");

    auto cfg = load_config_file(dir.file("nested/config.local.json"));
    REQUIRE(cfg);
    REQUIRE(cfg->logging.level == "WARN");
}

TEST_CASE("config extends: a missing base is config_read_fail naming the base", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_missing");
    dir.write("config.local.json", R"({"extends": "config.base.json"})");

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_read_fail);
    CHECK(cfg.error().message.contains("config.base.json"));
}

TEST_CASE("config extends: extends must be a non-empty string", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_type");
    dir.write("config.base.json", with_telegram("{}"));
    constexpr auto bodies = std::to_array<const char*>({R"({"extends": 3})", R"({"extends": ""})"});
    for (const char* body : bodies) {
        INFO(body);
        dir.write("config.local.json", body);
        auto cfg = load_config_file(dir.file("config.local.json"));
        REQUIRE(!cfg);
        REQUIRE(cfg.error().code == ErrorCode::config_invalid);
        CHECK(cfg.error().message.contains("extends must be a non-empty string"));
    }
}

TEST_CASE("config extends: an extended config cannot extend another file", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_chain");
    dir.write("config.base.json", with_telegram(R"({"extends": "config.parent.json"})"));
    dir.write("config.local.json", R"({"extends": "config.base.json"})");

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_invalid);
    CHECK(cfg.error().message.contains("config.base.json"));
    CHECK(cfg.error().message.contains("cannot extend another file"));
}

TEST_CASE("config extends: an unknown root key names the file that holds it", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_unknown");
    dir.write("config.base.json", with_telegram(R"({"nmae": "typo"})"));
    dir.write("config.local.json", R"({"extends": "config.base.json"})");

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_invalid);
    /* The base's own path, not the file the loader was asked for. */
    CHECK(cfg.error().message.contains("config.base.json: unknown key 'nmae'"));

    dir.write("config.clean.base.json", with_telegram("{}"));
    dir.write("config.other.json", R"({"extends": "config.clean.base.json", "nmae": 1})");
    auto other = load_config_file(dir.file("config.other.json"));
    REQUIRE(!other);
    CHECK(other.error().message.contains("config.other.json: unknown key 'nmae'"));
}

TEST_CASE("config extends: a base that is not a JSON object names the base", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_bad_base");
    dir.write("config.base.json", "[]");
    dir.write("config.local.json", R"({"extends": "config.base.json"})");

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_invalid);
    CHECK(cfg.error().message.contains("config.base.json"));
    CHECK(cfg.error().message.contains("root must be a JSON object"));
}

TEST_CASE("config extends: a base that is not valid JSON is config_parse_fail naming the base",
          "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_bad_json");
    dir.write("config.base.json", "{");
    dir.write("config.local.json", R"({"extends": "config.base.json"})");

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_parse_fail);
    CHECK(cfg.error().message.contains("config.base.json"));
}

TEST_CASE("config extends: the base is capped like the selected file", "[core][config][extends]") {
    TempDir dir("smlq_cfg_extends_cap");
    dir.write("config.base.json", std::string(kMaxConfigFileBytes + 1, 'x'));
    dir.write("config.local.json", R"({"extends": "config.base.json"})");

    auto cfg = load_config_file(dir.file("config.local.json"));
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_read_fail);
    CHECK(cfg.error().message.contains("1048576"));
}

TEST_CASE("config extends: a text document cannot resolve extends", "[core][config][extends]") {
    auto cfg = parse_config(R"({"extends": "config.base.json"})");
    REQUIRE(!cfg);
    REQUIRE(cfg.error().code == ErrorCode::config_invalid);
    CHECK(cfg.error().message.contains("extends"));
}

} // namespace aw::smlq_sfw::core
