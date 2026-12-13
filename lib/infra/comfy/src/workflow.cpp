/** @file workflow.cpp The allowlist of nodes and inputs, the three placeholders and the checks a filled graph passes:
    a class and an input by name, a link to a node the template holds, a side, a batch, a seed and a prompt in bounds */

#include "workflow.hpp"

#include "comfy/comfy_client.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::comfy {

namespace {

/* What a template may write for one input. A `link` must be a link; the rest are literals, each checked for what it
   could cost: text and a seed reach the renderer, a side and a batch the card, a prefix a file name on the server's
   disk. ComfyUI validates every literal against its node's own schema again at submission — this table is what a
   template cannot be talked into asking for at all. */
enum class InputKind : std::uint8_t { link, text, seed, side, batch, prefix, model_name, literal };

struct InputRule {
    std::string_view name;
    InputKind kind;
};

/* The core text-to-image stack, by family: a checkpoint or separate UNet, CLIP and VAE loaders, an optional LoRA, the
   conditioning nodes (a text encode, Flux's guidance and its zeroed negative, a sampler shift), an empty latent, the
   sampler, the decoder and the one saver. Nothing that reads a file of its own (`LoadImage`), changes a picture's
   size (any scaler), saves elsewhere (`PreviewImage`) or comes from a custom package: those are the nodes whose
   inputs this table could not vouch for. */
constexpr std::array kCheckpointLoaderSimple{InputRule{"ckpt_name", InputKind::model_name}};
constexpr std::array kUnetLoader{InputRule{"unet_name", InputKind::model_name},
                                 InputRule{"weight_dtype", InputKind::literal}};
constexpr std::array kClipLoader{InputRule{"clip_name", InputKind::model_name}, InputRule{"type", InputKind::literal},
                                 InputRule{"device", InputKind::literal}};
constexpr std::array kDualClipLoader{InputRule{"clip_name1", InputKind::model_name},
                                     InputRule{"clip_name2", InputKind::model_name},
                                     InputRule{"type", InputKind::literal}, InputRule{"device", InputKind::literal}};
constexpr std::array kVaeLoader{InputRule{"vae_name", InputKind::model_name}};
constexpr std::array kLoraLoader{InputRule{"model", InputKind::link}, InputRule{"clip", InputKind::link},
                                 InputRule{"lora_name", InputKind::model_name},
                                 InputRule{"strength_model", InputKind::literal},
                                 InputRule{"strength_clip", InputKind::literal}};
constexpr std::array kModelSamplingAuraFlow{InputRule{"model", InputKind::link}, InputRule{"shift", InputKind::literal},
                                            InputRule{"sampling", InputKind::literal}};
constexpr std::array kFluxGuidance{InputRule{"conditioning", InputKind::link},
                                   InputRule{"guidance", InputKind::literal}};
constexpr std::array kConditioningZeroOut{InputRule{"conditioning", InputKind::link}};
constexpr std::array kClipTextEncode{InputRule{"text", InputKind::text}, InputRule{"clip", InputKind::link}};
constexpr std::array kClipTextEncodeFlux{InputRule{"clip_l", InputKind::text}, InputRule{"t5xxl", InputKind::text},
                                         InputRule{"guidance", InputKind::literal}, InputRule{"clip", InputKind::link}};
constexpr std::array kEmptyLatent{InputRule{"width", InputKind::side}, InputRule{"height", InputKind::side},
                                  InputRule{"batch_size", InputKind::batch}};
constexpr std::array kSampler{InputRule{"seed", InputKind::seed},         InputRule{"steps", InputKind::literal},
                              InputRule{"cfg", InputKind::literal},       InputRule{"sampler_name", InputKind::literal},
                              InputRule{"scheduler", InputKind::literal}, InputRule{"denoise", InputKind::literal},
                              InputRule{"model", InputKind::link},        InputRule{"positive", InputKind::link},
                              InputRule{"negative", InputKind::link},     InputRule{"latent_image", InputKind::link}};
constexpr std::array kVaeDecode{InputRule{"samples", InputKind::link}, InputRule{"vae", InputKind::link}};
constexpr std::array kSaveImage{InputRule{"filename_prefix", InputKind::prefix}, InputRule{"images", InputKind::link}};

struct NodeRule {
    std::string_view node_class;
    std::span<const InputRule> inputs;
};

constexpr std::array kNodes{
    NodeRule{"CheckpointLoaderSimple", kCheckpointLoaderSimple},
    NodeRule{"UNETLoader", kUnetLoader},
    NodeRule{"CLIPLoader", kClipLoader},
    NodeRule{"DualCLIPLoader", kDualClipLoader},
    NodeRule{"VAELoader", kVaeLoader},
    NodeRule{"LoraLoader", kLoraLoader},
    NodeRule{"ModelSamplingAuraFlow", kModelSamplingAuraFlow},
    NodeRule{"FluxGuidance", kFluxGuidance},
    NodeRule{"ConditioningZeroOut", kConditioningZeroOut},
    NodeRule{"CLIPTextEncode", kClipTextEncode},
    NodeRule{"CLIPTextEncodeFlux", kClipTextEncodeFlux},
    NodeRule{"EmptyLatentImage", kEmptyLatent},
    NodeRule{"EmptyFlux2LatentImage", kEmptyLatent},
    NodeRule{"KSampler", kSampler},
    NodeRule{"VAEDecode", kVaeDecode},
    NodeRule{"SaveImage", kSaveImage},
};

constexpr std::size_t kMaxNodeIdChars = 32;
constexpr std::size_t kMaxModelNameChars = 256;
constexpr std::size_t kMaxPrefixChars = 64;
/* A node's output slot a link names; none of the admitted nodes has more than a handful. */
constexpr std::uint64_t kMaxLinkIndex = 63;
constexpr std::string_view kSaverClass = "SaveImage";

[[nodiscard]] const NodeRule* find_node(std::string_view node_class) {
    /* A loop and not `ranges::find`: over a `std::array` its result is a class iterator under MSVC and a raw pointer
       under libc++, so no one `auto` spelling builds on Windows and satisfies the lint on Linux. */
    for (const auto& rule : kNodes) {
        if (rule.node_class == node_class) return &rule;
    }
    return nullptr;
}

[[nodiscard]] const InputRule* find_input(std::span<const InputRule> inputs, std::string_view name) {
    const auto found = std::ranges::find(inputs, name, &InputRule::name);
    return found == inputs.end() ? nullptr : &*found;
}

/* A node id of the API format: what a link names it by, and what an error line repeats. */
[[nodiscard]] bool is_node_id(std::string_view id) {
    return !id.empty() && id.size() <= kMaxNodeIdChars && std::ranges::all_of(id, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || c == '_' || c == '.' || c == '-';
    });
}

