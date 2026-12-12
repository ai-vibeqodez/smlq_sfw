/** @file opus_encoder.cpp The resampler and the Opus packets wrapped as RFC 7845 asks, and the page walk that
    checks a container before it leaves the adapter */

#include "opus_encoder.hpp"

#include <fmt/format.h>

#include <ogg/ogg.h>
#include <opus/opus.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::speech {

namespace {

/* Speech at 24 kbit/s is clear enough for a messenger note and keeps a minute of it under 200 kB. */
constexpr opus_int32 kBitrate = 24'000;
/* The most bytes one Opus packet takes, whatever the frame and the bitrate. */
constexpr std::size_t kMaxPacket = 1275;

using Encoder = std::unique_ptr<OpusEncoder, decltype(&opus_encoder_destroy)>;
using Stream = std::unique_ptr<ogg_stream_state, decltype(&ogg_stream_clear)>;

/* The stream's serial number: one logical stream per note, so a constant is as unique as it needs to be. */
constexpr int kSerial = 1;

/* The pages libogg hands back are raw byte pointers with lengths: the one place the encoder reads a buffer as
   `char` for a string that takes it. */
void append_page(std::string& out, const ogg_page& page) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto* header = reinterpret_cast<const char*>(page.header);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto* body = reinterpret_cast<const char*>(page.body);
    out.append(header, static_cast<std::size_t>(page.header_len));
    out.append(body, static_cast<std::size_t>(page.body_len));
}

/* One packet into the stream, and every page it completed into `out`. */
std::expected<void, std::string> put(std::string& out, ogg_stream_state& stream, ogg_packet& packet) {
    if (ogg_stream_packetin(&stream, &packet) != 0) {
        return std::unexpected("ogg: the stream refused a packet");
    }
    ogg_page page{};
    while (ogg_stream_pageout(&stream, &page) != 0)
        append_page(out, page);
    return {};
}

/* A packet that stands alone on its page: the two headers must. */
std::expected<void, std::string> put_alone(std::string& out, ogg_stream_state& stream, ogg_packet& packet) {
    if (auto done = put(out, stream, packet); !done) return done;
    ogg_page page{};
    while (ogg_stream_flush(&stream, &page) != 0)
        append_page(out, page);
    return {};
}

/* One packet over a buffer that outlives it. libogg's byte counts are `long` and its counters 64-bit: its types,
   not this file's. */
ogg_packet packet_of(unsigned char* bytes, std::size_t size, std::int64_t number, std::int64_t granule, bool last) {
    ogg_packet packet{};
    packet.packet = bytes;
    packet.bytes = static_cast<long>(size); // NOLINT(google-runtime-int)
    packet.packetno = static_cast<ogg_int64_t>(number);
    packet.granulepos = static_cast<ogg_int64_t>(granule);
    packet.e_o_s = last ? 1 : 0;
    return packet;
}

/* The two little-endian widths RFC 7845 fixes for the headers, written into a buffer with room for them. */
void put_u16(unsigned char* to, std::uint16_t value) {
    to[0] = static_cast<unsigned char>(value & 0xffU);
    to[1] = static_cast<unsigned char>((value >> 8U) & 0xffU);
}

void put_u32(unsigned char* to, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        to[shift / 8] = static_cast<unsigned char>((value >> shift) & 0xffU);
    }
}

/* `pcm` at 48 kHz: each output sample is taken `step` input samples after the one before, `step` being the input
   rate over the output rate, times the speed — a faster voice reads its input down sooner — and the two neighbours
   it falls between are interpolated linearly. */
