/** @file outbound_voice.hpp The voice note a command carries: checked against the cap, written to the session's private
    outbox for TDLib to upload, and removed once the send is over — decides, never logs */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_OUTBOUND_VOICE_HPP
#define CHANNEL_TG_SRC_OUTBOUND_VOICE_HPP

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::channel_tg {

/* Why TgChannel refused a voice command. The channel logs and counts by this value: the check decides, never
reports. */
enum class VoiceRejection : std::uint8_t { empty, too_large, unwritable };

/* The two checks send_voice() makes before anything is written or asked of TDLib, in the order it makes them: the
command carries a note at all, and it is at most `max_bytes` — `media.max_file_bytes`, the cap a voice note is
admitted under on the way in and so the one it leaves under. The answer is its size: the number the send's outcome
counts in `generated_media_bytes`. Pure, like the photo's. */
[[nodiscard]] std::expected<std::uint64_t, VoiceRejection> check_voice_note(std::string_view audio,
                                                                            std::uint64_t max_bytes);

/* Writes the note under `outbox` — a directory of the session, made owner-only on the first use as the session
directory itself is — under a name of this process's own numbering, and answers the path TDLib's inputFileLocal is
given. The name is never a command's and never a model's: nothing of a request becomes a file name. A disk that cannot
take the note answers `unwritable` and leaves no file behind. */
[[nodiscard]] std::expected<std::filesystem::path, VoiceRejection> write_voice_note(const std::filesystem::path& outbox,
                                                                                    std::string_view audio);

/* Removes the file a note was written to, whatever became of the send. An empty path — a text or a photo, or a note
whose file was never written — and a file already gone are not errors. */
void remove_voice_note(const std::string& note_path);

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_OUTBOUND_VOICE_HPP
