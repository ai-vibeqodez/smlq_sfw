/** @file excerpt_frames.hpp Merging recalled dialogue frames: same-chat overlaps become one chronological unit */

#ifndef BRAIN_SRC_PROMPT_EXCERPT_FRAMES_HPP
#define BRAIN_SRC_PROMPT_EXCERPT_FRAMES_HPP

#include "brain/prompt_builder.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain::detail {

/* The store's order, `(created_at, message_id)`; the chat breaks a tie between frames that somehow meet there. */
[[nodiscard]] inline bool message_before(const core::MemoryMessage& left, const core::MemoryMessage& right) {
    if (left.created_at != right.created_at) return left.created_at < right.created_at;
    if (left.message_id != right.message_id) return left.message_id < right.message_id;
    return left.chat_id < right.chat_id;
}

[[nodiscard]] inline bool same_message(const core::MemoryMessage& left, const core::MemoryMessage& right) {
    return left.chat_id == right.chat_id && left.message_id == right.message_id;
}

/* Frames of one chat whose ordered spans meet or overlap; another chat is never merged in. */
[[nodiscard]] inline bool overlap(const PromptExcerpt& left, const PromptExcerpt& right) {
    if (left.messages.empty() || right.messages.empty()) return false;
    if (left.messages.front().chat_id != right.messages.front().chat_id) return false;
    return !message_before(left.messages.back(), right.messages.front());
}

/* The handler builds one frame per hit and the builder may still receive overlapping frames; both pass here. A
   frame's score is its best anchor's, because selecting a frame is selecting the hit it was expanded from. */
[[nodiscard]] inline std::vector<PromptExcerpt> merge_excerpt_frames(std::vector<PromptExcerpt> frames) {
    for (auto& frame : frames) {
        std::ranges::sort(frame.messages, message_before);
        frame.messages.erase(std::ranges::unique(frame.messages, same_message).begin(), frame.messages.end());
    }
    std::ranges::sort(frames, [](const PromptExcerpt& left, const PromptExcerpt& right) {
        if (left.messages.empty() || right.messages.empty()) return left.messages.empty() < right.messages.empty();
        if (left.messages.front().chat_id != right.messages.front().chat_id)
            return left.messages.front().chat_id < right.messages.front().chat_id;
        return message_before(left.messages.front(), right.messages.front());
    });
    std::vector<PromptExcerpt> merged;
    for (auto& frame : frames) {
        if (frame.messages.empty()) continue;
        if (!merged.empty() && overlap(merged.back(), frame)) {
            auto& into = merged.back();
            into.score = std::max(into.score, frame.score);
            into.messages.insert(into.messages.end(), std::make_move_iterator(frame.messages.begin()),
                                 std::make_move_iterator(frame.messages.end()));
            std::ranges::sort(into.messages, message_before);
            into.messages.erase(std::ranges::unique(into.messages, same_message).begin(), into.messages.end());
        } else {
            merged.push_back(std::move(frame));
        }
    }
    std::ranges::sort(merged, [](const PromptExcerpt& left, const PromptExcerpt& right) {
        return message_before(left.messages.front(), right.messages.front());
    });
    return merged;
}

} // namespace aw::smlq_sfw::brain::detail

#endif // BRAIN_SRC_PROMPT_EXCERPT_FRAMES_HPP
