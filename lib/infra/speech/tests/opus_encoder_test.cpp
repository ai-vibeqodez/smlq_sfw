/** @file opus_encoder_test.cpp the encoder against libopus's own decoder: a note decodes back to the speech that
    went in, at 48 kHz and at the pace asked for; and the container check refuses what a player would not take */

#include "opus_encoder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <ogg/ogg.h>
#include <opus/opus.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::speech {
namespace {

std::vector<std::int16_t> sine(double frequency, std::int32_t rate, std::size_t samples, double amplitude = 8000) {
    std::vector<std::int16_t> pcm;
    pcm.reserve(samples);
    for (std::size_t n = 0; n < samples; ++n) {
        pcm.push_back(static_cast<std::int16_t>(
            std::lround(amplitude * std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(n) / rate))));
    }
    return pcm;
}

/* A container's size as the int libogg's `long` sizes take widened without loss: a note is megabytes at most. */
int ogg_size(const std::string& ogg) {
    return static_cast<int>(ogg.size());
}

/* The whole container into a sync buffer, ready to be read page by page. */
void feed(ogg_sync_state& sync, const std::string& ogg) {
    char* in = ogg_sync_buffer(&sync, ogg_size(ogg));
    REQUIRE(in != nullptr);
    std::ranges::copy(ogg, in);
    ogg_sync_wrote(&sync, ogg_size(ogg));
}

/* What a player gets out of a container: libogg the pages and the packets, libopus the audio. `packets` counts
   the audio packets — the two header packets are checked and skipped. */
struct Decoded {
    std::vector<std::int16_t> samples;
    int packets = 0;
    int seen = 0;
    std::uint16_t pre_skip = 0;
    std::uint8_t channels = 0;
    bool ended = false;
};

Decoded decode(const std::string& ogg) {
    ogg_sync_state sync{};
    REQUIRE(ogg_sync_init(&sync) == 0);
    const std::unique_ptr<ogg_sync_state, decltype(&ogg_sync_clear)> sync_guard{&sync, ogg_sync_clear};
    feed(sync, ogg);

    int error = OPUS_OK;
    const std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)> decoder{
        opus_decoder_create(kOpusRate, 1, &error), opus_decoder_destroy};
    REQUIRE(decoder != nullptr);
    REQUIRE(error == OPUS_OK);

    ogg_stream_state stream{};
    const std::unique_ptr<ogg_stream_state, decltype(&ogg_stream_clear)> stream_guard{&stream, ogg_stream_clear};
    bool stream_ready = false;
    Decoded decoded;
    ogg_page page{};
    while (ogg_sync_pageout(&sync, &page) == 1) {
        if (!stream_ready) {
            REQUIRE(ogg_stream_init(&stream, ogg_page_serialno(&page)) == 0);
            stream_ready = true;
        }
        ogg_stream_pagein(&stream, &page);
        decoded.ended = ogg_page_eos(&page) != 0;
        ogg_packet packet{};
        while (ogg_stream_packetout(&stream, &packet) == 1) {
            ++decoded.seen;
            if (decoded.seen == 1) {
                /* The identification header: one channel, the pre-skip, the 48 kHz input rate. */
                REQUIRE(packet.bytes == 19);
                decoded.channels = packet.packet[9];
                decoded.pre_skip = static_cast<std::uint16_t>(packet.packet[10] | (packet.packet[11] << 8));
                REQUIRE(packet.b_o_s != 0);
            } else if (decoded.seen == 2) {
                REQUIRE(std::memcmp(packet.packet, "OpusTags", 8) == 0);
            } else {
                ++decoded.packets;
                std::array<std::int16_t, 5760> out{};
                const int got = opus_decode(decoder.get(), packet.packet, static_cast<opus_int32>(packet.bytes),
                                            out.data(), static_cast<int>(out.size()), 0);
                REQUIRE(got == static_cast<int>(kOpusFrame));
                decoded.samples.insert(decoded.samples.end(), out.begin(), out.begin() + got);
            }
        }
    }
    return decoded;
}

/* How often the wave rises through zero between two samples: the frequency, counted. */
std::size_t rising_edges(const std::vector<std::int16_t>& samples, std::size_t from, std::size_t to) {
    std::size_t edges = 0;
    for (std::size_t n = from + 1; n < std::min(to, samples.size()); ++n) {
        if (samples.at(n - 1) < 0 && samples.at(n) >= 0) ++edges;
    }
    return edges;
}

/* Where each page starts, by libogg's own page seek. */
std::vector<std::size_t> page_offsets(const std::string& ogg) {
    ogg_sync_state sync{};
    REQUIRE(ogg_sync_init(&sync) == 0);
    const std::unique_ptr<ogg_sync_state, decltype(&ogg_sync_clear)> guard{&sync, ogg_sync_clear};
    feed(sync, ogg);
    std::vector<std::size_t> offsets;
    std::size_t consumed = 0;
    ogg_page page{};
    while (true) {
        const long sought = ogg_sync_pageseek(&sync, &page); // NOLINT(google-runtime-int)
        if (sought == 0) break;
        if (sought > 0) {
            offsets.push_back(consumed);
            consumed += static_cast<std::size_t>(sought);
        } else {
            consumed += static_cast<std::size_t>(-sought);
        }
    }
    return offsets;
}

} // namespace

/* One second of a 440 Hz tone at the service's 22050 Hz is one second of it at 48 kHz: the note decodes to 50
   packets of 20 ms, the tone keeps its pitch, and the container passes its own check. */
