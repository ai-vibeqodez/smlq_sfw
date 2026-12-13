/** @file audit_store.hpp create_audit_store — the management audit and its confirmations over SQLite, one factory */

#ifndef STORAGE_AUDIT_STORE_HPP
#define STORAGE_AUDIT_STORE_HPP

/* The audit shares the conversation's file and not its connection: `open_database` creates, migrates and checks the one
   file, and the store's own connection is what serialises its statements. `channel_tg` takes the `core` interface, so
   this header is the composition root's only sight of the implementation. */

#include "core/error.hpp"
#include "core/storage/audit_store.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <expected>
#include <memory>
#include <string_view>

namespace aw::smlq_sfw::infra::storage {

/* Opens (creating and migrating) the database file and returns the audit store over its own connection. A failure is
   the connection's own — `storage_unavailable` or `memory_schema_error` — logged here. */
[[nodiscard]] std::expected<std::shared_ptr<core::IAuditStore>, core::Error>
create_audit_store(std::string_view db_path, std::shared_ptr<core::ITelemetry> telemetry);

} // namespace aw::smlq_sfw::infra::storage

#endif // STORAGE_AUDIT_STORE_HPP
