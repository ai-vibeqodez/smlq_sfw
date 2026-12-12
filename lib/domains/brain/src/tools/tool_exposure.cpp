/** @file tool_exposure.cpp The exposure bound and the mode it selects: a catalog that fits is exposed whole, one over
    it is retrieved */

#include "tool_exposure.hpp"

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::brain {

namespace {

/* What one tool costs the payload, measured on the wire form
   `{"type":"function","function":{"name":…,"description":…,"parameters":…}}`: the frame's 70 characters, and every
   spec's own three values. The connecting commas and the array's brackets are the request's few, not a tool's. */
constexpr std::size_t kToolFrameChars = 70;

std::size_t tool_chars(const core::ToolSpec& spec) {
    return code_points(spec.name) + code_points(spec.description) + code_points(spec.parameters_json) + kToolFrameChars;
}

} // namespace

std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char byte) { return (static_cast<unsigned char>(byte) & 0xC0) != 0x80; }));
}

std::size_t payload_chars(const std::vector<core::ToolSpec>& specs) {
    std::size_t chars = 0;
    for (const auto& spec : specs)
        chars += tool_chars(spec);
    return chars;
}

ToolMode tool_mode(const core::ToolCatalog& catalog) {
    return catalog.specs.size() <= kMaxExposedTools && payload_chars(catalog.specs) <= kMaxExposedChars
               ? ToolMode::static_catalog
               : ToolMode::retrieval;
}

std::vector<core::ToolSpec> fit_exposure(std::vector<core::ToolSpec> ranked) {
    std::vector<core::ToolSpec> exposed;
    std::size_t chars = 0;
    for (auto& spec : ranked) {
        if (exposed.size() == kMaxExposedTools) break;
        const auto cost = tool_chars(spec);
        /* A single tool over the whole budget is not an exposure: it is dropped like the ones after it, so the model
           sees the tools that fit rather than a request the prompt cannot pay for. */
        if (chars + cost > kMaxExposedChars) break;
        chars += cost;
        exposed.push_back(std::move(spec));
    }
    return exposed;
}

} // namespace aw::smlq_sfw::brain
