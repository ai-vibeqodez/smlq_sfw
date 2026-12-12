/** @file comfy_files.hpp The two files of a job: the workflow template read from its directory, and the picture written
    under the output directory, owner-only */

#ifndef INFRA_COMFY_SRC_COMFY_FILES_HPP
#define INFRA_COMFY_SRC_COMFY_FILES_HPP

/* Private to infra/comfy. Both are plain functions over paths, run on the client's worker thread by the coroutine
   that needs them: a file read or write is not a pool thread's work. */

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace aw::smlq_sfw::infra::comfy {

/* The most one template may weigh: a text-to-image graph is a few kilobytes, and a file past this is not a
   template but something found under its name. */
inline constexpr std::uintmax_t kMaxTemplateBytes = 1U << 20U;

/* The file a picture was written to, and whether its directory had to be closed to others on the way. */
struct PictureFile {
    std::filesystem::path path;
    bool tightened = false;
};

/* `<dir>/<name>.json`, read whole; `file_too_large` when it is over kMaxTemplateBytes, so a wrong path to a
   database or a log is refused by its size and never read into memory. `name` is the request's, already checked. */
[[nodiscard]] std::expected<std::string, std::error_code> read_template(const std::filesystem::path& dir,
                                                                        std::string_view name);

/* `<dir>/<file_name>`, after the directory — and any missing parent — is made owner-only, because what lands there
   is the husband's alone to see. A write that fails leaves no file behind. The file name is the client's own, and a
   name that is not a plain one is refused before the directory is touched. */
[[nodiscard]] std::expected<PictureFile, std::error_code>
write_picture(const std::filesystem::path& dir, std::string_view file_name, std::string_view bytes);

} // namespace aw::smlq_sfw::infra::comfy

#endif // INFRA_COMFY_SRC_COMFY_FILES_HPP
