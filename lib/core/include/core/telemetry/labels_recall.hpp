/** @file labels_recall.hpp The bounded recall label vocabularies — embedding, recall gate, query rewrite and rerank
    outcomes — split from labels.hpp for its 500-line ceiling */

#ifndef CORE_TELEMETRY_LABELS_RECALL_HPP
#define CORE_TELEMETRY_LABELS_RECALL_HPP

#include "core/error.hpp"

#include <cstdint>

namespace aw::smlq_sfw::core {

/* The outcome of one `ILLMClient::embed` call. `dimension_mismatch` is named apart from `error` because it is the
   one failure an operator fixes in config, and the counter is how it is noticed at all. */
enum class EmbeddingStatus : std::uint8_t { ok, error, dimension_mismatch };
/* One burst's recall gate, for `recall_gate_total`: `searched` = its last message carried at least
   `kMinInformationalLetters` letters or digits and recall was allowed, `skipped` = it carried fewer. No text or chat
   id becomes a label. */
enum class RecallGateStatus : std::uint8_t { searched, skipped };
/* One recall query's rewrite decision, for `query_rewrite_total`: `ok` = a standalone query was accepted, `fallback` =
   the rewrite failed or its answer was refused and the raw query is embedded, `skipped` = no rewrite ran because the
   gate skipped, the burst's last message was over `kRewriteMaxWords` words or there was no burst. The query, the
   rewrite and the answer never become a label. */
enum class QueryRewriteStatus : std::uint8_t { ok, fallback, skipped };
/* One recall rerank stage, for `rerank_requests_total`: `ok` = the candidates were reranked and reordered,
   `disabled` = no call ran (the endpoint is unset or there are fewer than two candidates), `error` = the call failed
   or its answer was refused and the cosine order stands. The query, the candidates and the scores never become a
   label. */
enum class RerankStatus : std::uint8_t { ok, disabled, error };

/* The one mapping both embedding callers report with: the client's code to the metric's bounded label. */
[[nodiscard]] constexpr EmbeddingStatus embedding_status(ErrorCode code) noexcept {
    return code == ErrorCode::embedding_dimension_mismatch ? EmbeddingStatus::dimension_mismatch
                                                           : EmbeddingStatus::error;
}

} // namespace aw::smlq_sfw::core

#endif // CORE_TELEMETRY_LABELS_RECALL_HPP
