/** @file workflow_test.cpp The template contract: the three placeholders, the allowlist of nodes and inputs, and the
    bounds — a side, a batch, a seed, a prompt — that a filled graph is held to before anything is submitted */

#include "workflow.hpp"

#include "comfy/comfy_client.hpp"

#include "comfy_fake.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>

#include <fmt/format.h>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::comfy {

namespace {

using testing::kTemplate;
using testing::put;

[[nodiscard]] PromptFill fill() {
    return PromptFill{.prompt = "a lighthouse at dusk", .negative_prompt = "blurry", .seed = 42};
}

/* One input of one node of a template's graph: the mutation almost every refused case below is. */
void input(nlohmann::json& graph, std::string_view node, std::string_view name, nlohmann::json value) {
    put(graph.at(node).at("inputs"), name, std::move(value));
}

/* kTemplate with `mutate` applied to its graph. */
template <typename Mutate>
[[nodiscard]] std::string changed(Mutate mutate) {
    auto graph = nlohmann::json::parse(kTemplate);
    mutate(graph);
    return graph.dump();
}

} // namespace

/* Pins docs/LLM.md § Drawing: the image generator, "a text-to-image graph is ten to twenty" and the bounds it
   states for a side and a prompt; the literal, not the constant's spelling. */
TEST_CASE("comfy: the template's bounds are the documented numbers", "[comfy]") {
    STATIC_REQUIRE(kMaxImageSide == 1024);
    STATIC_REQUIRE(kMinImageSide == 64);
    STATIC_REQUIRE(kMaxPromptChars == 2000);
    STATIC_REQUIRE(kMaxNodes == 64);
}

TEST_CASE("comfy: a template is filled with the prompt and the seed and admitted node by node", "[comfy]") {
    auto workflow = build_workflow(kTemplate, fill());
    REQUIRE(workflow);
    /* The picture is read from the saver node, and the request's two values stand where the placeholders were. */
    CHECK(workflow->saver == "9");
    CHECK(workflow->graph.at("107").at("inputs").at("text") == "a lighthouse at dusk");
    CHECK(workflow->graph.at("133").at("inputs").at("seed") == 42);
    /* Everything else is the template's own: its sampler settings and the model files it names. */
    CHECK(workflow->graph.at("133").at("inputs").at("steps") == 4);
    CHECK(workflow->graph.at("105").at("inputs").at("width") == 1024);
    CHECK(workflow->graph.at("126").at("inputs").at("unet_name") == "flux-2-klein-9b-kv-fp8.safetensors");

    /* An editor's title is not posted: only the class and the inputs are the graph. */
    auto titled =
        changed([](nlohmann::json& graph) { put(graph.at("126"), "_meta", {{"title", "Load Diffusion Model"}}); });
    auto built = build_workflow(titled, fill());
    REQUIRE(built);
    CHECK_FALSE(built->graph.at("126").contains("_meta"));
}

/* The negative prompt is the template's to use: a Flux graph has none — its negative conditioning is the positive
   one zeroed out — and an SDXL graph encodes a second text. */
TEST_CASE("comfy: a negative prompt placeholder is filled where the template holds it", "[comfy]") {
    auto two_texts = changed([](nlohmann::json& graph) {
        put(graph, "108",
            {{"class_type", "CLIPTextEncode"},
             {"inputs", {{"text", "{{negative_prompt}}"}, {"clip", nlohmann::json::array({"146", 0})}}}});
        input(graph, "133", "negative", nlohmann::json::array({"108", 0}));
    });
    auto workflow = build_workflow(two_texts, fill());
    REQUIRE(workflow);
    CHECK(workflow->graph.at("108").at("inputs").at("text") == "blurry");
    CHECK(workflow->graph.at("136").at("inputs").at("conditioning") == nlohmann::json::array({"107", 0}));
}

