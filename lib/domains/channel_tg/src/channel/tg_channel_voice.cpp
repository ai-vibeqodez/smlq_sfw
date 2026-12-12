/** @file tg_channel_voice.cpp TgChannel's voice send: the note a command carries is checked, written to the session's
    outbox and handed to TDLib's one request as a voice note — a refusal is the send path's own line, the file is
    removed at the outcome in tg_channel_traffic.cpp, and the delivery is that file's outcome too */

#include "channel/tg_channel_impl.hpp"

#include "telemetry/logger.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

using aw::smlq_sfw::core::ChatId;
using aw::smlq_sfw::core::TraceId;

namespace {

/* The reason of a refused note, as the Error line carries it: the check that failed and never the note — its words
and its bytes are not for the log at any level (docs/EVENT_FLOW.md § 4). */
constexpr std::string_view voice_rejection_text(VoiceRejection reason) noexcept {
    switch (reason) {
    case VoiceRejection::empty:
        return "the command carries no voice note";
    case VoiceRejection::too_large:
        return "the voice note is over the cap of media.max_file_bytes";
    case VoiceRejection::unwritable:
        return "the voice note could not be written for TDLib";
    }
    return "the voice note was refused";
}

} // namespace

void TgChannel::send_voice(ChatId chat_id, std::string text, std::string audio, TraceId trace_id) {
    /* A delivery already spawned when stop() cancelled the subscriptions still runs. It must not reach a client that
     * is being torn down: dropped through the same line as a send to a channel that is not authorised. */
    if (closing_ || !client_snapshot()) {
        reject_unauthorized("sendVoice", trace_id, chat_id);
        telemetry_->message_sent(core::SendStatus::dropped);
        return;
    }
    const auto size = check_voice_note(audio, media_.max_file_bytes);
    if (!size) {
        reject_voice(chat_id, trace_id, size.error());
        return;
    }
    if (!is_authorized_) {
        reject_unauthorized("sendVoice", trace_id, chat_id);
        telemetry_->message_sent(core::SendStatus::dropped);
        return;
    }
    /* Written only now that the send may go on: a session that cannot take the note refuses it before TDLib is asked,
     * and a channel that was not authorised writes nothing. */
    const auto note = write_voice_note(outbox_, audio);
    if (!note) {
        reject_voice(chat_id, trace_id, note.error());
        return;
    }

    /* The size is the one thing of the note a line may carry. */
    tel::Debug("channel_tg: sending voice note chat_id={} trace_id={} bytes={}", chat_id, trace_id, *size);

    /* TDLib's one request does both halves of the send, as for a photo: `sendMessage` with a voice note whose file is
     * the local path uploads it and sends it. The duration is left at zero: Telegram reads the length off the file and
     * answers with it, so the message that comes back carries the real one. No caption: the note is the reply, and
     * its words travel only to the record. */
    auto note_file = td_api::make_object<td_api::inputFileLocal>(note->string());
    auto spoken = td_api::make_object<td_api::inputVoiceNote>();
    spoken->voice_note_ = std::move(note_file);
    spoken->duration_ = 0;
    auto content = td_api::make_object<td_api::inputMessageVoiceNote>();
    content->voice_note_ = std::move(spoken);
    auto message = td_api::make_object<td_api::sendMessage>();
    message->chat_id_ = chat_id;
    message->input_message_content_ = std::move(content);
    if (!send_request(RequestKind::send_voice, trace_id, chat_id, std::move(message),
                      MediaSend{core::MessageKind::voice, *size, note->string(), std::move(text)})) {
        /* The limiter dropped it before anything was asked of TDLib, and nobody else knows a file was written. */
        remove_voice_note(note->string());
    }
}

void TgChannel::reject_voice(ChatId chat_id, const TraceId& trace_id, VoiceRejection reason) {
    reject_send("sendVoice", chat_id, trace_id, std::string{voice_rejection_text(reason)});
}

} // namespace aw::smlq_sfw::channel_tg
