/** @file turn_pipeline_recall.cpp The recall query — its raw text and a short follow-up's bounded rewrite — and
    expanding the semantic search's hits into the dialogue windows the prompt reads */

#include "brain/turn_pipeline.hpp"

#include "prompt/excerpt_frames.hpp"
#include "prompt/request_prefix.hpp"

#include "telemetry/logger.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {

namespace {

/* A recall hit is read with the two turns before and after it: enough to restore the question and the answer it
   led to without turning every hit into the whole conversation. These are pinned by docs/MEMORY.md § Recall. */
constexpr std::size_t kRecallWindowBefore = 2;
constexpr std::size_t kRecallWindowAfter = 2;

/* The last turns before the current one, including it: how many the query embedding covers. Three is enough for a
   follow-up question to carry what it follows, and short enough that the embedding stays one short request. */
constexpr std::size_t kRecallQueryMessages = 3;

/* A follow-up of at most six words is worth the one extra call that makes it a standalone query; a longer message
   already names what it asks. Pinned, not a setting. */
constexpr std::size_t kRewriteMaxWords = 6;
constexpr std::size_t kMaxRewriteChars = 300;
constexpr std::chrono::milliseconds kRewriteTimeout{5'000};

/* What the model is told to write: the last line of the conversation as a standalone search query, naming what the
   pronouns point to. Answer with the query only — no explanation, no second line. */
constexpr std::string_view kQueryRewriteInstruction =
    "Перепиши последнюю строку как самостоятельный поисковый запрос: назови то, на что указывают местоимения. "
    "Ответь только запросом, без пояснений.";

bool is_space(char byte) {
    return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r' || byte == '\f' || byte == '\v';
}

std::string_view trimmed(std::string_view text) {
    while (!text.empty() && is_space(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && is_space(text.back()))
        text.remove_suffix(1);
    return text;
}

std::size_t word_count(std::string_view text) {
    std::size_t count = 0;
    bool in_word = false;
    for (const char byte : text) {
        if (is_space(byte)) {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            ++count;
        }
    }
    return count;
}

/* Code points as the reply's own caps count them: every byte that does not continue a UTF-8 sequence starts one. */
std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char byte) { return (static_cast<unsigned char>(byte) & 0xC0) != 0x80; }));
}

struct QuotePair {
    std::string_view open;
    std::string_view close;
};

constexpr std::array<QuotePair, 4> kSurroundingQuotes{{
    {"\"", "\""},
    {"'", "'"},
    {"«", "»"},
    {"“", "”"},
}};

void strip_surrounding_quotes(std::string& text) {
    for (const auto& pair : kSurroundingQuotes) {
        if (text.size() >= pair.open.size() + pair.close.size() && text.starts_with(pair.open) &&
            text.ends_with(pair.close)) {
            text = text.substr(pair.open.size(), text.size() - pair.open.size() - pair.close.size());
            return;
        }
    }
}

/* The answer as a query, or the one reason it is refused: empty, a second non-empty line, or over 300 code points.
   The first non-empty line is trimmed and a surrounding quote pair stripped before the bounds are checked. */
std::expected<std::string, std::string_view> parse_rewrite_answer(std::string_view answer) {
    std::string chosen;
    bool have = false;
    std::size_t start = 0;
    while (true) {
        const auto end = answer.find('\n', start);
        const auto line =
            trimmed(answer.substr(start, end == std::string_view::npos ? answer.size() - start : end - start));
        if (!line.empty()) {
            if (have) return std::unexpected(std::string_view{"the answer has more than one non-empty line"});
            chosen.assign(line);
            have = true;
        }
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    if (!have) return std::unexpected(std::string_view{"the answer is empty"});
    strip_surrounding_quotes(chosen);
    chosen.assign(trimmed(chosen));
    if (chosen.empty()) return std::unexpected(std::string_view{"the answer is empty"});
    if (code_points(chosen) > kMaxRewriteChars) {
        return std::unexpected(std::string_view{"the answer is over 300 code points"});
    }
    return chosen;
}

} // namespace

std::string TurnPipeline::recall_query_text(const std::vector<core::MemoryMessage>& history,
                                            const std::vector<core::channel::IncomingMessage>& current) {
    struct Entry {
        core::Timestamp at;
        core::MessageId id;
        std::string_view text;
    };
    std::vector<Entry> entries;
    entries.reserve(history.size() + current.size());
    for (const auto& message : history)
        entries.push_back({message.created_at, message.message_id, message.text});
    for (const auto& message : current)
        entries.push_back({message.received_at, message.message_id, message.text});
    std::ranges::sort(entries, [](const Entry& left, const Entry& right) {
        if (left.at != right.at) return left.at < right.at;
        return left.id < right.id;
    });
    /* Newest first while picking, so the burst is what the query is about; the join puts them back in order. */
    std::vector<const Entry*> picked;
    std::vector<core::MessageId> seen;
    for (auto entry = entries.rbegin(); entry != entries.rend() && picked.size() < kRecallQueryMessages; ++entry) {
        if (entry->text.empty() || std::ranges::find(seen, entry->id) != seen.end()) continue;
        seen.push_back(entry->id);
        picked.push_back(&*entry);
    }
    std::string query;
    for (const auto* entry : picked | std::views::reverse) {
        if (!query.empty()) query += '\n';
        query += entry->text;
    }
    return query;
}

