/** @file testing.hpp FakeTdClient, FakeClock, RefusingBus, LogCapture, make_test_channel — test support, never public.
    One header per fake under fakes/, gathered here so a case needs one include. */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CHANNEL_TG_TESTS_TESTING_HPP
#define CHANNEL_TG_TESTS_TESTING_HPP

/* Test support for channel_tg. Lives in tests/, not include/: it pulls TDLib in through the private client seam,
   which must stay invisible to every domain that links channel_tg. */

#include "fakes/audit_store.hpp"
#include "fakes/bus.hpp"
#include "fakes/clock.hpp"
#include "fakes/log_capture.hpp"
#include "fakes/td_client.hpp"

#include "fakes/channel.hpp"

#endif // CHANNEL_TG_TESTS_TESTING_HPP
