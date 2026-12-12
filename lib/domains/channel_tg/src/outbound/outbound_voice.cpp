/** @file outbound_voice.cpp The voice note a command carries: checked against the cap, written to the session's private
    outbox for TDLib to upload, and removed once the send is over — decides, never logs */

#include "outbound/outbound_voice.hpp"

#include "platform/private_dir.hpp"

#include <fmt/format.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <system_error>

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace fs = std::filesystem;

} // namespace

std::expected<std::uint64_t, VoiceRejection> check_voice_note(std::string_view audio, std::uint64_t max_bytes) {
    if (audio.empty()) return std::unexpected(VoiceRejection::empty);
    const auto size = static_cast<std::uint64_t>(audio.size());
    if (size > max_bytes) return std::unexpected(VoiceRejection::too_large);
    return size;
}

std::expected<std::filesystem::path, VoiceRejection> write_voice_note(const fs::path& outbox, std::string_view audio) {
    if (!platform::ensure_private_directory(outbox)) return std::unexpected(VoiceRejection::unwritable);
    /* ponytail: a run killed mid-upload leaves its note in the outbox — sweep the directory at open if crashes ever accumulate them */
    static std::atomic<std::uint64_t> next{1};
    auto path = outbox / fmt::format("voice-{:08x}.opus", next.fetch_add(1, std::memory_order_relaxed));
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return std::unexpected(VoiceRejection::unwritable);
        out.write(audio.data(), static_cast<std::streamsize>(audio.size()));
        /* The close flushes: a disk that filled up reports it here and not from a destructor. */
        out.close();
        if (out.fail()) {
            remove_voice_note(path.string());
            return std::unexpected(VoiceRejection::unwritable);
        }
    }
    return path;
}

void remove_voice_note(const std::string& note_path) {
    if (note_path.empty()) return;
    /* The error-code overload: a note already gone, or a path that cannot be stat'ed, is not an error here. */
    std::error_code ignored;
    fs::remove(note_path, ignored);
}

} // namespace aw::smlq_sfw::channel_tg