aw::tpl::threading::tasks::Task<std::optional<std::string>>
TurnPipeline::rewrite_recall_query(core::TraceId trace, core::ChatId chat_id, std::string_view query, bool has_burst,
                                   std::string_view last_message, std::string_view persona,
                                   aw::tpl::threading::CancellationToken cancel) {
    if (!has_burst || word_count(last_message) > kRewriteMaxWords) {
        telemetry_->query_rewrite(core::QueryRewriteStatus::skipped);
        co_return std::nullopt;
    }
    core::llm::GenerateRequest request;
    request.trace_id = trace;
    request.step_kind = core::TurnStepKind::query_rewrite;
    request.bound = core::llm::GenerateBound{kRewriteTimeout, 0};
    request.messages = detail::prefixed_side_call(persona, kQueryRewriteInstruction);
    request.messages.push_back({.role = "user", .content = std::string{query}, .tool_calls = {}, .tool_call_id = {}});
    auto answer = co_await llm_->generate(std::move(request), cancel);
    if (!answer) {
        tel::Warn("brain: query rewrite failed trace={} chat={} code={} — using the raw query", trace, chat_id,
                  answer.error().code_name());
        telemetry_->query_rewrite(core::QueryRewriteStatus::fallback);
        co_return std::nullopt;
    }
    auto rewritten = parse_rewrite_answer(answer->reply);
    if (!rewritten) {
        tel::Warn("brain: query rewrite rejected trace={} chat={} reason={} — using the raw query", trace, chat_id,
                  rewritten.error());
        telemetry_->query_rewrite(core::QueryRewriteStatus::fallback);
        co_return std::nullopt;
    }
    telemetry_->query_rewrite(core::QueryRewriteStatus::ok);
    co_return std::move(*rewritten);
}

aw::tpl::threading::tasks::Task<std::vector<core::SearchHit>>
TurnPipeline::rerank_recall(core::TraceId trace, core::ChatId chat_id, std::string_view query,
                            std::vector<core::SearchHit> hits) {
    /* One candidate is already the answer, and no endpoint is a stage that did no work: neither asks a server. The
       disabled series says why cosine order stands — the switch is off or there was nothing to order. */
    if (!rerank_enabled_ || hits.size() < 2) {
        telemetry_->rerank_request(core::RerankStatus::disabled);
        co_return hits;
    }
    const auto count = std::min(hits.size(), kRerankCandidates);
    std::vector<std::string> texts;
    texts.reserve(count);
    for (std::size_t index = 0; index < count; ++index)
        texts.push_back(hits.at(index).message.text);
    const auto started = now();
    auto scores = co_await llm_->rerank(
        core::llm::RerankRequest{.trace_id = trace, .query = std::string{query}, .texts = std::move(texts)});
    telemetry_->observe_rerank_latency(now() - started);
    if (!scores) {
        tel::Warn("brain: recall rerank failed trace={} chat={} code={} — keeping cosine order", trace, chat_id,
                  scores.error().code_name());
        telemetry_->rerank_request(core::RerankStatus::error);
        co_return hits;
    }
    if (scores->size() != count) {
        tel::Warn("brain: recall rerank failed trace={} chat={} code={} — keeping cosine order", trace, chat_id,
                  core::Error{core::ErrorCode::llm_invalid_response, ""}.code_name());
        telemetry_->rerank_request(core::RerankStatus::error);
        co_return hits;
    }
    /* `scores` is aligned to the cosine order. The server's own ordering is not used: ties stay in the caller's
       cosine and message order, so the rerank reorders only what it actually scored. */
    std::vector<std::size_t> order;
    order.reserve(count);
    for (std::size_t index = 0; index < count; ++index)
        order.push_back(index);
    std::ranges::sort(order, [&](std::size_t left, std::size_t right) {
        if (scores->at(left) != scores->at(right)) return scores->at(left) > scores->at(right);
        if (hits.at(left).score != hits.at(right).score) return hits.at(left).score > hits.at(right).score;
        if (hits.at(left).message.message_id != hits.at(right).message.message_id)
            return hits.at(left).message.message_id < hits.at(right).message.message_id;
        return left < right;
    });
    std::vector<core::SearchHit> ordered;
    ordered.reserve(hits.size());
    for (const auto index : order) {
        auto hit = std::move(hits.at(index));
        hit.score = scores->at(index);
        ordered.push_back(std::move(hit));
    }
    /* Any candidate beyond the reranked window is not part of the final eight: it follows the scored ones, in the
       cosine order the store returned it in. */
    for (std::size_t index = count; index < hits.size(); ++index)
        ordered.push_back(std::move(hits.at(index)));
    telemetry_->rerank_request(core::RerankStatus::ok);
    co_return ordered;
}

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
