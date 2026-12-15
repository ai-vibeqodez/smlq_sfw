/** @file 016_provider_usage.hpp Provider caps' daily usage: one durable total per provider and UTC day */

#ifndef STORAGE_MIGRATIONS_016_PROVIDER_USAGE_HPP
#define STORAGE_MIGRATIONS_016_PROVIDER_USAGE_HPP

#include "migrations/migration.hpp"

namespace aw::smlq_sfw::infra::storage::migrations {

/* The add is atomic in one statement, keyed by the provider's configured name and the UTC day the injected clock
   named. The four counters are additive; a restart reads the same row, so a budget does not reset with the process.
   There is no column for a key, an endpoint, a prompt, a reply or an error. */
inline constexpr Migration kProviderUsage{
    .name = "provider_usage",
    .up = R"sql(
CREATE TABLE provider_usage (
  provider TEXT NOT NULL,
  day TEXT NOT NULL,
  prompt_tokens INTEGER NOT NULL,
  completion_tokens INTEGER NOT NULL,
  embedding_tokens INTEGER NOT NULL,
  cost_micros INTEGER NOT NULL,
  PRIMARY KEY(provider, day)
);
)sql",
    .down = R"sql(
DROP TABLE provider_usage;
)sql",
};

} // namespace aw::smlq_sfw::infra::storage::migrations

#endif // STORAGE_MIGRATIONS_016_PROVIDER_USAGE_HPP