/* A model file name as ComfyUI's own lists spell one: no separator, so it cannot leave its folder, and no control
   byte, so it cannot forge a line of the server's log. Whether the file exists is the server's check. */
[[nodiscard]] bool is_model_name(std::string_view name) {
    return !name.empty() && name.size() <= kMaxModelNameChars && std::ranges::none_of(name, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::iscntrl(byte) != 0 || c == '/' || c == '\\';
    });
}

/* What SaveImage writes before the counter: a plain name, because the prefix is a path fragment on the server's
   disk — a slash would make a subfolder, a dot or an empty segment would climb out of the output directory. */
[[nodiscard]] bool is_prefix(std::string_view prefix) {
    return !prefix.empty() && prefix.size() <= kMaxPrefixChars && std::ranges::all_of(prefix, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || c == '_' || c == '-';
    });
}

/* The literal's own check, by the table's kind; empty when it passes. Names the input and the rule, never the value. */
[[nodiscard]] std::string check_literal(const InputRule& field, const nlohmann::json& value) {
    switch (field.kind) {
    case InputKind::link:
        if (!value.is_array() || value.size() != 2 || !value.at(0).is_string() || !value.at(1).is_number_unsigned() ||
            value.at(1).get<std::uint64_t>() > kMaxLinkIndex) {
            return fmt::format("input '{}' must be a link to another node", field.name);
        }
        return {};
    case InputKind::text:
        if (!value.is_string()) return fmt::format("input '{}' must be text", field.name);
        if (count_code_points(value.get<std::string>()) > kMaxPromptChars) {
            return fmt::format("input '{}' is over the {}-character bound", field.name, kMaxPromptChars);
        }
        return {};
    case InputKind::seed:
        if (!value.is_number_unsigned()) return fmt::format("input '{}' must be a whole seed of 0 or more", field.name);
        return {};
    case InputKind::side: {
        const auto side = value.is_number_unsigned() ? value.get<std::uint64_t>() : 0U;
        if (side < kMinImageSide || side > kMaxImageSide) {
            return fmt::format("input '{}' must be a side of {}..{} pixels", field.name, kMinImageSide, kMaxImageSide);
        }
        return {};
    }
    case InputKind::batch:
        if (!value.is_number_unsigned() || value.get<std::uint64_t>() != 1) {
            return fmt::format("input '{}' must be 1: one picture a job", field.name);
        }
        return {};
    case InputKind::prefix:
        if (!value.is_string() || !is_prefix(value.get<std::string>())) {
            return fmt::format("input '{}' must be a plain name of at most {} characters", field.name, kMaxPrefixChars);
        }
        return {};
    case InputKind::model_name:
        if (!value.is_string() || !is_model_name(value.get<std::string>())) {
            return fmt::format("input '{}' must be a model file name: no separator, no control byte", field.name);
        }
        return {};
    case InputKind::literal:
        if (!value.is_string() && !value.is_number() && !value.is_boolean()) {
            return fmt::format("input '{}' must be a number, a text or a flag", field.name);
        }
        return {};
    }
    return fmt::format("input '{}' is of a kind this client does not read", field.name);
}

