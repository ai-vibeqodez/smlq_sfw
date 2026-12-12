/** @file comfy_job_fuzz.cpp libFuzzer over the three answers a job reads: a submission, a history entry and the file
    itself are the server's bytes, and each must come back as a value or a refusal, never as an exception or an
    unchecked read */

#include "job_api.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace comfy = aw::smlq_sfw::infra::comfy;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text{reinterpret_cast<const char*>(data), size};
    (void)comfy::parse_submission(text);
    (void)comfy::parse_history(text, "3f5a1c8e-0000-4000-8000-000000000001", "9");
    (void)comfy::check_picture(text);
    (void)comfy::percent_encode(text);
    return 0;
}
