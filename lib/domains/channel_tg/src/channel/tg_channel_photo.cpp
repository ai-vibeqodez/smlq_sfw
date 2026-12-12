/** @file tg_channel_photo.cpp TgChannel's photo send: the file a command names is checked before anything is asked
    of TDLib, then TDLib's one request uploads it and sends it as a photo — a refusal is the send path's own line, and
    the delivery is tg_channel_traffic.cpp's outcome */

#include "channel/tg_channel_impl.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

using aw::smlq_sfw::core::ChatId;
using aw::smlq_sfw::core::TraceId;

namespace {

/* The reason of a refused file, as the Error line carries it: the check that failed and never the file — its path,
   its bytes and its caption are not for the log at any level (docs/EVENT_FLOW.md § 4). */
constexpr std::string_view photo_rejection_text(PhotoRejection reason) noexcept {
    switch (reason) {
    case PhotoRejection::no_path:
        return "the command names no file";
    case PhotoRejection::missing_file:
        return "no file at the path the command names";
    case PhotoRejection::not_a_regular_file:
        return "the path the command names is not a regular file";
    case PhotoRejection::too_large:
        return "the file is over the cap of media.max_image_bytes";
    }
    return "the file was refused";
}

} // namespace

void TgChannel::send_photo(ChatId chat_id, std::string path, std::optional<std::string> caption, TraceId trace_id) {
    /* A delivery already spawned when stop() cancelled the subscriptions still runs. It must not reach a client that
       is being torn down: dropped through the same line as a send to a channel that is not authorised. */
    if (closing_ || !client_snapshot()) {
        reject_unauthorized("sendPhoto", trace_id, chat_id);
        telemetry_->message_sent(core::SendStatus::dropped);
        return;
    }
    /* ponytail: any file a command names is sent — confine the path to image.output_dir when a second producer appears. */
    const auto file = validate_photo_file(path, media_.max_image_bytes);
    if (!file) {
        reject_photo(chat_id, trace_id, file.error());
        return;
    }
    if (!is_authorized_) {
        reject_unauthorized("sendPhoto", trace_id, chat_id);
        telemetry_->message_sent(core::SendStatus::dropped);
        return;
    }

    /* The size is the one thing of the file a line may carry. */
    tel::Debug("channel_tg: sending photo chat_id={} trace_id={} bytes={}", chat_id, trace_id, *file);

    /* TDLib's one request does both halves of the send: `sendMessage` with a photo whose file is the local path
       uploads it and sends it. A preliminary upload is not the first half of that: it hands its result to nobody and
       cancels itself once complete, so a send that followed would upload the picture again. The width and the height
       are left to TDLib, which reads them off the picture. */
    auto photo = td_api::make_object<td_api::inputPhoto>();
    photo->photo_ = td_api::make_object<td_api::inputFileLocal>(std::move(path));
    auto content = td_api::make_object<td_api::inputMessagePhoto>();
    content->photo_ = std::move(photo);
    /* TDLib's "no caption" is the null, not an empty text. */
    if (caption && !caption->empty()) {
        content->caption_ = td_api::make_object<td_api::formattedText>();
        content->caption_->text_ = std::move(*caption);
    }
    auto message = td_api::make_object<td_api::sendMessage>();
    message->chat_id_ = chat_id;
    message->input_message_content_ = std::move(content);
    send_request(RequestKind::send_photo, trace_id, chat_id, std::move(message),
                 MediaSend{core::MessageKind::image, *file, {}, {}});
}

void TgChannel::reject_photo(ChatId chat_id, const TraceId& trace_id, PhotoRejection reason) {
    reject_send("sendPhoto", chat_id, trace_id, std::string{photo_rejection_text(reason)});
}

} // namespace aw::smlq_sfw::channel_tg