TEST_CASE("speech: a note is OGG/Opus that decodes back to the speech that went in", "[speech]") {
    const auto pcm = sine(440, 22050, 22050);
    auto ogg = encode_ogg_opus(pcm, 22050, 1.0);
    REQUIRE(ogg);
    CHECK(ogg->starts_with("OggS"));
    CHECK(check_ogg_opus(*ogg).has_value());

    const auto decoded = decode(*ogg);
    CHECK(decoded.channels == 1);
    CHECK(decoded.pre_skip > 0);
    CHECK(decoded.packets == 50);
    REQUIRE(decoded.samples.size() == 48000);
    /* 440 Hz over eight tenths of a second, within what Opus's lossy coding of a tone allows. */
    const auto edges = rising_edges(decoded.samples, 4800, 43200);
    CHECK(edges > 330);
    CHECK(edges < 375);
    CHECK(decoded.ended);
    /* 24 kbit/s (docs/LLM.md § Speech: the synthesizer): a second of it is a few kilobytes, pages included — under
       half of what the next standard rate would take, and more than a bare header. */
    CHECK(ogg->size() > 1000);
    CHECK(ogg->size() < 8000);
}

/* Speed is the multiple of the recorded pace: the samples are read that many times faster, so twice the pace is
   half the note at twice the pitch, and half the pace is twice the note at half the pitch. */
TEST_CASE("speech: speed is the pace the samples are read at", "[speech]") {
    const auto pcm = sine(440, 22050, 22050);
    SECTION("twice the pace: half a second, 25 packets, 880 Hz") {
        auto ogg = encode_ogg_opus(pcm, 22050, 2.0);
        REQUIRE(ogg);
        const auto decoded = decode(*ogg);
        CHECK(decoded.packets == 25);
        CHECK(decoded.samples.size() == 24000);
        const auto edges = rising_edges(decoded.samples, 4800, 19200);
        CHECK(edges > 245);
        CHECK(edges < 285);
    }
    SECTION("half the pace: two seconds, 100 packets, 220 Hz") {
        auto ogg = encode_ogg_opus(pcm, 22050, 0.5);
        REQUIRE(ogg);
        const auto decoded = decode(*ogg);
        CHECK(decoded.packets == 100);
        CHECK(decoded.samples.size() == 96000);
        const auto edges = rising_edges(decoded.samples, 4800, 91200);
        CHECK(edges > 370);
        CHECK(edges < 425);
    }
    SECTION("the service's own 48 kHz at the recorded pace: the samples pass through") {
        auto ogg = encode_ogg_opus(sine(440, 48000, 48000), 48000, 1.0);
        REQUIRE(ogg);
        const auto decoded = decode(*ogg);
        CHECK(decoded.packets == 50);
        CHECK(decoded.samples.size() == 48000);
        const auto edges = rising_edges(decoded.samples, 4800, 43200);
        CHECK(edges > 330);
        CHECK(edges < 375);
    }
}

TEST_CASE("speech: the encoder refuses no audio and no rate", "[speech]") {
    auto silent = encode_ogg_opus({}, 22050, 1.0);
    REQUIRE_FALSE(silent);
    CHECK(silent.error() == "the service sent no audio");
    auto rateless = encode_ogg_opus(sine(440, 22050, 2205), 0, 1.0);
    REQUIRE_FALSE(rateless);
    CHECK(rateless.error() == "the audio carries no sample rate");
}

/* The check a container passes before it leaves the adapter: each damage a transfer or a bug could do is named. */
TEST_CASE("speech: the container check refuses what a player would not take", "[speech]") {
    const auto ogg = *encode_ogg_opus(sine(440, 22050, 22050), 22050, 1.0);
    CHECK(check_ogg_opus(ogg).has_value());

    auto cut = ogg;
    cut.resize(cut.size() - 5);
    CHECK(check_ogg_opus(cut).error() == "a page body is truncated");
    CHECK(check_ogg_opus("").error() == "there is no audio after the two header pages");
    CHECK(check_ogg_opus("this is not an OGG file at all, whatever follows").error() ==
          "a page does not open with the OggS capture pattern");

    /* One flipped byte in the audio: the page's checksum no longer matches. */
    const auto middle = ogg.size() / 2;
    auto flipped = ogg;
    flipped.at(middle) = static_cast<char>(flipped.at(middle) ^ 0x01);
    CHECK(check_ogg_opus(flipped).error() == "a page's checksum does not match its bytes");

    /* The last page without its end-of-stream flag, re-signed so only the flag is wrong. */
    const auto offsets = page_offsets(ogg);
    REQUIRE(offsets.size() >= 3);
    auto unended = ogg;
    const std::size_t last = offsets.back();
    unended.at(last + 5) = static_cast<char>(unended.at(last + 5) & ~0x04);
    const auto segments = static_cast<std::size_t>(static_cast<unsigned char>(unended.at(last + 26)));
    std::size_t body = 0;
    for (std::size_t i = 0; i < segments; ++i) {
        body += static_cast<unsigned char>(unended.at(last + 27 + i));
    }
    ogg_page page{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    page.header = reinterpret_cast<unsigned char*>(unended.data() + last);
    page.header_len = static_cast<long>(27 + segments); // NOLINT(google-runtime-int)
    page.body = page.header + page.header_len;
    page.body_len = static_cast<long>(body); // NOLINT(google-runtime-int)
    ogg_page_checksum_set(&page);
    CHECK(check_ogg_opus(unended).error() == "the last page is not marked end of stream");
}

} // namespace aw::smlq_sfw::infra::speech
