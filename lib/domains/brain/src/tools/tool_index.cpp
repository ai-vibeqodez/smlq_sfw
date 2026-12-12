/** @file tool_index.cpp The lazy build, the one query embedding and the cosine ranking a lookup answers with */

#include "tool_index.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {

namespace {

/* What one tool is embedded as: the name it is called by, the description that says when to call it, and the
   catalog's own context tags. The model never reads the tags; the embedder is the only reader. */
std::string indexed_text(const core::ToolSpec& spec) {
    std::string text = spec.name;
    text += ": ";
    text += spec.description;
    if (!spec.search_text.empty()) {
        text += ' ';
        text += spec.search_text;
    }
    return text;
}

/* Cosine similarity, or nothing for a pair that cannot be compared: a non-finite component or a zero-norm vector has
   no direction, and a NaN score cannot be ranked. The same rule the store's semantic search keeps. */
std::optional<double> cosine(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size() || a.empty()) return std::nullopt;
    double dot = 0.0;
    double norm_a = 0.0;
    double norm_b = 0.0;
    for (std::size_t index = 0; index < a.size(); ++index) {
        const auto left = static_cast<double>(a.at(index));
        const auto right = static_cast<double>(b.at(index));
        if (!std::isfinite(left) || !std::isfinite(right)) return std::nullopt;
        dot += left * right;
        norm_a += left * left;
        norm_b += right * right;
    }
    if (norm_a == 0.0 || norm_b == 0.0) return std::nullopt;
    return dot / (std::sqrt(norm_a) * std::sqrt(norm_b));
}

} // namespace

ToolIndex::ToolIndex(std::shared_ptr<core::llm::ILLMClient> llm)
    : llm_(std::move(llm)) {}

aw::tpl::threading::tasks::Task<std::expected<std::vector<std::string>, core::Error>>
ToolIndex::find(core::ToolCatalog catalog, core::TraceId trace_id, std::string query, std::size_t top_k) {
    if (version_ != catalog.version) {
        auto built = co_await build(std::move(catalog), trace_id);
        if (!built) co_return std::unexpected(std::move(built.error()));
    }
    /* Nothing to rank: the query is not worth an embedding when the catalog is empty. */
    if (entries_.empty()) co_return std::vector<std::string>{};

    auto vector = co_await embed(std::move(query), trace_id);
    if (!vector) co_return std::unexpected(std::move(vector.error()));

    /* The index and the score, sorted best first: a stable sort keeps catalog order where two tools tie. */
    std::vector<std::pair<std::size_t, double>> scored;
    scored.reserve(entries_.size());
    for (std::size_t index = 0; index < entries_.size(); ++index) {
        if (const auto score = cosine(*vector, entries_.at(index).vector)) scored.emplace_back(index, *score);
    }
    std::ranges::stable_sort(scored, std::ranges::greater{}, &std::pair<std::size_t, double>::second);

    std::vector<std::string> found;
    found.reserve(std::min(top_k, scored.size()));
    for (const auto& hit : scored) {
        if (found.size() == top_k) break;
        found.push_back(entries_.at(hit.first).name);
    }
    co_return found;
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> ToolIndex::build(core::ToolCatalog catalog,
                                                                                   core::TraceId trace_id) {
    entries_.clear();
    version_.reset();
    std::vector<Entry> entries;
    entries.reserve(catalog.specs.size());
    for (const auto& spec : catalog.specs) {
        auto vector = co_await embed(indexed_text(spec), trace_id);
        if (!vector) co_return std::unexpected(std::move(vector.error()));
        entries.push_back(Entry{spec.name, std::move(*vector)});
    }
    entries_ = std::move(entries);
    version_ = catalog.version;
    co_return std::expected<void, core::Error>{};
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
ToolIndex::embed(std::string text, core::TraceId trace_id) const {
    auto answer = co_await llm_->embed(core::llm::EmbeddingRequest{std::move(trace_id), std::move(text)});
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    co_return std::move(answer->vector);
}

} // namespace aw::smlq_sfw::brain
