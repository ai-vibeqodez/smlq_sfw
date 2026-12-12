/** @file scratch_dir.hpp ScratchDir — one case's directory under TMPDIR, empty on arrival and removed when the
    case ends */

#ifndef INFRA_SPEECH_TESTS_SCRATCH_DIR_HPP
#define INFRA_SPEECH_TESTS_SCRATCH_DIR_HPP

/* Test support for infra/speech: the note cache keeps files, so a case needs a directory that is its own. Declare
   it before the client that writes into it, so it outlives the client. */

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace aw::smlq_sfw::infra::speech::testing {

class ScratchDir {
public:
    explicit ScratchDir(std::string_view name)
        : root_(std::filesystem::temp_directory_path() / "smlq_speech_tests" / std::string{name}) {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        std::filesystem::create_directories(root_, error);
        REQUIRE(!error);
    }
    ~ScratchDir() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;

    [[nodiscard]] std::filesystem::path path() const { return root_; }
    [[nodiscard]] std::filesystem::path file(std::string_view name) const { return root_ / std::string{name}; }

private:
    std::filesystem::path root_;
};

} // namespace aw::smlq_sfw::infra::speech::testing

#endif // INFRA_SPEECH_TESTS_SCRATCH_DIR_HPP