/* Walks every input of every node that has them while the template is filled: a node that is not an object, or whose
   `inputs` is not one, is left for the walk below to refuse. */
template <typename Visitor>
void for_each_input(nlohmann::json& graph, Visitor visit) {
    for (auto node = graph.begin(); node != graph.end(); ++node) {
        if (!node->is_object()) continue;
        const auto inputs = node->find("inputs");
        if (inputs == node->end() || !inputs->is_object()) continue;
        for (auto input = inputs->begin(); input != inputs->end(); ++input) {
            visit(node.key(), input.key(), *input);
        }
    }
}

/* A template may hold the three placeholders and no other: one nobody fills would reach the renderer as text. */
[[nodiscard]] std::string unfilled_placeholder(nlohmann::json& graph) {
    std::string found;
    for_each_input(graph, [&](const std::string& node, const std::string& input, const nlohmann::json& value) {
        if (!found.empty() || !value.is_string()) return;
        const auto text = value.get<std::string>();
        if (text != kPromptPlaceholder && text != kNegativePlaceholder && text != kSeedPlaceholder &&
            text.contains("{{")) {
            found = fmt::format("node '{}' input '{}' holds a placeholder this client does not fill", node, input);
        }
    });
    return found;
}

/* Puts the request's three values where the placeholders are; answers whether the template took a prompt. */
bool fill(nlohmann::json& graph, const PromptFill& request) {
    bool takes_prompt = false;
    for_each_input(graph, [&](const std::string&, const std::string&, nlohmann::json& value) {
        if (!value.is_string()) return;
        const auto text = value.get<std::string>();
        if (text == kPromptPlaceholder) {
            value = request.prompt;
            takes_prompt = true;
        } else if (text == kNegativePlaceholder) {
            value = request.negative_prompt;
        } else if (text == kSeedPlaceholder) {
            value = request.seed;
        }
    });
    return takes_prompt;
}

/* The one pass that admits the graph: every node's class, key set and inputs by name, each literal by its kind, every
   link against the ids the template holds, and exactly one saver — whose id is what the job's picture is read from. */
