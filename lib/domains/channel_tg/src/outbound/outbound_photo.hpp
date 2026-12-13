/** @file outbound_photo.hpp validate_photo_file: the file a photo command names — exists, a regular file, under the
    cap — decides, never logs */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_OUTBOUND_PHOTO_HPP
#define CHANNEL_TG_SRC_OUTBOUND_PHOTO_HPP

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::channel_tg {

/* Why TgChannel refused a photo command before it reached TDLib. The channel logs and counts by this value: the
   validation decides, never reports. */
enum class PhotoRejection : std::uint8_t { no_path, missing_file, not_a_regular_file, too_large };

/* The reason of a refused file, as the line that reports it carries it: the check that failed and never the file — its
   path, its bytes and its caption are not for the log at any level (docs/EVENT_FLOW.md § 4). One spelling, because a
   photo send and a profile photo refuse the same file in the same words. */
[[nodiscard]] constexpr std::string_view photo_rejection_reason(PhotoRejection reason) noexcept {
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

/* The four checks send_photo() makes before anything is asked of TDLib, in the order it makes them: the command names
   a file at all, the file exists, it is a regular file, and its size is at most `max_bytes` — the cap the filter
   downloads an image under (`media.max_image_bytes`). The answer is that size: the one number the send's outcome
   counts in `generated_media_bytes`. Pure — no logger, bus or TDLib — so the wording of the refusal stays with the
   log call that reports it. The path is the command's own, taken whole: nothing is appended to it here. TDLib checks
   the same file again on its side, so one that changes or vanishes between the two is its refusal, never a wrong
   send. */
[[nodiscard]] std::expected<std::uint64_t, PhotoRejection> validate_photo_file(const std::string& path,
                                                                               std::uint64_t max_bytes);

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_OUTBOUND_PHOTO_HPP
