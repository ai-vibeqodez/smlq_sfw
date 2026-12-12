/** @file request_tracker.cpp The request table: register before send, take before apply, bounded. */

#include "requests/request_tracker.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

RequestTracker::Registration RequestTracker::register_request(RequestKind kind, core::TraceId trace_id,
                                                              core::ChatId chat_id, std::uint64_t slot,
                                                              std::uint64_t photo_bytes) {
    std::scoped_lock lock(mutex_);
    Registration registration{next_id_++, 0};
    if (requests_.size() >= kMaxPendingRequests) {
        registration.forgotten_id = requests_.begin()->first;
        requests_.erase(requests_.begin());
    }
    requests_.emplace(registration.id, PendingRequest{kind, std::move(trace_id), chat_id, slot, photo_bytes});
    return registration;
}

std::optional<PendingRequest> RequestTracker::take(std::uint64_t req_id) {
    std::scoped_lock lock(mutex_);
    const auto it = requests_.find(req_id);
    if (it == requests_.end()) return std::nullopt;
    auto request = it->second;
    requests_.erase(it);
    return request;
}

std::size_t RequestTracker::count(RequestKind kind) const {
    std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(
        std::ranges::count_if(requests_, [kind](const auto& entry) { return entry.second.kind == kind; }));
}

} // namespace aw::smlq_sfw::channel_tg
