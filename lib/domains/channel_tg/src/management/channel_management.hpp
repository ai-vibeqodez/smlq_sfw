/** @file channel_management.hpp ChannelManagement — the contact half of IChannelManagement over the session's requests */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_MANAGEMENT_CHANNEL_MANAGEMENT_HPP
#define CHANNEL_TG_SRC_MANAGEMENT_CHANNEL_MANAGEMENT_HPP

#include "management/confirmation_gate.hpp"
#include "queries/pending_queries.hpp"
#include "requests/request_tracker.hpp"

#include "core/channel/management.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <td/telegram/td_api.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::channel_tg {

/* The contact half of the owner-command path (RULE-ACCESS-08, docs/DOMAIN_BOUNDARIES.md): each method is one coroutine
   that sends one bounded TDLib request through the session's send seam, waits for its answer in the session's slot
   table, and turns it into a core DTO. The writes go through the ConfirmationGate — owner, idempotency key, second
   confirmation, one audit row — and the reads do not, because nothing changes. Nothing here names the channel: the send
   seam is a function the channel fills in, so a test drives this code over the fake client, and a phone number or a
   TDLib object never leaves the class: an answer is a core DTO or a code.
   The block list is the account's own (`setMessageSenderBlockList`), never a list this build keeps; a contact's phone
   number goes into one request and into no log line and no audit row. */
class ChannelManagement final : public core::IChannelManagement {
public:
    /* Registers `request` under `slot` and sends it; false when the session cannot send it, which the read answers without
       waiting. The slot is the session's shared table's, so the answer comes back the way a query's does. */
    using send_fn = std::function<bool(RequestKind kind, const core::TraceId& trace_id, std::uint64_t slot,
                                       td_api::object_ptr<td_api::Function> request)>;
    using clock_fn = std::function<std::chrono::steady_clock::time_point()>;

    /* `slots` is the session's one table of waiting answers, shared with the read side: the receive thread settles a slot
       without caring which half asked, and the channel fails and expires them for both. */
    ChannelManagement(std::shared_ptr<ConfirmationGate> gate, send_fn send, clock_fn clock,
                      std::shared_ptr<PendingQueries> slots);
    ChannelManagement(const ChannelManagement&) = delete;
    ChannelManagement& operator=(const ChannelManagement&) = delete;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ContactInfo, core::Error>>
    get_user(core::TraceId trace_id, core::UserId user_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::channel::ChatInfo, core::Error>>
    get_chat(core::TraceId trace_id, core::ChatId chat_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::ContactInfo>, core::Error>>
    get_contacts(core::TraceId trace_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    add_contact(core::AddContactCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    delete_contacts(core::ManagementCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    import_contacts(core::ImportContactsCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    block(core::ManagementCommand call) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse>
    unblock(core::ManagementCommand call) override;

    /* The session is gone — stopped, or destroyed without a stop: no further request is sent by this half. Its waiting
       slots are the channel's to fail, because both halves wait in the same table. Idempotent. */
    void close();

private:
    /* The one request a method sends: the slot first, so an answer that beats the suspension is stored rather than seen
       as an answer to nothing, then the send seam. A failure is the operation's own code — a write's `channel_send_fail`
       rather than the shared table's read-only one — and carries no log line: the method that asked logs once. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<PendingQueries::Answer>
    request(RequestKind kind, core::TraceId trace_id, td_api::object_ptr<td_api::Function> function);

    /* The send seam, under the gate close() closes: the coroutine side runs on the pool and close() on the thread that
       stops the channel, so neither may call a transport the other has already dropped. */
    [[nodiscard]] bool send(RequestKind kind, const core::TraceId& trace_id, std::uint64_t slot,
                            td_api::object_ptr<td_api::Function> function);

    /* ----- the operations themselves, each one bounded request: no log — the gate answers for a write, the read's own
       method logs once ----- */

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    add(core::TraceId trace_id, core::UserId user_id, core::ContactDraft contact);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> remove(core::TraceId trace_id,
                                                                                           core::UserId user_id);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    import(core::TraceId trace_id, std::vector<core::ContactDraft> contacts);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    set_blocked(core::TraceId trace_id, core::UserId user_id, bool blocked);

    std::shared_ptr<ConfirmationGate> gate_;
    std::shared_ptr<PendingQueries> slots_;
    /* Guards transport_: read on every send, cleared once by close(). */
    mutable std::mutex gate_mutex_;
    send_fn transport_;
    clock_fn clock_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_MANAGEMENT_CHANNEL_MANAGEMENT_HPP
