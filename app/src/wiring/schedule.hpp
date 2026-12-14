/** @file schedule.hpp next_daily_run, and the clock, calendar and sleeper seams the root's nightly jobs share */

#ifndef APP_SRC_WIRING_SCHEDULE_HPP
#define APP_SRC_WIRING_SCHEDULE_HPP

#include "platform/local_time.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/detail/cancelable_sleep_awaiter.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

namespace aw::smlq_sfw::app::wiring {

/* The host's calendar, injected: the production pair is platform::local_calendar / platform::local_time_to_unix, a
   test hands in a fixed zone. */
using local_calendar_fn = std::function<std::optional<platform::LocalCalendar>(std::int64_t)>;
using local_to_unix_fn = std::function<std::optional<std::int64_t>(const platform::LocalCalendar&)>;
using system_clock_fn = std::function<std::chrono::system_clock::time_point()>;
/* The sleeper, so a test never waits. The production one is aw::tpl's async_sleep. */
using sleep_fn = std::function<aw::tpl::threading::tasks::detail::CancelableSleepAwaiter(
    std::chrono::milliseconds, aw::tpl::threading::CancellationToken)>;

/* The next local `hour:00` after `now`, on the host's own calendar. A host whose zone cannot be resolved gets
   `now + 24 h` (one late run, then another try) rather than a wrong instant. */
[[nodiscard]] std::chrono::system_clock::time_point next_daily_run(std::chrono::system_clock::time_point now, int hour,
                                                                   const local_calendar_fn& local,
                                                                   const local_to_unix_fn& to_unix);

} // namespace aw::smlq_sfw::app::wiring

#endif // APP_SRC_WIRING_SCHEDULE_HPP