[[nodiscard]] std::string validate_graph(const nlohmann::json& graph, std::string& saver) {
    if (graph.size() > kMaxNodes) return fmt::format("the template has more than {} nodes", kMaxNodes);
    std::size_t savers = 0;
    for (auto node = graph.begin(); node != graph.end(); ++node) {
        const auto& id = node.key();
        if (!is_node_id(id)) return "a node of the template has an id this client does not read";
        if (!node->is_object()) return fmt::format("node '{}' is not an object", id);
        const NodeRule* rule = nullptr;
        for (auto member = node->begin(); member != node->end(); ++member) {
            if (member.key() == "_meta") continue; /* the editor's title: dropped before submission */
            if (member.key() != "class_type" && member.key() != "inputs") {
                return fmt::format("node '{}' carries a key this client does not read", id);
            }
            if (member.key() == "class_type") {
                if (!member->is_string()) return fmt::format("node '{}' names no class", id);
                rule = find_node(member->get<std::string>());
                if (rule == nullptr) return fmt::format("node '{}' is of a class this client does not admit", id);
            }
        }
        if (rule == nullptr) return fmt::format("node '{}' names no class", id);
        const auto inputs = node->find("inputs");
        if (inputs == node->end() || !inputs->is_object()) {
            return fmt::format("node '{}' carries no inputs object", id);
        }
        for (auto input = inputs->begin(); input != inputs->end(); ++input) {
            const auto* field = find_input(rule->inputs, input.key());
            if (field == nullptr) return fmt::format("node '{}' carries an input this client does not read", id);
            if (auto error = check_literal(*field, *input); !error.empty())
                return fmt::format("node '{}': {}", id, error);
        }
        if (rule->node_class == kSaverClass) {
            ++savers;
            saver = id;
        }
    }
    /* Second walk, links only: an id is known once every node has been read. */
    for (auto node = graph.begin(); node != graph.end(); ++node) {
        const auto* rule = find_node(node->at("class_type").get<std::string>());
        const auto& inputs = node->at("inputs");
        for (auto input = inputs.begin(); input != inputs.end(); ++input) {
            if (find_input(rule->inputs, input.key())->kind != InputKind::link) continue;
            if (!graph.contains(input->at(0).get<std::string>())) {
                return fmt::format("node '{}' links an input to a node the template does not hold", node.key());
            }
        }
    }
    if (savers != 1) return fmt::format("the template must carry exactly one {} node", kSaverClass);
    return {};
}

} // namespace

std::size_t count_code_points(std::string_view text) noexcept {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; /* not a continuation byte */
    }));
}

std::expected<void, std::string> check_template_name(std::string_view name) {
    const bool plain = !name.empty() && name.size() <= kMaxPrefixChars && std::ranges::all_of(name, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || c == '_' || c == '-';
    });
    if (!plain) return std::unexpected("a template is named by a plain name of at most 64 characters");
    return {};
}

std::expected<Workflow, std::string> build_workflow(std::string_view template_json, const PromptFill& fill_value) {
    auto graph = nlohmann::json::parse(template_json, nullptr, /*allow_exceptions=*/false);
    if (graph.is_discarded() || !graph.is_object()) return std::unexpected("the template is not a JSON object");
    if (graph.empty()) return std::unexpected("the template has no nodes");
    if (auto error = unfilled_placeholder(graph); !error.empty()) return std::unexpected(std::move(error));
    if (!fill(graph, fill_value))
        return std::unexpected("the template takes no prompt: no input holds the prompt placeholder");
    std::string saver;
    if (auto error = validate_graph(graph, saver); !error.empty()) return std::unexpected(std::move(error));
    /* What is posted is the graph and nothing of the editor: a title is text this client has no rule for. */
    for (auto& node : graph)
        node.erase("_meta");
    return Workflow{std::move(graph), std::move(saver)};
}

} // namespace aw::smlq_sfw::infra::comfy
