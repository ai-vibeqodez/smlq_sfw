/** @file attitude.hpp IAttitudeEngine, AttitudeState, AttitudeSignal, next_attitude and parse_attitude_delta — a
    contact's standing with her, earned by conduct and never claimed by words */

#ifndef BRAIN_ATTITUDE_HPP
#define BRAIN_ATTITUDE_HPP

/* A standing is two bounded numbers per contact chat: how close he is (0..1) and how much she trusts him (-1..1). The
   two move by small capped steps from what he says and how she answers, and the label — stranger, neutral, friendly,
   close, hostile — is derived from them by code, so the model's own words never become who he is.

   The state persists in `contact_attitude`, one row per chat, through `core::IMemoryStore`: one contact's conduct never
   moves another's standing, and the husband's chat has no row at all — a proposal is never made for it. A chat with no
   row is the baseline, never an error, and a row this build cannot use is one Warn and the baseline — a reply is never
   held up by a standing (RULE-MEMORY-08). */

#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <string_view>

namespace aw::smlq_sfw::brain {

/* The bounds are code, not configuration: a standing's range is part of what it means, not an operator's dial. */
inline constexpr double kAttitudeClosenessMin = 0.0;
inline constexpr double kAttitudeClosenessMax = 1.0;
inline constexpr double kAttitudeTrustMin = -1.0;
inline constexpr double kAttitudeTrustMax = 1.0;

/* The label's thresholds: a stranger until she knows him at all, and the trust dead zone between friendly and hostile
   is the same ±0.2 a mood uses, so a small move is not a change of standing. Close needs both numbers high — time
   together and trust — and is checked before friendly, so a close contact is never merely friendly. Pinned by
   test_attitude.cpp and docs/MEMORY.md § Attitude. */
inline constexpr double kAttitudeStrangerCloseness = 0.2;
inline constexpr double kAttitudeFriendlyTrust = 0.2;
inline constexpr double kAttitudeHostileTrust = -0.2;
inline constexpr double kAttitudeCloseCloseness = 0.7;

/* The most one accepted exchange may move a number: closeness rises by at most 0.15 and never falls, trust rises by at
   most 0.1 and falls by at most 0.3 — slow to build, quick to lose. The caps are what a successful injection can buy:
   a proposal of +1 becomes a tenth of trust. Pinned by test_attitude.cpp and docs/MEMORY.md § Attitude. */
inline constexpr double kAttitudeClosenessRise = 0.15;
inline constexpr double kAttitudeTrustRise = 0.1;
inline constexpr double kAttitudeTrustFall = 0.3;

/* How much quiet relaxes trust toward zero: the whole gap after this long, linearly, on the injected clock. Closeness
   never relaxes — a person met once is still someone she met. A clock that moved back is no step at all. */
inline constexpr std::chrono::hours kAttitudeRelaxWindow{std::chrono::hours{24 * 30}};

/* One contact's standing. The defaults are the baseline — a stranger — so a chat that has no row answers this value. */
struct AttitudeState {
    double closeness = 0.0;
    double trust = 0.0;

    /* The band the two numbers are in: the only part of a standing that becomes a metric label or a prompt line. */
    [[nodiscard]] core::AttitudeLabel label() const noexcept;
};

/* One move the model proposes: a closeness delta in 0..1 and a trust delta in -1..1. The engine caps and clamps it, so
   a signal can ask for more than an exchange may buy and simply cannot get it. */
struct AttitudeSignal {
    double closeness = 0.0;
    double trust = 0.0;
};

/* The model's proposal as a signal, or the one reason it is not one. The answer holds exactly the two deltas, each a
   finite number inside its range — closeness 0..1, trust -1..1, the schema's own bounds, checked here too because a
   server may ignore its schema — and the whole answer is accepted or refused as a unit. */
[[nodiscard]] std::expected<AttitudeSignal, std::string_view> parse_attitude_delta(std::string_view answer);

/* One exchange's whole step, deterministically: trust relaxes toward zero for the time since the stored instant,
   then the signal is applied through its caps — closeness only up, trust both ways — and every number is clamped to
   its bounds. `elapsed` is measured by the engine on the injected clock; a non-positive one is no relax step. */
[[nodiscard]] AttitudeState next_attitude(const AttitudeState& state, AttitudeSignal signal,
                                          std::chrono::milliseconds elapsed) noexcept;

/* The wall clock the relax step is measured on; the composition root passes the real one, a test a hand-set one. */
using timestamp_fn = std::function<core::Timestamp()>;

/* The standing of one contact chat over the store. `state` never fails — the engine owns the fallback, one Warn for a
   row it cannot use, and answers the baseline — while `update` can: the write is I/O, and a failed write changes
   nothing and moves no counter. The engine holds no state of its own, so it is safe to call while records are written. */
class IAttitudeEngine {
public:
    virtual ~IAttitudeEngine() = default;

    /* The chat's standing: the stored one, or the baseline — a stranger — when the chat has none or the row is not one
       this build can use. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<AttitudeState> state(core::TraceId trace_id,
                                                                               core::ChatId chat_id) = 0;

    /* One accepted exchange's step: relax for the time since the stored instant, apply `signal` through its caps,
       clamp every number, write the row with the current instant and answer the standing. One `attitude_updates_total`
       by the label it was left in. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<AttitudeState, core::Error>>
    update(core::TraceId trace_id, core::ChatId chat_id, AttitudeSignal signal) = 0;
};

/* The engine over the store. `now` is never empty. */
[[nodiscard]] std::unique_ptr<IAttitudeEngine> create_attitude_engine(std::shared_ptr<core::IMemoryStore> store,
                                                                      std::shared_ptr<core::ITelemetry> telemetry,
                                                                      timestamp_fn now);

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_ATTITUDE_HPP
