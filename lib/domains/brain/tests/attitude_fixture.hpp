/** @file attitude_fixture.hpp AttitudeStore — the standing surface of the store, scripted for the cases */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_ATTITUDE_FIXTURE_HPP
#define BRAIN_TESTS_ATTITUDE_FIXTURE_HPP

#include "null_memory_store.hpp"

#include "core/storage/memory_store.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <expected>
#include <optional>

namespace aw::smlq_sfw::brain::testing {

/* `row` is what a read answers and what a successful write keeps, the two failures are the store's error paths and
   `writes` is what the engine wrote. */
struct AttitudeStore final : NullMemoryStore {
    std::optional<core::AttitudeRecord> row;
    std::optional<core::ErrorCode> read_fail;
    std::optional<core::ErrorCode> write_fail;
    int writes = 0;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AttitudeRecord>, core::Error>>
    attitude(core::TraceId trace_id, core::ChatId) override {
        if (read_fail) {
            co_return std::unexpected(core::Error{*read_fail, "scripted attitude read failure", trace_id});
        }
        co_return row;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_attitude(core::TraceId trace_id, core::AttitudeRecord record) override {
        if (write_fail) {
            co_return std::unexpected(core::Error{*write_fail, "scripted attitude write failure", trace_id});
        }
        ++writes;
        row = record;
        co_return std::expected<void, core::Error>{};
    }
};

} // namespace aw::smlq_sfw::brain::testing

#endif // BRAIN_TESTS_ATTITUDE_FIXTURE_HPP
