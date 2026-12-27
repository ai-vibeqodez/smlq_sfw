/** @file scratch_dir.hpp TempDir — one case's directory under the temporary one, empty on arrival, this run's alone
    and removed when the case ends: test support for the config tests, never public */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CORE_TESTS_SCRATCH_DIR_HPP
#define CORE_TESTS_SCRATCH_DIR_HPP

#include "core/trace_id.hpp"

#include <fmt/core.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace aw::smlq_sfw::core {

/* A scratch directory per case, removed with it, so a case's base and overrides never meet another's. The random
   suffix makes the directory this run's alone: two runs of one binary on a host — two worktrees, asan beside tsan —
   never share it, and one run's cleanup cannot remove what another is still reading. */
class TempDir {
public:
    explicit TempDir(const char* name)
        : path_(std::filesystem::temp_directory_path() / fmt::format("{}-{}", name, make_random_trace_id_fn()())) {
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(TempDir&&) = delete;

    [[nodiscard]] std::filesystem::path file(const std::filesystem::path& name) const { return path_ / name; }

    void write(const std::filesystem::path& name, const std::string& body) const {
        const auto target = file(name);
        std::filesystem::create_directories(target.parent_path());
        std::ofstream(target) << body;
    }

private:
    std::filesystem::path path_;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_TESTS_SCRATCH_DIR_HPP