TEST_CASE("comfy: a node class or an input outside the allowlist is refused", "[comfy]") {
    struct Case {
        const char* what;
        std::string graph;
        std::string_view reason;
    };
    const std::array cases{
        Case{"a node that reads a file of its own", changed([](nlohmann::json& graph) {
                 put(graph, "151", {{"class_type", "LoadImage"}, {"inputs", {{"image", "portrait.png"}}}});
             }),
             "node '151' is of a class this client does not admit"},
        Case{"a node that changes a picture's size", changed([](nlohmann::json& graph) {
                 put(graph, "115",
                     {{"class_type", "ImageScale"},
                      {"inputs",
                       {{"width", 1024},
                        {"height", 1024},
                        {"crop", "center"},
                        {"upscale_method", "lanczos"},
                        {"image", nlohmann::json::array({"104", 0})}}}});
             }),
             "node '115' is of a class this client does not admit"},
        Case{"a saver that writes elsewhere", changed([](nlohmann::json& graph) {
                 put(graph, "1",
                     {{"class_type", "PreviewImage"}, {"inputs", {{"images", nlohmann::json::array({"104", 0})}}}});
             }),
             "node '1' is of a class this client does not admit"},
        Case{"a custom package's node", changed([](nlohmann::json& graph) {
                 put(graph, "152",
                     {{"class_type", "Power Lora Loader (rgthree)"}, {"inputs", nlohmann::json::object()}});
             }),
             "node '152' is of a class this client does not admit"},
        Case{"an input of an admitted node nobody vouches for",
             changed([](nlohmann::json& graph) { input(graph, "133", "foo", 1); }),
             "node '133' carries an input this client does not read"},
        Case{"a key of a node that is neither its class nor its inputs",
             changed([](nlohmann::json& graph) { put(graph.at("133"), "extra", 1); }),
             "node '133' carries a key this client does not read"},
        Case{"a node whose inputs are not an object",
             changed([](nlohmann::json& graph) { put(graph.at("133"), "inputs", nlohmann::json::array()); }),
             "node '133' carries no inputs object"},
        Case{"a node with an id a link could not name", changed([](nlohmann::json& graph) {
                 put(graph, "../x", {{"class_type", "VAELoader"}, {"inputs", {{"vae_name", "ae.safetensors"}}}});
             }),
             "a node of the template has an id this client does not read"},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        auto workflow = build_workflow(entry.graph, fill());
        REQUIRE_FALSE(workflow);
        CHECK(workflow.error() == entry.reason);
    }
}

/* RULE-RATE-10's pixel ceiling, held where the size is written: a side is a number in 64..1024 — a link to a node
   that would compute it is refused, because a link is a size this client cannot read. */
TEST_CASE("comfy: the pixel ceiling, the batch and the seed are held in the graph", "[comfy][RULE-RATE-10]") {
    struct Case {
        const char* what;
        std::string graph;
        std::string_view reason;
    };
    const std::array cases{
        Case{"a side over the ceiling", changed([](nlohmann::json& graph) { input(graph, "105", "width", 2048); }),
             "node '105': input 'width' must be a side of 64..1024 pixels"},
        Case{"a side under the floor", changed([](nlohmann::json& graph) { input(graph, "105", "height", 63); }),
             "node '105': input 'height' must be a side of 64..1024 pixels"},
        Case{"a side a node computes",
             changed([](nlohmann::json& graph) { input(graph, "105", "height", nlohmann::json::array({"148", 1})); }),
             "node '105': input 'height' must be a side of 64..1024 pixels"},
        Case{"a batch of two", changed([](nlohmann::json& graph) { input(graph, "105", "batch_size", 2); }),
             "node '105': input 'batch_size' must be 1: one picture a job"},
        Case{"a negative seed", changed([](nlohmann::json& graph) { input(graph, "133", "seed", -1); }),
             "node '133': input 'seed' must be a whole seed of 0 or more"},
        Case{"a fractional seed", changed([](nlohmann::json& graph) { input(graph, "133", "seed", 1.5); }),
             "node '133': input 'seed' must be a whole seed of 0 or more"},
        Case{"a seed written as text", changed([](nlohmann::json& graph) { input(graph, "133", "seed", "7"); }),
             "node '133': input 'seed' must be a whole seed of 0 or more"},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        auto workflow = build_workflow(entry.graph, fill());
        REQUIRE_FALSE(workflow);
        CHECK(workflow.error() == entry.reason);
    }

    /* The edges of the bounds are inside them: the ceiling itself, the floor, and the largest seed there is. */
    auto edges = changed([](nlohmann::json& graph) {
        input(graph, "105", "width", 64);
        input(graph, "105", "height", 1024);
        input(graph, "133", "seed", 18446744073709551615U);
    });
    auto workflow = build_workflow(edges, fill());
    REQUIRE(workflow);
    CHECK(workflow->graph.at("133").at("inputs").at("seed") == 18446744073709551615U);
}

