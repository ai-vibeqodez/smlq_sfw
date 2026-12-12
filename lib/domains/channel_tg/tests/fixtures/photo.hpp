/** @file photo.hpp The photo message TDLib is scripted with when a photo's send is answered and delivered — test
    support, never public */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CHANNEL_TG_TESTS_FIXTURES_PHOTO_HPP
#define CHANNEL_TG_TESTS_FIXTURES_PHOTO_HPP

#include "fixtures/common.hpp"
#include "fixtures/tdlib.hpp"

#include <cstdint>
#include <string>
#include <utility>

namespace channel_tg_test {

/* A message carrying a photo, as TDLib answers a photo's send and reports its outcome: the bot's own, dated on the
   fixture's server clock, with `caption` as the text the delivery publishes. */
inline td_api::object_ptr<td_api::message> make_photo_message(std::int64_t chat, std::int64_t id, std::int32_t date,
                                                              const std::string& caption) {
    auto content = td_api::make_object<td_api::messagePhoto>();
    content->photo_ = td_api::make_object<td_api::photo>();
    content->caption_ = td_api::make_object<td_api::formattedText>();
    content->caption_->text_ = caption;
    auto message = td_api::make_object<td_api::message>();
    message->id_ = id;
    message->chat_id_ = chat;
    message->is_outgoing_ = true;
    message->date_ = date;
    message->sender_id_ = td_api::make_object<td_api::messageSenderUser>(kSelf);
    message->content_ = std::move(content);
    return message;
}

} // namespace channel_tg_test

#endif // CHANNEL_TG_TESTS_FIXTURES_PHOTO_HPP
