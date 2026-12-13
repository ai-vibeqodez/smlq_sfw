/** @file attitude_engine.cpp AttitudeEngine, AttitudeState::label, parse_attitude_delta and next_attitude: a contact's
    standing over the store, the capped move its proposal buys and the one Warn a row this build cannot use produces */

#include "brain/attitude.hpp"

#include "telemetry/logger.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;
namespace tasks = aw::tpl::threading::tasks;

namespace aw::smlq_sfw::brain {

namespace {

/* The baseline, named once: `AttitudeState`'s own defaults are it — no closeness and no trust, which is a stranger. */
constexpr AttitudeState kBaseline{};

constexpr std::string_view kFallbackNote = "she treats him as a stranger";

bool inside(double value, double low, double high) {
    return std::isfinite(value) && value >= low && value <= high;
}

/* A row this build can use: both numbers finite and inside their bound. The check lives here, not in the schema,
   because the bounds are Brain's and the engine is what falls back. */
bool usable(const core::AttitudeRecord& row) {
    return inside(row.closeness, kAttitudeClosenessMin, kAttitudeClosenessMax) &&
           inside(row.trust, kAttitudeTrustMin, kAttitudeTrustMax);
}

/* The state a write starts from: the row as loaded, with the instant the relax step is measured from. */
struct Loaded {
    AttitudeState state;
    core::Timestamp updated_at;
};

void warn_invalid(std::string_view why, const core::TraceId& trace_id, core::ChatId chat_id) {
    const core::Error error{core::ErrorCode::attitude_state_invalid, std::string{why}, trace_id};
    tel::Warn("brain: attitude unavailable chat_id={} trace_id={} code={} ({}) — {}; {}", chat_id, trace_id,
              static_cast<int>(error.code), error.code_name(), error.message, kFallbackNote);
}

/* ponytail: the load and the write are two store calls, so two updates of one chat at the same instant lose one — Brain's one lane serialises a chat's turns; an update-and-return in the store when a second writer appears. */
class AttitudeEngine final : public IAttitudeEngine {
public:
    AttitudeEngine(std::shared_ptr<core::IMemoryStore> store, std::shared_ptr<core::ITelemetry> telemetry,
                   timestamp_fn now)
        : store_(std::move(store)),
          telemetry_(std::move(telemetry)),
          now_(std::move(now)) {}

    [[nodiscard]] tasks::Task<AttitudeState> state(core::TraceId trace_id, core::ChatId chat_id) override {
        auto loaded = co_await load(trace_id, chat_id);
        co_return loaded ? loaded->state : kBaseline;
    }

    [[nodiscard]] tasks::Task<std::expected<AttitudeState, core::Error>>
    update(core::TraceId trace_id, core::ChatId chat_id, AttitudeSignal signal) override {
        auto loaded = co_await load(trace_id, chat_id);
        /* The store keeps whole seconds, so the instant the engine writes is the instant it reads back next time: a
           sub-second remainder would make every relax step a second short. */
        const core::Timestamp now = std::chrono::floor<std::chrono::seconds>(now_());
        AttitudeState base = kBaseline;
        std::chrono::milliseconds elapsed{0};
        if (loaded) {
            base = loaded->state;
            elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - loaded->updated_at);
        }
        const AttitudeState next = next_attitude(base, signal, elapsed);
        auto saved = co_await store_->save_attitude(
            trace_id, core::AttitudeRecord{
                          .chat_id = chat_id, .closeness = next.closeness, .trust = next.trust, .updated_at = now});
        if (!saved) co_return std::unexpected(saved.error());
        telemetry_->attitude_update(next.label());
        tel::Debug("brain: attitude updated chat_id={} label={} closeness={:.3f} trust={:.3f}", chat_id,
                   core::attitude_label_name(next.label()), next.closeness, next.trust);
        co_return next;
    }

private:
    /* The row's standing, or nothing for a chat that has none and for a row this build cannot use (one Warn). */
    [[nodiscard]] tasks::Task<std::optional<Loaded>> load(core::TraceId trace_id, core::ChatId chat_id) {
        auto read = co_await store_->attitude(trace_id, chat_id);
        if (!read) {
            warn_invalid("the standing could not be read", trace_id, chat_id);
            co_return std::nullopt;
        }
        if (!*read) co_return std::nullopt;
        if (!usable(**read)) {
            warn_invalid("the stored standing is out of bounds", trace_id, chat_id);
            co_return std::nullopt;
        }
        const auto& row = **read;
        co_return Loaded{.state = AttitudeState{.closeness = row.closeness, .trust = row.trust},
                         .updated_at = row.updated_at};
    }

