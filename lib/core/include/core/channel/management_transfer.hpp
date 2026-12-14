/** @file management_transfer.hpp The management seam's file transfer vocabulary: the direction its bytes are counted by
    and the typed answer a download carries */

#ifndef CORE_CHANNEL_MANAGEMENT_TRANSFER_HPP
#define CORE_CHANNEL_MANAGEMENT_TRANSFER_HPP

/* Split from management.hpp by the 500-line ceiling: the transfer's own two facts — which way a byte count goes, and
   what a download answers with — are one responsibility, apart from the operations, their typed commands and the seam
   that runs them. `channel_tg` is still the one implementer; nothing here names a TDLib type. */

#include "core/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::core {

/* The direction of one transfer, for `media_transfer_bytes`: `upload` = a local file put into Telegram's file store,
   `download` = a file Telegram holds fetched back into this process. The bytes are the counter's value, never a label, and
   the file's path, its kind and its handle are not one either. */
enum class MediaTransferDirection : std::uint8_t { upload, download };

/* The one spelling of each direction, shared by the metric set and a log line. */
[[nodiscard]] constexpr std::string_view media_transfer_direction_name(MediaTransferDirection direction) noexcept {
    switch (direction) {
    case MediaTransferDirection::upload:
        return "upload";
    case MediaTransferDirection::download:
        return "download";
    }
    return "upload";
}

/* What a download answers: Telegram's handle, the number of bytes and the bytes themselves. The bytes are the answer's
   own — they never ride the bus and never reach a Brain object — and the path TDLib wrote the file to is not here: TDLib
   owns where the file lands, and the caller asked for what it carries. */
struct DownloadedMedia {
    FileId file_id = 0;
    std::uint64_t size_bytes = 0;
    std::string bytes;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CHANNEL_MANAGEMENT_TRANSFER_HPP
