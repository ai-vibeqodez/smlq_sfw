/** @file metrics_release.cpp The release's four families — bus handler failures, active chats, the conversation
    database's bytes and the last verified backup's instant — and the active-chat gauge's refresh */

/* Split from metrics.cpp by the 500-line ceiling, like the other feature families: the release's observability is one
   responsibility, apart from the registry and from the calls a domain makes. */

#include "metrics_impl.hpp"

#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/registry.h>

#include <chrono>
#include <mutex>
#include <utility>

namespace aw::smlq_sfw::telemetry {

namespace {

/* "Active" is a chat that had an accepted message in the last 24 hours. The window is a contract number, not a
   setting: the dashboard and docs/RUNTIME.md name it, and a change is a deliberate change of the SLO. */
constexpr std::chrono::hours kActiveChatWindow{24};

} // namespace

void Telemetry::build_release_families(Impl& impl) {
    /* A handler that throws is one event lost; the bus already logs the Error. The counter makes recurrence visible,
       and the family carries no label because the handler, event and payload are not metric dimensions. */
    impl.bus_handler_failures = &prometheus::BuildCounter()
                                     .Name("bus_handler_failures_total")
                                     .Help("Event-bus handler exceptions: the event was lost and the bus logged it")
                                     .Register(*impl.registry)
                                     .Add({});
    /* Chats with an accepted message in the last 24 hours. The chat ids live only in impl's in-memory set; the series
       is one unlabelled gauge. */
    impl.active_chats_gauge = &prometheus::BuildGauge()
                                   .Name("active_chats")
                                   .Help("Chats with an accepted message in the last 24 hours; no chat id is a label")
                                   .Register(*impl.registry)
                                   .Add({});
    /* The database and its WAL: what the storage sampler measures, not a filesystem path or a row's text. */
    impl.storage_bytes = &prometheus::BuildGauge()
                              .Name("storage_size_bytes")
                              .Help("Bytes the conversation database and its WAL occupy on disk, sampled every minute")
                              .Register(*impl.registry)
                              .Add({});
    /* The newest verified backup's write time; 0 means none. The dashboard computes its age against time(). */
    impl.backup_last_success = &prometheus::BuildGauge()
                                    .Name("backup_last_success_timestamp_seconds")
                                    .Help("Unix time of the newest verified conversation backup, 0 = none yet")
                                    .Register(*impl.registry)
                                    .Add({});
}

void Telemetry::chat_active(core::ChatId chat_id) {
    if (chat_id == 0) return;
    const auto now = std::chrono::system_clock::now();
    {
        std::scoped_lock lock(impl_->active_chats_mutex);
        impl_->active_chats_seen[chat_id] = now;
    }
    refresh_active_chats();
}

void Telemetry::refresh_active_chats() const {
    const auto now = std::chrono::system_clock::now();
    std::scoped_lock lock(impl_->active_chats_mutex);
    std::erase_if(impl_->active_chats_seen,
                  [now](const auto& entry) { return now - entry.second >= kActiveChatWindow; });
    impl_->active_chats_gauge->Set(static_cast<double>(impl_->active_chats_seen.size()));
}

void Telemetry::bus_handler_failure() {
    impl_->bus_handler_failures->Increment();
}

void Telemetry::set_storage_bytes(std::uint64_t bytes) {
    impl_->storage_bytes->Set(static_cast<double>(bytes));
}

void Telemetry::set_backup_last_success(core::Timestamp at) {
    impl_->backup_last_success->Set(std::chrono::duration<double>(at.time_since_epoch()).count());
}

} // namespace aw::smlq_sfw::telemetry
