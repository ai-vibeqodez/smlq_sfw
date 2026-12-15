/** @file audit_store.hpp FakeAuditStore — test support, never public */

/* Hand-written guard: llvm-header-guard derives guards from include/ paths, which a header outside include/ does not
   have. */
#ifndef CHANNEL_TG_TESTS_FAKES_AUDIT_STORE_HPP
#define CHANNEL_TG_TESTS_FAKES_AUDIT_STORE_HPP

#include "core/storage/audit_store.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::channel_tg::testing {

/* An in-memory IAuditStore that keeps the same promises as the SQLite one — the claim, the one-time nonce, the sweep —
   so the gate's cases need no database; the SQL itself is storage's own test. `fail` poses one store failure at one
   step, which is how a destructive call is proven not to run past an audit it could not write. */
class FakeAuditStore final : public core::IAuditStore {
public:
    enum class Step : std::uint8_t { none, open, consume, pending, cancel, find, claim, finish };

    std::vector<core::PendingConfirmation> confirmations;
    std::vector<core::AuditRecord> rows;
    Step fail = Step::none;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::size_t, core::Error>>
    open(core::PendingConfirmation confirmation) override {
        if (fail == Step::open) co_return std::unexpected(failure("open", confirmation.trace_id));
        const auto swept = std::erase_if(confirmations, [&confirmation](const core::PendingConfirmation& row) {
            return row.expires_at <= confirmation.created_at;
        });
        confirmations.push_back(std::move(confirmation));
        co_return swept;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    consume(core::TraceId trace_id, std::string_view nonce, core::UserId actor, core::ChatId chat_id,
            core::ManagementOp op, core::ManagementTarget target, core::Timestamp now) override {
        if (fail == Step::consume) co_return std::unexpected(failure("consume", trace_id));
        for (auto row = confirmations.begin(); row != confirmations.end(); ++row) {
            if (row->nonce != nonce) continue;
            /* The step the nonce was issued for is part of it: another owner, chat, operation or target is not what it
               confirmed. */
            if (row->actor != actor || row->chat_id != chat_id || row->op != op || row->target.kind != target.kind ||
                row->target.id != target.id)
                co_return false;
            if (row->expires_at <= now) co_return false;
            confirmations.erase(row);
            co_return true;
        }
        co_return false;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::PendingConfirmation>, core::Error>>
    pending(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override {
        if (fail == Step::pending) co_return std::unexpected(failure("pending", trace_id));
        for (const auto& row : std::views::reverse(confirmations)) {
            if (row.actor == actor && row.chat_id == chat_id) co_return row;
        }
        co_return std::optional<core::PendingConfirmation>{};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    cancel(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override {
        if (fail == Step::cancel) co_return std::unexpected(failure("cancel", trace_id));
        const auto removed = std::erase_if(confirmations, [actor, chat_id](const core::PendingConfirmation& row) {
            return row.actor == actor && row.chat_id == chat_id;
        });
        co_return removed > 0;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AuditRecord>, core::Error>>
    find(core::TraceId trace_id, std::string_view idempotency_key) override {
        if (fail == Step::find) co_return std::unexpected(failure("find", trace_id));
        co_return lookup(idempotency_key);
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AuditRecord>, core::Error>>
    claim(core::AuditRecord record) override {
        if (fail == Step::claim) co_return std::unexpected(failure("claim", record.trace_id));
        if (auto existing = lookup(record.idempotency_key)) co_return existing;
        rows.push_back(std::move(record));
        co_return std::optional<core::AuditRecord>{};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    finish(core::TraceId trace_id, std::string_view idempotency_key, core::AuditStatus status,
           std::string code) override {
        if (fail == Step::finish) co_return std::unexpected(failure("finish", trace_id));
        for (auto& row : rows) {
            if (row.idempotency_key != idempotency_key) continue;
            row.status = status;
            row.code = std::move(code);
            co_return std::expected<void, core::Error>{};
        }
        co_return std::unexpected(failure("finish", trace_id));
    }

private:
    [[nodiscard]] std::optional<core::AuditRecord> lookup(std::string_view idempotency_key) const {
        for (const auto& row : rows) {
            if (row.idempotency_key == idempotency_key) return row;
        }
        return std::nullopt;
    }

    [[nodiscard]] static core::Error failure(std::string_view what, const core::TraceId& trace_id) {
        return core::Error{core::ErrorCode::management_store_failed, "posed " + std::string{what} + " failure",
                           trace_id};
    }
};

} // namespace aw::smlq_sfw::channel_tg::testing

#endif // CHANNEL_TG_TESTS_FAKES_AUDIT_STORE_HPP
