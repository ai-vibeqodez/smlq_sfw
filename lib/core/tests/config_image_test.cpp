/** @file config_image_test.cpp The image section's own rules: the address that is a base URL, refused by key and never
    echoed, and the two directories that must be written and carry no control byte */

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <string>

namespace aw::smlq_sfw::core {

namespace {

/* A document whose `image` key is exactly `section`, over valid credentials. */
std::string config_json(const std::string& section) {
    return R"({"image":)" + section +
           R"(,"telegram":{"api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1}})";
}

} // namespace

/* docs/CONFIGURATION.md § Keys, the `image.*` rows: the endpoint is a provider endpoint's rule, and the two directories are
   non-empty and free of control bytes. Every refusal names the setting and never the value. */
TEST_CASE("config: the image section is a base URL and two directories", "[core][config]") {
    const auto* const section =
        R"({"endpoint":"http://comfyui-gpu:8188","workflow_dir":"workflows","output_dir":"data/user","submit_timeout_sec":60})";
    auto named = parse_config(config_json(section));
    const auto why = named ? std::string{} : named.error().message;
    INFO(why);
    REQUIRE(named);
    REQUIRE(named->image.endpoint == "http://comfyui-gpu:8188");
    REQUIRE(named->image.workflow_dir == "workflows");
    REQUIRE(named->image.output_dir == "data/user");
    CHECK(named->image.submit_timeout_sec == 60);

    /* The same rule as a provider endpoint, checked while the document is still JSON: userinfo is refused because the resolved
       configuration is logged, and the reason never echoes the text. */
    const std::string rule =
        "must be an HTTP(S) base URL without userinfo, query, fragment, whitespace, control bytes, or trailing slash";
    for (const char* url : {"", "comfyui:8188", "HTTP://comfyui:8188", "http://comfyui:8188/",
                            "http://u:secret@comfyui:8188", "http://comfyui:8188?x=1", "http://comfyui:8188/a b"}) {
        INFO(url);
        auto bad = parse_config(config_json(fmt::format(R"({{"endpoint":"{}"}})", url)));
        REQUIRE(!bad);
        REQUIRE(bad.error().code == ErrorCode::config_invalid);
        REQUIRE(bad.error().message == fmt::format("image.endpoint {}", rule));
        REQUIRE(!bad.error().message.contains("secret"));
    }

    /* An empty directory names nothing to read or write, and a control byte in one would forge the start-up record
       that logs it; a space stays legal, as it is in any path. */
    for (const char* key : {"workflow_dir", "output_dir"}) {
        INFO(key);
        auto empty = parse_config(config_json(fmt::format(R"({{"{}":""}})", key)));
        REQUIRE(!empty);
        REQUIRE(empty.error().code == ErrorCode::config_invalid);
        REQUIRE(empty.error().message == fmt::format("image.{} must be non-empty", key));
        auto control = parse_config(config_json(fmt::format(R"({{"{}":"data/x\ny"}})", key)));
        REQUIRE(!control);
        REQUIRE(control.error().message == fmt::format("image.{} must carry no control bytes", key));
        REQUIRE(!control.error().message.contains("data/x"));
        auto spaced = parse_config(config_json(fmt::format(R"({{"{}":"my photos/x"}})", key)));
        REQUIRE(spaced);
    }

    /* The rules hold for a Config built in code as well, which a test or a future host may do. */
    Config cfg;
    cfg.telegram.api_id = 1;
    cfg.telegram.api_hash = "abcdef0123456789abcdef0123456789";
    cfg.telegram.husband_user_id = 1;
    cfg.image.workflow_dir.clear();
    REQUIRE(validate_config(cfg) == "image.workflow_dir must be non-empty");
    cfg.image.workflow_dir = "/w";
    cfg.image.output_dir = "out\x01";
    REQUIRE(validate_config(cfg) == "image.output_dir must carry no control bytes");
    cfg.image.output_dir = "/u";
    REQUIRE(validate_config(cfg).empty());

    /* A key nobody reads is named by its dot path. */
    auto typo = parse_config(config_json(R"({"endpiont":"http://comfyui:8188"})"));
    REQUIRE(!typo);
    REQUIRE(typo.error().message == "unknown key 'image.endpiont'");
}

} // namespace aw::smlq_sfw::core
