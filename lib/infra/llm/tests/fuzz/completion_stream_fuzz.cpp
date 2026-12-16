/** @file completion_stream_fuzz.cpp libFuzzer over the streamed completion: the event framing and each chunk's JSON are
    the server's bytes, and every malformed stream must end as an Error, never an exception or an unchecked read */

#include "completion_stream.hpp"

#include "core/trace_id.hpp"
#include "telemetry/logger.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace core = aw::smlq_sfw::core;
namespace http = aw::smlq_sfw::infra::http;
namespace llm = aw::smlq_sfw::infra::llm;
namespace telemetry = aw::smlq_sfw::telemetry;

/* The stream logs every failure; a corpus run must not drown the fuzzer's own output in it. */
extern "C" int LLVMFuzzerInitialize(int*, char***) {
    telemetry::Logger::SetLevel(core::LogLevel::Critical);
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const auto trace_id = core::SequentialTraceIdSource::for_index(1);
    const std::string_view bytes{reinterpret_cast<const char*>(data), size};
    /* The body delivered whole, and in two halves at every split — a line or a UTF-8 sequence cut between two reads
       is then in reach — once answered by a 2xx and once by a transport failure. */
    for (const auto split : {std::size_t{0}, size / 2, size}) {
        llm::CompletionStream stream{trace_id, {}, [](std::string_view) {}, "fuzz"};
        (void)(stream.feed(bytes.substr(0, split)) && stream.feed(bytes.substr(split)));
        const auto failure = std::unexpected(core::Error{core::ErrorCode::http_unavailable, "fuzz", trace_id});
        const std::expected<http::HttpResponse, core::Error> answers[2] = {http::HttpResponse{200, {}, {}}, failure};
        for (const auto& answer : answers)
            (void)stream.finish(answer);
    }
    return 0;
}
