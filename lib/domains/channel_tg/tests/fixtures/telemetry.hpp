/** @file telemetry.hpp RecordingTelemetry — test support, never public */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef CHANNEL_TG_TESTS_FIXTURES_TELEMETRY_HPP
#define CHANNEL_TG_TESTS_FIXTURES_TELEMETRY_HPP

#include "core/telemetry/itelemetry.hpp"

#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace channel_tg_test {

/* Written from the receive, prompt and test threads. Accessors return copies under the lock, so a test may read at
   any time; settle() or stop() is still what makes a snapshot complete. */
struct RecordingTelemetry final : aw::smlq_sfw::core::ITelemetry {
    void set_authorized(bool value) override {
        std::scoped_lock lock(m_);
        auth_.push_back(value);
    }
    void set_connection_state(aw::smlq_sfw::core::ConnectionState s) override {
        std::scoped_lock lock(m_);
        connection_.push_back(s);
    }
    void message_received(aw::smlq_sfw::core::ReceiveStatus s) override {
        std::scoped_lock lock(m_);
        received_.push_back(s);
    }
    void message_sent(aw::smlq_sfw::core::SendStatus s) override {
        std::scoped_lock lock(m_);
        sent_.push_back(s);
    }
    void media_received(aw::smlq_sfw::core::channel::MediaKind kind, aw::smlq_sfw::core::MediaStatus status) override {
        std::scoped_lock lock(m_);
        media_.emplace_back(kind, status);
    }
    /* Generated media that left the process, by kind and in bytes: a photo's delivery reports its file's size. */
    void generated_media_bytes(aw::smlq_sfw::core::GeneratedMediaKind kind, std::uint64_t bytes) override {
        std::scoped_lock lock(m_);
        generated_.emplace_back(kind, bytes);
    }
    [[nodiscard]] std::vector<bool> auth() const {
        std::scoped_lock lock(m_);
        return auth_;
    }
    [[nodiscard]] std::vector<aw::smlq_sfw::core::ConnectionState> connection() const {
        std::scoped_lock lock(m_);
        return connection_;
    }
    [[nodiscard]] std::vector<aw::smlq_sfw::core::ReceiveStatus> received() const {
        std::scoped_lock lock(m_);
        return received_;
    }
    [[nodiscard]] std::vector<aw::smlq_sfw::core::SendStatus> sent() const {
        std::scoped_lock lock(m_);
        return sent_;
    }
    [[nodiscard]] std::vector<std::pair<aw::smlq_sfw::core::channel::MediaKind, aw::smlq_sfw::core::MediaStatus>>
    media() const {
        std::scoped_lock lock(m_);
        return media_;
    }
    [[nodiscard]] std::vector<std::pair<aw::smlq_sfw::core::GeneratedMediaKind, std::uint64_t>> generated() const {
        std::scoped_lock lock(m_);
        return generated_;
    }

private:
    mutable std::mutex m_;
    std::vector<bool> auth_;
    std::vector<aw::smlq_sfw::core::ConnectionState> connection_;
    std::vector<aw::smlq_sfw::core::ReceiveStatus> received_;
    std::vector<aw::smlq_sfw::core::SendStatus> sent_;
    std::vector<std::pair<aw::smlq_sfw::core::channel::MediaKind, aw::smlq_sfw::core::MediaStatus>> media_;
    std::vector<std::pair<aw::smlq_sfw::core::GeneratedMediaKind, std::uint64_t>> generated_;
};

} // namespace channel_tg_test

#endif // CHANNEL_TG_TESTS_FIXTURES_TELEMETRY_HPP
