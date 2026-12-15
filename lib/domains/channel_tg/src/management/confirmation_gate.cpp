/** @file confirmation_gate.cpp The one management command path: owner check, replay, confirmation, claim, operation,
    outcome — and the four metrics those steps report */

#include "management/confirmation_gate.hpp"

#include "core/trace_id.hpp"

#include "telemetry/logger.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

namespace {

/* The stable spelling of a code, as the executor writes it: the audit row's `code`, the response's and the log line's
   are the same word. */
std::string name_of(core::ErrorCode code) {
    return std::string{core::Error{code, ""}.code_name()};
}

/* A refused answer with nothing to run and nothing to record. */
core::ManagementResponse refused(core::ErrorCode code, std::optional<core::Confirmation> confirmation = std::nullopt) {
    return core::ManagementResponse{.status = core::ManagementStatus::refused,
                                    .code = name_of(code),
                                    .confirmation = std::move(confirmation),
                                    .media = std::nullopt};
}

/* The command's own shape, before the store is asked anything: a field a later phase could leave unset, a key that is
   not the bounded token, a target with no id and a message operation naming a chat the owner did not type the command in
   are all `invalid_operation` — nothing is audited, consumed or sent. */
std::optional<core::ErrorCode> malformed(const core::ManagementCommand& call) {
    if (call.actor <= 0 || !core::is_trace_id(call.trace_id)) return core::ErrorCode::invalid_operation;
    if (call.idempotency_key.empty() || call.idempotency_key.size() > kMaxIdempotencyKey) {
        return core::ErrorCode::invalid_operation;
    }
    if (call.target.kind == core::ManagementTarget::Kind::profile) {
        if (call.target.id != 0) return core::ErrorCode::invalid_operation;
    } else if (call.target.id <= 0 && core::needs_target_id(call.op)) {
        /* A bulk import is the one operation whose target is the list itself, before Telegram resolves anyone in it;
           every other operation names its user. */
        return core::ErrorCode::invalid_operation;
    }
    if (core::is_message_op(call.op)) {
        /* A message operation acts inside the chat the owner's command came from, and nowhere else: `target` is that
           chat for every operation but a forward, whose messages are read from the trigger chat and land in `target`.
           Another chat named as the one it acts in is refused here, before a nonce is opened or a row claimed, so an
           owner command can neither read nor change a chat it was not typed in. */
        if (call.trigger_chat_id <= 0 || call.target.kind != core::ManagementTarget::Kind::chat) {
            return core::ErrorCode::invalid_operation;
        }
        if (call.op != core::ManagementOp::forward_messages && call.target.id != call.trigger_chat_id) {
            return core::ErrorCode::invalid_operation;
        }
    }
    return std::nullopt;
}

} // namespace

ConfirmationGate::ConfirmationGate(std::shared_ptr<core::IAuditStore> store, core::UserId owner,
                                   std::shared_ptr<core::ITelemetry> telemetry, std::function<core::Timestamp()> now,
                                   std::function<core::TraceId()> new_nonce, throttle_fn throttle)
    : store_(std::move(store)),
      owner_(owner),
      telemetry_(std::move(telemetry)),
      now_(std::move(now)),
      new_nonce_(std::move(new_nonce)),
      throttle_(std::move(throttle)) {}