TEST_CASE("comfy: a link must name a node of the template and a small output slot", "[comfy]") {
    struct Case {
        const char* what;
        nlohmann::json model;
        std::string_view reason;
    };
    const std::array cases{
        Case{"a node the template does not hold", nlohmann::json::array({"999", 0}),
             "node '133' links an input to a node the template does not hold"},
        Case{"a slot no node has", nlohmann::json::array({"126", 99}),
             "node '133': input 'model' must be a link to another node"},
        Case{"a bare node id", nlohmann::json("126"), "node '133': input 'model' must be a link to another node"},
        Case{"a link of three", nlohmann::json::array({"126", 0, 0}),
             "node '133': input 'model' must be a link to another node"},
    };
    for (const auto& entry : cases) {
        INFO(entry.what);
        auto graph = changed([&](nlohmann::json& doc) { input(doc, "133", "model", entry.model); });
        auto workflow = build_workflow(graph, fill());
        REQUIRE_FALSE(workflow);
        CHECK(workflow.error() == entry.reason);
    }
}

TEST_CASE("comfy: exactly one SaveImage names the node the picture is read from", "[comfy]") {
    auto two = changed([](nlohmann::json& graph) {
        put(graph, "10",
            {{"class_type", "SaveImage"},
             {"inputs", {{"filename_prefix", "smlq_sfw_copy"}, {"images", nlohmann::json::array({"104", 0})}}}});
    });
    auto refused = build_workflow(two, fill());
    REQUIRE_FALSE(refused);
    CHECK(refused.error() == "the template must carry exactly one SaveImage node");

    auto none = changed([](nlohmann::json& graph) {
        put(graph, "9",
            {{"class_type", "VAEDecode"},
             {"inputs", {{"samples", nlohmann::json::array({"133", 0})}, {"vae", nlohmann::json::array({"102", 0})}}}});
    });
    refused = build_workflow(none, fill());
    REQUIRE_FALSE(refused);
    CHECK(refused.error() == "the template must carry exactly one SaveImage node");
}

/* A file the saver would write elsewhere than the output directory, a model file that is not a name under its
   folder, and a number the server would read where text belongs: each refused before submission. */
TEST_CASE("comfy: a saver prefix and a model name are plain names", "[comfy]") {
    for (const char* prefix : {"sub/img", "../img", "a.b", "", "my photos", "img "}) {
        INFO(prefix);
        auto graph = changed([&](nlohmann::json& value) { input(value, "9", "filename_prefix", prefix); });
        auto workflow = build_workflow(graph, fill());
        REQUIRE_FALSE(workflow);
        CHECK(workflow.error() == "node '9': input 'filename_prefix' must be a plain name of at most 64 characters");
    }
    auto prefixed = changed([](nlohmann::json& value) { input(value, "9", "filename_prefix", "Samantha_01-x"); });
    REQUIRE(build_workflow(prefixed, fill()));

    for (const char* model : {"../flux.safetensors", "/models/flux.safetensors", "a\nb.safetensors", ""}) {
        INFO(model);
        auto graph = changed([&](nlohmann::json& value) { input(value, "126", "unet_name", model); });
        auto workflow = build_workflow(graph, fill());
        REQUIRE_FALSE(workflow);
        CHECK(workflow.error() ==
              "node '126': input 'unet_name' must be a model file name: no separator, no control byte");
    }

    auto typed = changed([](nlohmann::json& value) { input(value, "133", "steps", nlohmann::json::array()); });
    auto workflow = build_workflow(typed, fill());
    REQUIRE_FALSE(workflow);
    CHECK(workflow.error() == "node '133': input 'steps' must be a number, a text or a flag");
}