std::vector<std::int16_t> resample(std::span<const std::int16_t> pcm, std::int32_t rate, double speed) {
    const double step = static_cast<double>(rate) * speed / static_cast<double>(kOpusRate);
    const auto count = static_cast<std::size_t>(static_cast<double>(pcm.size() - 1) / step) + 1;
    if (step == 1.0) return {pcm.begin(), pcm.end()};

    /* ponytail: linear resampling sets the pace and shifts the pitch with it — libspeexdsp, when a pace is asked for */
    std::vector<std::int16_t> out;
    out.reserve(count + kOpusFrame);
    for (std::size_t n = 0; n < count; ++n) {
        const double position = static_cast<double>(n) * step;
        /* Both indices are inside `pcm`: `left` is below the last input sample by the way `count` was taken, and
           `right` is clamped to it. */
        const auto left = static_cast<std::size_t>(position);
        const auto right = std::min(left + 1, pcm.size() - 1);
        const double between = position - static_cast<double>(left);
        // NOLINTBEGIN(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        const auto first = static_cast<double>(pcm[left]);
        const auto second = static_cast<double>(pcm[right]);
        // NOLINTEND(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        const double value = first + ((second - first) * between);
        out.push_back(static_cast<std::int16_t>(std::clamp(std::lround(value), -32768L, 32767L)));
    }
    return out;
}

} // namespace

std::expected<std::string, std::string> encode_ogg_opus(std::span<const std::int16_t> pcm, std::int32_t rate,
                                                        double speed) {
    if (pcm.empty()) return std::unexpected("the service sent no audio");
    if (rate <= 0) return std::unexpected("the audio carries no sample rate");

    std::string out;
    auto samples = resample(pcm, rate, speed);
    /* The encoder takes whole frames, so the last one is closed with silence. */
    const auto remainder = samples.size() % kOpusFrame;
    if (remainder != 0) samples.resize(samples.size() + kOpusFrame - remainder, std::int16_t{0});

    int error = OPUS_OK;
    Encoder encoder{opus_encoder_create(kOpusRate, 1, OPUS_APPLICATION_VOIP, &error), opus_encoder_destroy};
    if (!encoder || error != OPUS_OK) return std::unexpected(fmt::format("opus: {}", opus_strerror(error)));
    /* The ctl calls are variadic, as libopus declares them. */
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(kBitrate));
    opus_int32 lookahead = 0;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    opus_encoder_ctl(encoder.get(), OPUS_GET_LOOKAHEAD(&lookahead));

    ogg_stream_state state{};
    if (ogg_stream_init(&state, kSerial) != 0) return std::unexpected("ogg: the stream could not be made");
    Stream stream{&state, &ogg_stream_clear};

    /* Page one: the identification header alone — version 1, one channel, the encoder's pre-skip in output samples,
       the input rate, no output gain and the mono mapping family. */
    std::array<unsigned char, 19> head{'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    put_u16(head.data() + 10, static_cast<std::uint16_t>(lookahead));
    put_u32(head.data() + 12, static_cast<std::uint32_t>(kOpusRate));
    ogg_packet identification = packet_of(head.data(), head.size(), 0, 0, false);
    identification.b_o_s = 1;
    if (auto done = put_alone(out, state, identification); !done) return std::unexpected(done.error());

    /* Page two: the comment header alone — the encoder's own version as the vendor, and no user comment, since
       the text of a note is nobody's business but the husband's. */
    const char* vendor_text = opus_get_version_string();
    const std::string vendor(vendor_text != nullptr ? vendor_text : "");
    std::vector<unsigned char> tags(16 + vendor.size());
    std::memcpy(tags.data(), "OpusTags", 8);
    put_u32(tags.data() + 8, static_cast<std::uint32_t>(vendor.size()));
    std::memcpy(tags.data() + 12, vendor.data(), vendor.size());
    put_u32(tags.data() + 12 + vendor.size(), 0);
    ogg_packet comments = packet_of(tags.data(), tags.size(), 1, 0, false);
    if (auto done = put_alone(out, state, comments); !done) return std::unexpected(done.error());

    /* The audio: one 20 ms packet at a time, each page's granule the samples encoded so far, the last packet closing
       the stream. */
    std::vector<unsigned char> buffer(kMaxPacket);
    std::int64_t granule = 0;
    std::int64_t number = 2;
    for (std::size_t offset = 0; offset < samples.size(); offset += kOpusFrame) {
        const int bytes = opus_encode(encoder.get(), samples.data() + offset, static_cast<int>(kOpusFrame),
                                      buffer.data(), static_cast<opus_int32>(buffer.size()));
        if (bytes < 0) return std::unexpected(fmt::format("opus: {}", opus_strerror(bytes)));
        granule += static_cast<std::int64_t>(kOpusFrame);
        const bool last = offset + kOpusFrame == samples.size();
        ogg_packet audio = packet_of(buffer.data(), static_cast<std::size_t>(bytes), number, granule, last);
        if (auto done = put(out, state, audio); !done) return std::unexpected(done.error());
        ++number;
    }
    ogg_page page{};
    while (ogg_stream_flush(&state, &page) != 0)
        append_page(out, page);
    return out;
}

