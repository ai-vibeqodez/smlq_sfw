/** @file prompt_fixture.hpp The prompt tests' stored rows, bursts, facts and single-message recall frames */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_PROMPT_FIXTURE_HPP
#define BRAIN_TESTS_PROMPT_FIXTURE_HPP

/* Split from test_prompt.cpp for the 500-line ceiling: the helpers a prompt case reads, not another scripted
   collaborator. */

#include "brain/prompt_builder.hpp"
#include "core/channel/message.hpp"
#include "core/storage/memory_store.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain::testing {

inline core::channel::IncomingMessage incoming(core::MessageId id, std::string text) {
    core::channel::IncomingMessage message;
    message.chat_id = 7;
    message.message_id = id;
    message.sender_user_id = 11;
    message.text = std::move(text);
    return message;
}

inline core::MemoryMessage stored(core::MessageId id, std::string text, core::MessageDirection direction) {
    core::MemoryMessage message;
    message.chat_id = 7;
    message.message_id = id;
    message.sender_user_id = direction == core::MessageDirection::outgoing ? 1 : 11;
    message.direction = direction;
    message.text = std::move(text);
    return message;
}

/* `bytes` ASCII bytes: an estimate of exactly ceil(bytes / 3) tokens. */
inline std::string text_of(std::size_t bytes, char fill = 'a') {
    std::string text;
    text.assign(bytes, fill);
    return text;
}

/* One stored fact, as the store hands it over: newest-updated first is the read's order, not the builder's. */
inline core::UserFact stored_fact(std::string key, std::string value) {
    core::UserFact fact;
    fact.chat_id = 7;
    fact.key = std::move(key);
    fact.value = std::move(value);
    fact.confidence = 0.9;
    return fact;
}

inline PromptExcerpt excerpt(core::MessageId message_id, std::string text, core::MessageDirection direction,
                             std::int64_t unix_seconds, float score) {
    PromptExcerpt frame;
    frame.score = score;
    auto message = stored(message_id, std::move(text), direction);
    message.created_at = core::Timestamp{std::chrono::seconds{unix_seconds}};
    frame.messages.push_back(std::move(message));
    return frame;
}

} // namespace aw::smlq_sfw::brain::testing

#endif // BRAIN_TESTS_PROMPT_FIXTURE_HPP
