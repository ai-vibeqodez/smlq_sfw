/** @file file_mode.cpp The Win32 half of restrict_to_owner and file_is_owner_only: both answer "not supported",
    because this build sets no per-file DACL — the owner-only directory private_dir.cpp makes is what keeps another
    account out on Windows, so the caller goes on and opens the file as before. */

#include "platform/file_mode.hpp"

#include <system_error>

namespace aw::smlq_sfw::platform {

std::expected<OwnerOnlyFile, std::error_code> restrict_to_owner(const std::filesystem::path&) {
    /* ponytail: no per-file protection — a protected per-file DACL, as private_dir.cpp sets on a directory */
    return std::unexpected(std::make_error_code(std::errc::not_supported));
}

std::expected<bool, std::error_code> file_is_owner_only(const std::filesystem::path&) {
    /* The same stub as restrict_to_owner(): there is no mode here to read. */
    return std::unexpected(std::make_error_code(std::errc::not_supported));
}

} // namespace aw::smlq_sfw::platform
