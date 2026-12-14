/** @file schedule.cpp next_daily_run — the next local hour:00 on the host's calendar, which the nightly cleanup and the
    nightly backup both sleep to */

#include "wiring/schedule.hpp"

#include <chrono>

namespace aw::smlq_sfw::app::wiring {

namespace {

constexpr std::chrono::hours kOneDay{24};

std::chrono::system_clock::time_point fallback(std::chrono::system_clock::time_point now) {
    return now + kOneDay;
}

} // namespace

std::chrono::system_clock::time_point next_daily_run(std::chrono::system_clock::time_point now, int hour,
                                                     const local_calendar_fn& local, const local_to_unix_fn& to_unix) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const auto local_now = local(seconds);
    if (!local_now) return fallback(now);

    auto target = *local_now;
    target.hour = hour;
    target.minute = 0;
    target.second = 0;
    const auto today = to_unix(target);
    if (!today) return fallback(now);
    const std::chrono::system_clock::time_point at_today{std::chrono::seconds{*today}};
    if (at_today > now) return at_today;

    /* The day after: the calendar field carries and the host's mktime normalises a month end. */
    auto tomorrow = target;
    tomorrow.day += 1;
    const auto next = to_unix(tomorrow);
    if (!next) return fallback(now);
    return std::chrono::system_clock::time_point{std::chrono::seconds{*next}};
}

} // namespace aw::smlq_sfw::app::wiring
