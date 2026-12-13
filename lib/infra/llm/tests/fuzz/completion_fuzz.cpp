/** @file completion_fuzz.cpp libFuzzer over the LLM envelope validator: a server answer is untrusted bytes, and every
    malformed shape must come back as an Error, never as an exception or an unchecked read */

#include "response_validator.hpp"

#include "core/trace_id.hpp"
#include "telemetry/logger.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace core = aw::smlq_sfw::core;
namespace http = aw::smlq_sfw::infra::http;
namespace llm = aw::smlq_sfw::infra::llm;
namespace telemetry = aw::smlq_sfw::telemetry;

/* The validator logs every rejection; a corpus run must not drown the fuzzer's own output in it. */
extern "C" int LLVMFuzzerInitialize(int*, char***) {
    telemetry::Logger::SetLevel(core::LogLevel::Critical);
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const http::HttpResponse response{200, std::string{reinterpret_cast<const char*>(data), size}, {}};
    const auto trace_id = core::SequentialTraceIdSource::for_index(1);
    (void)llm::validate_completion(response, trace_id);
    (void)llm::validate_schema_completion(response, trace_id);
    return 0;
}