TEST_CASE("comfy: a placeholder nobody fills is refused, and a template must take a prompt", "[comfy]") {
    auto unknown = changed([](nlohmann::json& value) { input(value, "107", "text", "{{prompt}} {{width}}"); });
    auto workflow = build_workflow(unknown, fill());
    REQUIRE_FALSE(workflow);
    CHECK(workflow.error() == "node '107' input 'text' holds a placeholder this client does not fill");

    /* A template whose text is fixed ignores what was asked for: the picture would not be the request's. */
    auto fixed = changed([](nlohmann::json& value) { input(value, "107", "text", "a fixed picture"); });
    workflow = build_workflow(fixed, fill());
    REQUIRE_FALSE(workflow);
    CHECK(workflow.error() == "the template takes no prompt: no input holds the prompt placeholder");
}

/* Pins docs/LLM.md § Drawing: the image generator, "at most 2,000 code points" for a prompt; a bound on a prompt is
   a bound on what it says, so two bytes of one character count once. */
TEST_CASE("comfy: a prompt is bounded in code points, not bytes", "[comfy]") {
    const auto attempt = [](const std::string& prompt) {
        PromptFill mine;
        mine.prompt = prompt;
        mine.negative_prompt = {};
        mine.seed = 1;
        return build_workflow(kTemplate, mine);
    };
    REQUIRE(attempt(std::string(kMaxPromptChars, 'x')));
    const auto over = attempt(std::string(kMaxPromptChars + 1, 'x'));
    REQUIRE_FALSE(over);
    CHECK(over.error() == "node '107': input 'text' is over the 2000-character bound");

    /* ж is two bytes and one character. */
    std::string wide;
    for (std::size_t i = 0; i < kMaxPromptChars / 2; ++i)
        wide.append("\xD0\xB6");
    REQUIRE(count_code_points(wide) == kMaxPromptChars / 2);
    REQUIRE(count_code_points(wide + wide) == kMaxPromptChars);
    REQUIRE(count_code_points(wide + wide + "x") == kMaxPromptChars + 1);
    REQUIRE(attempt(wide + wide));
    REQUIRE_FALSE(attempt(wide + wide + "x"));
}

TEST_CASE("comfy: a template that is not a graph is refused", "[comfy]") {
    for (const char* text : {"", "{", "[]", "\"", "null"}) {
        INFO(text);
        auto workflow = build_workflow(text, fill());
        REQUIRE_FALSE(workflow);
        CHECK(workflow.error() == "the template is not a JSON object");
    }
    auto empty = build_workflow("{}", fill());
    REQUIRE_FALSE(empty);
    CHECK(empty.error() == "the template has no nodes");

    auto many = nlohmann::json::parse(kTemplate);
    for (std::size_t i = 0; i < kMaxNodes; ++i) {
        put(many, fmt::format("n{}", i), {{"class_type", "VAELoader"}, {"inputs", {{"vae_name", "ae.safetensors"}}}});
    }
    auto too_many = build_workflow(many.dump(), fill());
    REQUIRE_FALSE(too_many);
    CHECK(too_many.error() == "the template has more than 64 nodes");
}

TEST_CASE("comfy: a template is named by a plain name", "[comfy]") {
    for (const char* name : {"", "portrait_v1.json", "../portrait", "sub/portrait", "my portrait", "a\tb",
                             "0123456789012345678901234567890123456789012345678901234567890123456789"}) {
        INFO(name);
        auto checked = check_template_name(name);
        REQUIRE_FALSE(checked);
        CHECK(checked.error() == "a template is named by a plain name of at most 64 characters");
    }
    for (const char* name : {"portrait_v1", "A", "0", "flux2-klein_v2",
                             "0123456789012345678901234567890123456789012345678901234567890123"}) {
        INFO(name);
        REQUIRE(check_template_name(name));
    }
}

} // namespace aw::smlq_sfw::infra::comfy