aw::tpl::threading::tasks::Task<core::ManagementResponse> ConfirmationGate::run(core::ManagementCommand call,
                                                                                management_action action) {
    auto trace = call.trace_id;
    auto key = call.idempotency_key;
    const auto origin = call.origin_chat_id != 0 ? call.origin_chat_id : call.trigger_chat_id;
    const auto op_name = core::management_op_name(call.op);

    /* The owner check first: a management operation is the owner's alone, and nothing — not a store call — happens for
       anybody else. */
    if (owner_ == 0 || call.actor != owner_) {
        telemetry_->permission_denied();
        telemetry_->management_op(call.op, core::ManagementStatus::denied);
        tel::Warn("channel: management denied trace_id={} op={} actor={} — the sender is not the owner", trace, op_name,
                  call.actor);
        co_return core::ManagementResponse{.status = core::ManagementStatus::denied,
                                           .code = name_of(core::ErrorCode::permission_denied),
                                           .confirmation = std::nullopt,
                                           .media = std::nullopt};
    }
    if (const auto invalid = malformed(call); invalid.has_value()) {
        telemetry_->management_op(call.op, core::ManagementStatus::refused);
        tel::Warn("channel: management refused trace_id={} op={} actor={} code={} — the command's own fields are not a "
                  "usable operation",
                  trace, op_name, call.actor, core::Error{*invalid, ""}.code_name());
        co_return refused(*invalid);
    }

    /* A repeated key answers from its row before a nonce is touched: the retry of a command whose outcome is unknown
       must not need the nonce its first call already consumed. */
    auto found = co_await store_->find(trace, key);
    if (!found) co_return unresolved(call, found.error());
    if (found->has_value()) co_return replay(trace, **found);

    /* The channel's own throttle, once per operation and after the recorded outcome: a retry with a row answers from it
       without needing a token, and a rate-limited call opens no nonce and claims no row — nothing ran. A group operation
       spends the chat it names as well as its method's budget; every other operation names no chat (a creation's id is 0
       until Telegram makes it), so it passes 0. */
    if (throttle_) {
        const auto chat_id = core::is_group_op(call.op) ? call.target.id : 0;
        if (const auto refusal = throttle_(call.op, chat_id); refusal.has_value()) {
            telemetry_->management_op(call.op, core::ManagementStatus::refused);
            tel::Warn("channel: management throttled trace_id={} op={} — {} ({}ms left)", trace, op_name, refusal->gate,
                      refusal->wait.count());
            co_return refused(core::ErrorCode::channel_rate_limit);
        }
    }

    std::string confirmation_id;
    if (core::requires_confirmation(call.op)) {
        if (!call.confirmation_nonce.empty()) {
            auto consumed = co_await store_->consume(trace, call.confirmation_nonce, call.actor, origin, call.op,
                                                     call.target, now_());
            if (!consumed) co_return unresolved(call, consumed.error());
            if (!*consumed) {
                telemetry_->management_op(call.op, core::ManagementStatus::refused);
                tel::Warn(
                    "channel: management refused trace_id={} op={} target={}:{} code={} — the confirmation is expired, "
                    "already consumed or was never issued",
                    trace, op_name, core::management_target_name(call.target.kind), call.target.id,
                    name_of(core::ErrorCode::confirmation_expired));
                co_return refused(core::ErrorCode::confirmation_expired);
            }
            confirmation_id = call.confirmation_nonce;
        } else if (call.owner_confirmed) {
            /* The tool path's second step: the owner answered in the same chat. The channel looks the pending row up
               itself, so no nonce ever travels through the model, the executor or the reply path. The row's own trace,
               key and step are the ones this call executes and audits; the answering turn's key is not the command's. */
            auto pending = co_await store_->pending(trace, call.actor, origin);
            if (!pending) co_return unresolved(call, pending.error());
            if (!pending->has_value() || (**pending).expires_at <= now_()) {
                telemetry_->management_op(call.op, core::ManagementStatus::refused);
                tel::Warn("channel: management refused trace_id={} op={} target={}:{} code={} — no open confirmation "
                          "for this owner in this chat",
                          trace, op_name, core::management_target_name(call.target.kind), call.target.id,
                          name_of(core::ErrorCode::confirmation_expired));
                co_return refused(core::ErrorCode::confirmation_expired);
            }
            const auto open = **pending;
            if (open.op != call.op || open.target.kind != call.target.kind || open.target.id != call.target.id ||
                open.idempotency_key.empty()) {
                telemetry_->management_op(call.op, core::ManagementStatus::refused);
                tel::Warn("channel: management refused trace_id={} op={} target={}:{} code={} — the open confirmation "
                          "names another operation or target",
                          trace, op_name, core::management_target_name(call.target.kind), call.target.id,
                          name_of(core::ErrorCode::confirmation_expired));
                co_return refused(core::ErrorCode::confirmation_expired);
            }
            auto consumed =
                co_await store_->consume(trace, open.nonce, call.actor, origin, open.op, open.target, now_());
            if (!consumed) co_return unresolved(call, consumed.error());
            if (!*consumed) {
                telemetry_->management_op(call.op, core::ManagementStatus::refused);
                tel::Warn("channel: management refused trace_id={} op={} target={}:{} code={} — the confirmation is "
                          "expired or was already consumed",
                          trace, op_name, core::management_target_name(call.target.kind), call.target.id,
                          name_of(core::ErrorCode::confirmation_expired));
                co_return refused(core::ErrorCode::confirmation_expired);
            }
            confirmation_id = open.nonce;
            trace = open.trace_id;
            key = open.idempotency_key;
        } else {
            /* The first call opens exactly one pending row for this owner and chat. A repeated proposal of the same
               step answers the row already open instead of opening a second one; a different step waits for the
               open one to be confirmed, cancelled or swept, and claims nothing here. */
            const auto at = now_();
            auto pending = co_await store_->pending(trace, call.actor, origin);
            if (!pending) co_return unresolved(call, pending.error());
            if (pending->has_value() && (**pending).expires_at > at) {
                const auto& open = **pending;
                if (open.op == call.op && open.target.kind == call.target.kind && open.target.id == call.target.id) {
                    const core::Confirmation issued{.nonce = open.nonce, .expires_at = open.expires_at};
                    telemetry_->management_op(call.op, core::ManagementStatus::refused);
                    tel::Info("channel: management confirmation already open trace_id={} op={} target={}:{} — nothing "
                              "runs until the owner answers",
                              trace, op_name, core::management_target_name(call.target.kind), call.target.id);
                    co_return refused(core::ErrorCode::confirmation_required, issued);
                }
                telemetry_->management_op(call.op, core::ManagementStatus::refused);
                tel::Warn("channel: management refused trace_id={} op={} target={}:{} code={} — another confirmation "
                          "is open in this chat",
                          trace, op_name, core::management_target_name(call.target.kind), call.target.id,
                          name_of(core::ErrorCode::invalid_operation));
                co_return refused(core::ErrorCode::invalid_operation);
            }
            core::PendingConfirmation pending_row{.nonce = new_nonce_(),
                                                  .trace_id = trace,
                                                  .actor = call.actor,
                                                  .op = call.op,
                                                  .target = call.target,
                                                  .expires_at = at + core::kConfirmationTtl,
                                                  .created_at = at,
                                                  .chat_id = origin,
                                                  .idempotency_key = key};
            const core::Confirmation issued{.nonce = pending_row.nonce, .expires_at = pending_row.expires_at};
            auto opened = co_await store_->open(std::move(pending_row));
            if (!opened) co_return unresolved(call, opened.error());
            /* The store swept the nonces that went stale since the last one was opened: the only moment an unused
               confirmation's lapse is visible, since nobody consumes what nobody repeats. */
            if (*opened > 0) telemetry_->confirmation_expired(*opened);
            telemetry_->management_op(call.op, core::ManagementStatus::refused);
            tel::Info("channel: management confirmation opened trace_id={} op={} target={}:{} ttl_seconds={} — "
                      "nothing runs until the owner repeats the command",
                      trace, op_name, core::management_target_name(call.target.kind), call.target.id,
                      core::kConfirmationTtl.count());
            co_return refused(core::ErrorCode::confirmation_required, issued);
        }
    }

    /* The claim is what makes an at-least-once retry safe: it is on disk before the operation starts, so a process that
       dies from here on leaves a `pending` row and no later call repeats the operation. */
    core::AuditRecord draft{.trace_id = trace,
                            .actor = call.actor,
                            .op = call.op,
                            .target = call.target,
                            .idempotency_key = key,
                            .confirmation_id = confirmation_id,
                            .status = core::AuditStatus::pending,
                            .code = {},
                            .at = now_()};
    auto claimed = co_await store_->claim(std::move(draft));
    if (!claimed) co_return unresolved(call, claimed.error());
    if (claimed->has_value()) co_return replay(trace, **claimed);

    const auto started = std::chrono::steady_clock::now();
    auto outcome = co_await action();
    telemetry_->observe_management_op(call.op, std::chrono::steady_clock::now() - started);

    const auto status = outcome ? core::AuditStatus::applied : core::AuditStatus::failed;
    const auto code = outcome ? std::string{} : name_of(outcome.error().code);
    /* A download's bytes are the operation's own answer: taken before the row is finished, so a store that could not
       write the outcome does not hand back a transfer nobody recorded. */
    auto media = outcome ? std::move(*outcome) : std::nullopt;
    if (auto finished = co_await store_->finish(trace, key, status, code); !finished) {
        co_return unresolved(call, finished.error());
    }
    const auto answer =
        status == core::AuditStatus::applied ? core::ManagementStatus::applied : core::ManagementStatus::failed;
    telemetry_->management_op(call.op, answer);
    if (status == core::AuditStatus::applied) {
        tel::Info("channel: management applied trace_id={} op={} target={}:{} confirmation={}", trace, op_name,
                  core::management_target_name(call.target.kind), call.target.id,
                  confirmation_id.empty() ? "none" : "consumed");
    } else {
        tel::Warn("channel: management failed trace_id={} op={} target={}:{} code={}", trace, op_name,
                  core::management_target_name(call.target.kind), call.target.id, code);
    }
    co_return core::ManagementResponse{
        .status = answer, .code = code, .confirmation = std::nullopt, .media = std::move(media)};
}

