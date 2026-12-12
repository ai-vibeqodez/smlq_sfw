/** @file outbound_photo.cpp validate_photo_file: the file a photo command names — exists, a regular file, under the
    cap — decides, never logs */

#include "outbound/outbound_photo.hpp"

#include <filesystem>
#include <system_error>

namespace aw::smlq_sfw::channel_tg {

std::expected<std::uint64_t, PhotoRejection> validate_photo_file(const std::string& path, std::uint64_t max_bytes) {
    if (path.empty()) return std::unexpected(PhotoRejection::no_path);
    /* The error-code overloads, on purpose: a path that cannot be stat'ed answers `ec`, where the throwing one would
       raise a filesystem_error on the bus pool — a failed delivery there, not the refusal this is. `status` follows a
       symbolic link, so a link to a regular file is that file and a dangling one is missing. */
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (ec || !std::filesystem::exists(status)) return std::unexpected(PhotoRejection::missing_file);
    if (!std::filesystem::is_regular_file(status)) return std::unexpected(PhotoRejection::not_a_regular_file);
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return std::unexpected(PhotoRejection::missing_file);
    if (size > max_bytes) return std::unexpected(PhotoRejection::too_large);
    return static_cast<std::uint64_t>(size);
}

} // namespace aw::smlq_sfw::channel_tg