std::expected<void, std::string> check_ogg_opus(std::string_view ogg) {
    std::size_t offset = 0;
    int index = 0;
    int serial = 0;
    bool ended = false;
    while (offset < ogg.size()) {
        if (ogg.size() - offset < 27) return std::unexpected("a page header is truncated");
        /* The page as libogg sees it, copied once: the page and the re-signed verification are both libogg's
           non-const `unsigned char*`, without casting a view's constness away. */
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        const auto* bytes = reinterpret_cast<const unsigned char*>(ogg.data() + offset);
        if (std::memcmp(bytes, "OggS", 4) != 0) {
            return std::unexpected("a page does not open with the OggS capture pattern");
        }
        if (bytes[4] != 0) return std::unexpected("the stream structure version is not 0");
        const auto segments = static_cast<std::size_t>(bytes[26]);
        if (ogg.size() - offset < 27 + segments) return std::unexpected("a page's segment table is truncated");
        std::size_t body = 0;
        for (std::size_t i = 0; i < segments; ++i)
            body += bytes[27 + i];
        const std::size_t header_size = 27 + segments;
        if (ogg.size() - offset < header_size + body) return std::unexpected("a page body is truncated");

        std::vector<unsigned char> copy(bytes, bytes + header_size + body);
        ogg_page page{};
        page.header = copy.data();
        page.header_len = static_cast<long>(header_size); // NOLINT(google-runtime-int)
        page.body = copy.data() + header_size;
        page.body_len = static_cast<long>(body); // NOLINT(google-runtime-int)
        /* The checksum is recomputed over a second handle to the same bytes, since the library writes its result
           into the page it is given. */
        ogg_page verify = page;
        ogg_page_checksum_set(&verify);
        if (std::memcmp(copy.data() + 22, bytes + 22, 4) != 0) {
            return std::unexpected("a page's checksum does not match its bytes");
        }
        if (ogg_page_pageno(&page) != index) return std::unexpected("the pages are out of order");
        if (index == 0) {
            if (ogg_page_bos(&page) == 0) return std::unexpected("the first page is not the beginning of the stream");
            serial = ogg_page_serialno(&page);
            if (page.body_len != 19 || std::memcmp(page.body, "OpusHead", 8) != 0) {
                return std::unexpected("the first page does not hold exactly one OpusHead packet");
            }
        } else {
            if (ogg_page_serialno(&page) != serial) return std::unexpected("the pages belong to more than one stream");
            if (index == 1 && (page.body_len < 8 || std::memcmp(page.body, "OpusTags", 8) != 0)) {
                return std::unexpected("the second page does not open with the OpusTags packet");
            }
        }
        ended = ogg_page_eos(&page) != 0;
        offset += header_size + body;
        ++index;
    }
    if (index < 3) return std::unexpected("there is no audio after the two header pages");
    if (!ended) return std::unexpected("the last page is not marked end of stream");
    return {};
}

} // namespace aw::smlq_sfw::infra::speech