aw::tpl::threading::tasks::Task<std::expected<std::optional<core::PendingConfirmationView>, core::Error>>
ConfirmationGate::pending(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) {
    if (owner_ == 0 || actor != owner_) co_return std::optional<core::PendingConfirmationView>{};
    auto found = co_await store_->pending(trace_id, actor, chat_id);
    if (!found) co_return std::unexpected(std::move(found.error()));
    if (!found->has_value() || (**found).expires_at <= now_()) co_return std::optional<core::PendingConfirmationView>{};
    const auto& row = **found;
    co_return core::PendingConfirmationView{.op = row.op, .target = row.target, .expires_at = row.expires_at};
}

aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
ConfirmationGate::cancel(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) {
    if (owner_ == 0 || actor != owner_) co_return false;
    co_return co_await store_->cancel(trace_id, actor, chat_id);
}

core::ManagementResponse ConfirmationGate::replay(const core::TraceId& trace_id, const core::AuditRecord& row) {
    if (row.status == core::AuditStatus::pending) {
        tel::Warn(
            "channel: management replay of an unfinished claim trace_id={} op={} target={}:{} — the operation did "
            "not finish and is not run again",
            trace_id, core::management_op_name(row.op), core::management_target_name(row.target.kind), row.target.id);
        return core::ManagementResponse{.status = core::ManagementStatus::failed,
                                        .code = name_of(core::ErrorCode::invalid_operation),
                                        .confirmation = std::nullopt,
                                        .media = std::nullopt};
    }
    tel::Info("channel: management replay trace_id={} op={} target={}:{} status={} — the recorded outcome answers",
              trace_id, core::management_op_name(row.op), core::management_target_name(row.target.kind), row.target.id,
              core::audit_status_name(row.status));
    return core::ManagementResponse{.status = row.status == core::AuditStatus::applied ? core::ManagementStatus::applied
                                                                                       : core::ManagementStatus::failed,
                                    .code = row.code,
                                    .confirmation = std::nullopt,
                                    .media = std::nullopt};
}

core::ManagementResponse ConfirmationGate::unresolved(const core::ManagementCommand& call, const core::Error& error) {
    telemetry_->management_op(call.op, core::ManagementStatus::failed);
    tel::Warn("channel: management not completed trace_id={} op={} code={} — the operation is answered failed",
              call.trace_id, core::management_op_name(call.op), error.code_name());
    return core::ManagementResponse{.status = core::ManagementStatus::failed,
                                    .code = std::string{error.code_name()},
                                    .confirmation = std::nullopt,
                                    .media = std::nullopt};
}

} // namespace aw::smlq_sfw::channel_tg
