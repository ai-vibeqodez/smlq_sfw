/** @file answers.hpp What one TDLib answer is read as: the type the request promised, the protocol surprise when it is
    another, and the one line a failed read logs */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */

/* The management area's three translation units each send one request and read one answer; reading it is the same three
   helpers in every one of them, so they live here rather than three times over. A read's failure is one `Error` line and
   the caller's answer; a write's is the gate's alone, so nothing here logs it. */

#ifndef CHANNEL_TG_SRC_MANAGEMENT_ANSWERS_HPP
#define CHANNEL_TG_SRC_MANAGEMENT_ANSWERS_HPP

#include "requests/request_tracker.hpp"

#include "core/error.hpp"
#include "core/types.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>
#include <td/telegram/td_api.h>

#include <cstdint>
#include <expected>
#include <string>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

/* The one type an answer is read as: a request has a returning type of its own, and anything else is a protocol surprise
   this area refuses rather than casts. */
template <typename Result>
[[nodiscard]] const Result* as_result(const td_api::Object& object) {
    if (object.get_id() != Result::ID) return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
    return &static_cast<const Result&>(object);
}

/* An answer of the wrong type is a protocol surprise, under the code the request means: a read's query failure, a write's
   own. */
[[nodiscard]] inline core::Error shape_error(RequestKind kind, const core::TraceId& trace_id,
                                             const td_api::Object& object, std::int32_t expected) {
    return core::Error{
        request_error_code(kind),
        fmt::format("{} answered with result_id={} instead of {}", request_name(kind), object.get_id(), expected),
        trace_id};
}

/* One failed read, and its one log line: the trace, the request and the code — never a phone number, a name, a title, a
   query or an answer's text. A write's failure is logged by the command path that answers for it, so it does not come
   here. */
[[nodiscard]] inline std::unexpected<core::Error> read_failed(RequestKind kind, core::Error error) {
    telemetry::Error("channel_tg: management read failed trace_id={} request={} error_code={} ({}): {}", error.trace_id,
                     request_name(kind), static_cast<int>(error.code), error.code_name(), error.message);
    return std::unexpected(std::move(error));
}

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_MANAGEMENT_ANSWERS_HPP
