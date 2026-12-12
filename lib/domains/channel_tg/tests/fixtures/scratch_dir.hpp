/** @file scratch_dir.hpp ScratchDir — a directory of real files under the temporary one — test support, never
    public */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CHANNEL_TG_TESTS_FIXTURES_SCRATCH_DIR_HPP
#define CHANNEL_TG_TESTS_FIXTURES_SCRATCH_DIR_HPP

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

namespace channel_tg_test {

/* A directory under the temporary one that removes itself with everything in it. A validation that reads real files
   — their existence, their kind, their size — is tested against one: a case writes the file it wants instead of
   describing it, and a path under this directory names a file that was never written. */
class ScratchDir {
public:
    explicit ScratchDir(std::string name)
        : path_(std::filesystem::temp_directory_path() / std::move(name)) {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }
    ~ScratchDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;

    /* Writes a file of `size` bytes into the directory and returns its path. */
    [[nodiscard]] std::filesystem::path write(const std::string& name, std::uint64_t size) const {
        const auto file = path_ / name;
        std::ofstream out{file, std::ios::binary | std::ios::trunc};
        out << std::string(static_cast<std::size_t>(size), 'x');
        return file;
    }

    /* A path under the directory that was never written. */
    [[nodiscard]] std::string missing(const std::string& name) const { return (path_ / name).string(); }

    /* The directory's own path: one that exists and is not a regular file. */
    [[nodiscard]] std::string dir() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

} // namespace channel_tg_test

#endif // CHANNEL_TG_TESTS_FIXTURES_SCRATCH_DIR_HPP
