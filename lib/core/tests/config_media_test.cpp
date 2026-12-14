/** @file config_media_test.cpp the media section's own rules: the caps that must be positive, the transcriber's
    address that is a base URL or the feature off, and seeing's switches, its cap and the description's bound */

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

namespace aw::smlq_sfw::core {

namespace {

/* Valid credentials only; every other field keeps its default. */
Config valid_config() {
    Config cfg;
    cfg.telegram.api_id = 12345;
    cfg.telegram.api_hash = "abcdef0123456789abcdef0123456789";
    cfg.telegram.husband_user_id = 1;
    return cfg;
}

} // namespace

/* The media section's three caps, the one address and seeing's two switches: an empty endpoint is the feature off (no
   rule at all), and a written one must be the same base URL a provider endpoint is, refused by key and never echoed. */
TEST_CASE("config: the media caps, the transcriber's address and seeing's switches",
          "[core][config][RULE-CHAT-13][RULE-CHAT-14]") {
    const std::string creds = R"("api_id": 1, "api_hash": "abcdef0123456789abcdef0123456789", "husband_user_id": 1)";
    const auto parse = [&creds](const std::string& media) {
        return parse_config(R"({"telegram": {)" + creds + R"(}, "media": )" + media + "}");
    };

    /* The defaults: the feature is off until an operator names a server, and the documented caps are in place. */
    auto cfg = valid_config();
    REQUIRE(cfg.media.transcription.endpoint.empty());
    REQUIRE(cfg.media.max_file_bytes == 20971520U);
    REQUIRE(cfg.media.voice_max_seconds == 300);
    REQUIRE(validate_config(cfg).empty());
    /* Seeing needs no address — the reply model describes the image — so its defaults are a switch that is on, a
       contact's images left alone, and the documented 20 MiB cap. */
    REQUIRE(cfg.media.vision_enabled);
    REQUIRE_FALSE(cfg.media.analyse_contacts);
    REQUIRE(cfg.media.max_image_bytes == 20971520U);
    /* The description's bound is the documented 2,000 characters, and the describer's model is the reply's until an
       operator names another. */
    REQUIRE(cfg.media.description_max_chars == 2000);
    REQUIRE(cfg.media.vision_model.empty());

    /* A named endpoint is checked as a base URL; the rule names the key and not the text. Hearing is on only when both
       the address and the model are named: a request that names no model is one the service cannot answer. */
    auto named = parse(R"({"transcription": {"endpoint": "http://speech:8000", "model": "whisper-small"}})");
    REQUIRE(named);
    REQUIRE(named->media.transcription.endpoint == "http://speech:8000");
    REQUIRE(named->media.transcription.model == "whisper-small");

    auto unmodelled = parse(R"({"transcription": {"endpoint": "http://speech:8000"}})");
    REQUIRE_FALSE(unmodelled);
    REQUIRE(unmodelled.error().code == ErrorCode::config_invalid);
    REQUIRE(unmodelled.error().message == "media.transcription.model must be non-empty");

    /* A model with no endpoint is hearing off with a leftover: it is never sent, so it is not refused. */
    auto idle_model = parse(R"({"transcription": {"model": "whisper-small"}})");
    REQUIRE(idle_model);
    REQUIRE(idle_model->media.transcription.endpoint.empty());

    auto bad = parse(R"({"transcription": {"endpoint": "speech:8000/v1", "model": "m"}})");
    REQUIRE_FALSE(bad);
    REQUIRE(bad.error().code == ErrorCode::config_invalid);
    REQUIRE(bad.error().message.starts_with("media.transcription.endpoint "));
    REQUIRE_FALSE(bad.error().message.contains("speech:8000"));

    /* The describer's model is free text that goes into a request header's place, so an empty one is "the reply's"
       and any other is taken as written. */
    auto modelled = parse(R"({"vision_model": "gemma-3-12b-it-abliterated", "description_max_chars": 500})");
    REQUIRE(modelled);
    REQUIRE(modelled->media.vision_model == "gemma-3-12b-it-abliterated");
    REQUIRE(modelled->media.description_max_chars == 500);

    /* 0 is not a cap: the off switch is the empty endpoint, so a zero is a typo and is refused while still JSON. */
    auto zero = parse(R"({"voice_max_seconds": 0})");
    REQUIRE_FALSE(zero);
    REQUIRE(zero.error().code == ErrorCode::config_invalid);
    REQUIRE(zero.error().message.contains("media.voice_max_seconds"));

    auto zero_bytes = parse(R"({"max_file_bytes": 0})");
    REQUIRE_FALSE(zero_bytes);
    REQUIRE(zero_bytes.error().message.contains("media.max_file_bytes"));

    /* The image cap is a cap in the same sense: 0 is a typo, refused while still JSON, because seeing's off switch
       is `vision_enabled`. */
    auto zero_image = parse(R"({"max_image_bytes": 0})");
    REQUIRE_FALSE(zero_image);
    REQUIRE(zero_image.error().code == ErrorCode::config_invalid);
    REQUIRE(zero_image.error().message.contains("media.max_image_bytes"));

    auto zero_chars = parse(R"({"description_max_chars": 0})");
    REQUIRE_FALSE(zero_chars);
    REQUIRE(zero_chars.error().message.contains("media.description_max_chars"));

    auto switches = parse(R"({"vision_enabled": false, "analyse_contacts": true})");
    REQUIRE(switches);
    REQUIRE_FALSE(switches->media.vision_enabled);
    REQUIRE(switches->media.analyse_contacts);

    /* A wrong key is named by its dot path, the nested section included. */
    auto typo = parse(R"({"transcription": {"endpiont": "http://speech:8000"}})");
    REQUIRE_FALSE(typo);
    REQUIRE(typo.error().message == "unknown key 'media.transcription.endpiont'");
}

} // namespace aw::smlq_sfw::core
