/** @file test_readiness.cpp What readiness is made of, at the level the app answers it: the four facts a run reports
    (the session, its transport, the schema, the model) and the status each answer carries.

    The wire — that /ready is served on the metrics bind with these statuses and that /health is 200 throughout — is
    telemetry's own HTTP case: this binary binds no port, because a case here must not take one the other tests or a
    parallel binary may hold. What is pinned here is the answer itself, over the same HealthState the endpoint reads:
    the app is what reports the facts, so the transitions are checked where they are decided. */

#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

} // namespace

TEST_CASE("app: readiness names each fact the app reports, and answers 200 only when all four hold", "[app][ready]") {
    tel::HealthState health;

    /* A process that has reported nothing: one line per unmet condition, and every one of them in the body — an
       operator reading a logged-out bot whose model never answered sees both, not the first. */
    const auto nothing = tel::readiness_answer(health);
    REQUIRE(nothing.status == 503);
    REQUIRE(nothing.body.starts_with("not ready\n"));
    REQUIRE(has(nothing.body, "telegram: the session is not authorized\n"));
    REQUIRE(has(nothing.body, "telegram: the transport is not connected\n"));
    REQUIRE(has(nothing.body, "storage: the schema is not migrated to this build\n"));
    REQUIRE(has(nothing.body, "model: no completion has succeeded since the start\n"));

    /* One fact at a time: each transition leaves exactly the conditions still missing. */
    health.set_authorized(true);
    auto answer = tel::readiness_answer(health);
    REQUIRE(answer.status == 503);
    REQUIRE_FALSE(has(answer.body, "the session is not authorized"));

    health.set_connected(true);
    answer = tel::readiness_answer(health);
    REQUIRE(answer.status == 503);
    REQUIRE(has(answer.body, "storage: the schema is not migrated to this build\n"));
    REQUIRE_FALSE(has(answer.body, "telegram:"));

    /* The graph's report: every migration of this build ran. A database that could not be migrated ends the start
       instead (exit 3), so this is the only state a failed one ever reaches. */
    health.set_migrations_complete();
    answer = tel::readiness_answer(health);
    REQUIRE(answer.status == 503);
    REQUIRE(has(answer.body, "model: no completion has succeeded since the start\n"));
    REQUIRE_FALSE(has(answer.body, "storage:"));

    /* The selected reply server answered: ready, and the body says so in one word for a `curl -f` pipeline. */
    health.stamp_llm_ok();
    const auto ready = tel::readiness_answer(health);
    REQUIRE(ready.status == 200);
    REQUIRE(ready.body == "ready\n");

    /* A lost connection after that: not ready again, and the model's answer is not forgotten — readiness asks
       whether one completion ever succeeded, not when the last one did. */
    health.set_connected(false);
    answer = tel::readiness_answer(health);
    REQUIRE(answer.status == 503);
    REQUIRE(has(answer.body, "telegram: the transport is not connected\n"));
    REQUIRE_FALSE(has(answer.body, "model:"));
}
