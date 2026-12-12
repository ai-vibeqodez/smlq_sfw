/** @file channel_fixture.hpp The shared Fixture that drives a started channel through the fake client — test support,
    never public. One header per area under fixtures/, gathered here so a case needs one include. */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CHANNEL_TG_TESTS_CHANNEL_FIXTURE_HPP
#define CHANNEL_TG_TESTS_CHANNEL_FIXTURE_HPP

#include "fixtures/common.hpp"
#include "fixtures/fixture.hpp"
#include "fixtures/photo.hpp"
#include "fixtures/scratch_dir.hpp"
#include "fixtures/tdlib.hpp"
#include "fixtures/telemetry.hpp"
#include "fixtures/voice.hpp"

#include "testing.hpp"

#endif // CHANNEL_TG_TESTS_CHANNEL_FIXTURE_HPP
