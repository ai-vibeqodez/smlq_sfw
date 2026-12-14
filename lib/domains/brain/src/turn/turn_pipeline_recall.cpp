/** @file turn_pipeline_recall.cpp Expanding the semantic search's hits into the dialogue windows the prompt reads */

#include "brain/turn_pipeline.hpp"

#include "prompt/excerpt_frames.hpp"

#include "telemetry/logger.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {

namespace {

/* A recall hit is read with the two turns before and after it: enough to restore the question and the answer it
   led to without turning every hit into the whole conversation. These are pinned by docs/MEMORY.md § Recall. */
constexpr std::size_t kRecallWindowBefore = 2;
constexpr std::size_t kRecallWindowAfter = 2;

} // namespace

aw::tpl::threading::tasks::Task<std::vector<PromptExcerpt>>
TurnPipeline::expand_recall(core::TraceId trace, core::ChatId chat_id, std::vector<core::SearchHit> hits) {
    std::vector<PromptExcerpt> excerpts;
    std::size_t expansions = 0;
    for (const auto& hit : hits) {
        if (expansions == core::kSearchHits) break;
        ++expansions;
        auto window = co_await memory_->context_around(trace, chat_id, hit.message.message_id, kRecallWindowBefore,
                                                       kRecallWindowAfter);
        if (!window) {
            tel::Warn("brain: recall window failed trace={} chat={} message={} code={} — keeping the hit", trace,
                      chat_id, hit.message.message_id, window.error().code_name());
            excerpts.push_back(PromptExcerpt{.score = hit.score, .messages = {hit.message}});
        } else if (!window->empty()) {
            excerpts.push_back(PromptExcerpt{.score = hit.score, .messages = std::move(*window)});
        }
    }
    co_return detail::merge_excerpt_frames(std::move(excerpts));
}

} // namespace aw::smlq_sfw::brain
