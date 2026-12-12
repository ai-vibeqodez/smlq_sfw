/** @file opus_encoder.hpp encode_ogg_opus — mono PCM at the service's rate, resampled to the 48 kHz Opus encodes and
    wrapped in an OGG container — and check_ogg_opus, the check a container passes before it leaves the adapter */

#ifndef INFRA_SPEECH_SRC_OPUS_ENCODER_HPP
#define INFRA_SPEECH_SRC_OPUS_ENCODER_HPP

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::speech {

/* The rate every voice note is encoded at: Opus's own full band, and what Telegram's players read. */
inline constexpr std::int32_t kOpusRate = 48000;
/* The samples in one Opus packet: 20 ms, the length the codec is tuned for. */
inline constexpr std::size_t kOpusFrame = 960;

/* `pcm` — 16-bit mono samples at `rate` Hz — as one OGG/Opus container: resampled to 48 kHz and read `speed` times
   faster than recorded (the sample rate is the only lever on pace an engine with no speed setting leaves, so a faster
   voice is a higher one), cut into 20 ms Opus packets, and wrapped as RFC 7845 asks — the OpusHead page, the OpusTags
   page, then the audio. The reason is the encoder's own, never the audio. Empty audio and a rate that is not positive
   are refused. */
[[nodiscard]] std::expected<std::string, std::string> encode_ogg_opus(std::span<const std::int16_t> pcm,
                                                                      std::int32_t rate, double speed);

/* Whether `ogg` is an OGG Opus file a player takes: every page opens with the capture pattern and carries the version
   0 stream structure, every checksum matches, the pages are in order and of one stream, the first page is the
   beginning of the stream and holds exactly one OpusHead packet, the second holds the OpusTags packet, there is audio
   after them, and the last page is marked end of stream. */
[[nodiscard]] std::expected<void, std::string> check_ogg_opus(std::string_view ogg);

} // namespace aw::smlq_sfw::infra::speech

#endif // INFRA_SPEECH_SRC_OPUS_ENCODER_HPP
