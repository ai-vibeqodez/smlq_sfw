/** @file voice.hpp The voice note message TDLib is scripted with when a voice note's send is answered and delivered —
    test support, never public */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CHANNEL_TG_TESTS_FIXTURES_VOICE_HPP
#define CHANNEL_TG_TESTS_FIXTURES_VOICE_HPP

#include "fixtures/common.hpp"
#include "fixtures/tdlib.hpp"

#include <cstdint>
#include <string>
#include <utility>

namespace channel_tg_test {

/* A message carrying a voice note, as TDLib answers a voice note's send and reports its outcome: the bot's own, dated
   on the fixture's server clock. Telegram's note has the length it read off the file — 3 seconds here — and no
   caption: the channel sends none, the words travel only to the record. */
inline td_api::object_ptr<td_api::message> make_voice_message(std::int64_t chat, std::int64_t id, std::int32_t date) {
    auto file = td_api::make_object<td_api::file>();
    file->id_ = 9001;
    auto voice = td_api::make_object<td_api::voiceNote>();
    voice->duration_ = 3;
    voice->mime_type_ = "audio/ogg";
    voice->voice_ = std::move(file);
    auto content = td_api::make_object<td_api::messageVoiceNote>();
    content->voice_note_ = std::move(voice);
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

#endif // CHANNEL_TG_TESTS_FIXTURES_VOICE_HPP