    std::shared_ptr<core::IMemoryStore> store_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    timestamp_fn now_;
};

/* One field, or the reason it is not one: a number, finite, inside its own range. A JSON value past the double range
   arrives as infinity, and a comparison against it is false rather than true, so the range check is not exhaustive
   without the finite one. */
std::expected<double, std::string_view> delta(const nlohmann::json& answer, const char* key, double low, double high) {
    const auto& field = answer.at(key);
    if (!field.is_number()) return std::unexpected(std::string_view{"a delta is not a number"});
    const auto value = field.get<double>();
    if (!std::isfinite(value) || value < low || value > high) {
        return std::unexpected(std::string_view{"a delta is outside its range"});
    }
    return value;
}

} // namespace

core::AttitudeLabel AttitudeState::label() const noexcept {
    if (closeness < kAttitudeStrangerCloseness) return core::AttitudeLabel::stranger;
    if (trust <= kAttitudeHostileTrust) return core::AttitudeLabel::hostile;
    if (closeness >= kAttitudeCloseCloseness && trust >= kAttitudeFriendlyTrust) return core::AttitudeLabel::close;
    if (trust >= kAttitudeFriendlyTrust) return core::AttitudeLabel::friendly;
    return core::AttitudeLabel::neutral;
}

AttitudeState next_attitude(const AttitudeState& state, AttitudeSignal signal,
                            std::chrono::milliseconds elapsed) noexcept {
    double closeness = state.closeness;
    double trust = state.trust;
    /* Quiet relaxes trust and only trust: a stranger she has not spoken to in a year is still someone she met. */
    if (elapsed > std::chrono::milliseconds::zero()) {
        const double fraction =
            std::min(1.0, static_cast<double>(elapsed.count()) /
                              static_cast<double>(
                                  std::chrono::duration_cast<std::chrono::milliseconds>(kAttitudeRelaxWindow).count()));
        trust += (0.0 - trust) * fraction;
    }
    /* Slow to build, quick to lose: one accepted exchange buys at most fifteen hundredths of closeness and ten of
       trust, and takes away at most thirty of trust. The signal's own sign decides which way it moves, and closeness
       is non-negative by the schema. */
    if (signal.closeness > 0.0) closeness += std::min(signal.closeness, kAttitudeClosenessRise);
    trust += std::clamp(signal.trust, -kAttitudeTrustFall, kAttitudeTrustRise);
    return AttitudeState{.closeness = std::clamp(closeness, kAttitudeClosenessMin, kAttitudeClosenessMax),
                         .trust = std::clamp(trust, kAttitudeTrustMin, kAttitudeTrustMax)};
}

std::expected<AttitudeSignal, std::string_view> parse_attitude_delta(std::string_view answer) {
    const auto doc = nlohmann::json::parse(answer, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || doc.size() != 2 || !doc.contains("closeness_delta") ||
        !doc.contains("trust_delta")) {
        return std::unexpected(std::string_view{"the answer is not an object holding only the two deltas"});
    }
    const auto closeness = delta(doc, "closeness_delta", 0.0, 1.0);
    if (!closeness) return std::unexpected(closeness.error());
    const auto trust = delta(doc, "trust_delta", -1.0, 1.0);
    if (!trust) return std::unexpected(trust.error());
    return AttitudeSignal{.closeness = *closeness, .trust = *trust};
}

std::unique_ptr<IAttitudeEngine> create_attitude_engine(std::shared_ptr<core::IMemoryStore> store,
                                                        std::shared_ptr<core::ITelemetry> telemetry, timestamp_fn now) {
    return std::make_unique<AttitudeEngine>(std::move(store), std::move(telemetry), std::move(now));
}

} // namespace aw::smlq_sfw::brain
