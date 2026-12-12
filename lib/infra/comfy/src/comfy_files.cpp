/** @file comfy_files.cpp A template read whole under a size ceiling, and a picture written into an owner-only
    directory — or not at all */

#include "comfy_files.hpp"

#include "platform/private_dir.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

namespace aw::smlq_sfw::infra::comfy {

namespace {

namespace fs = std::filesystem;

/* The file name the client gives a picture: letters, digits, underscores and one dot before the extension, so a
   trace id or a prompt id can be its stem and nothing from a request can be a path. */
[[nodiscard]] bool is_plain_file_name(std::string_view name) {
    return !name.empty() && name.size() <= 64 && name.ends_with(".png") && std::ranges::all_of(name, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || c == '_' || c == '.';
    });
}

} // namespace

std::expected<std::string, std::error_code> read_template(const fs::path& dir, std::string_view name) {
    const auto path = dir / fmt::format("{}.json", name);
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) return std::unexpected(ec);
    if (size > kMaxTemplateBytes) return std::unexpected(std::make_error_code(std::errc::file_too_large));
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::unexpected(std::make_error_code(std::errc::io_error));
    std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (in.bad()) return std::unexpected(std::make_error_code(std::errc::io_error));
    return text;
}

std::expected<PictureFile, std::error_code> write_picture(const fs::path& dir, std::string_view file_name,
                                                          std::string_view bytes) {
    if (!is_plain_file_name(file_name)) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    auto made = platform::ensure_private_directory(dir);
    if (!made) return std::unexpected(made.error());
    const auto path = dir / std::string{file_name};
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return std::unexpected(std::make_error_code(std::errc::io_error));
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        /* The close flushes: a disk that filled up reports it here and not from a destructor. */
        out.close();
        if (out.fail()) {
            std::error_code ignored;
            fs::remove(path, ignored);
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
    }
    return PictureFile{.path = path, .tightened = made->tightened};
}

} // namespace aw::smlq_sfw::infra::comfy
