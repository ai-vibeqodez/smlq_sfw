/** @file test_outbound_policy.cpp Unit pins for the pure outbound units: the decision, the photo file's checks, the
    arithmetic and the cut.
    No channel, bus or TDLib here — the integration cases in test_outbound.cpp drive the same code through the real
    send() and assert its log lines; these pin the units on their own, at boundaries the integration path reaches
    only with a fixture. */

#include "outbound/outbound_photo.hpp"
#include "outbound/outbound_policy.hpp"
#include "outbound/outbound_text.hpp"
#include "limits/token_bucket.hpp"

#include "fixtures/scratch_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace {

namespace ctg = aw::smlq_sfw::channel_tg;
using aw::smlq_sfw::core::RateLimit;
using aw::smlq_sfw::core::channel::Attachment;
using aw::smlq_sfw::core::channel::MediaKind;
using aw::smlq_sfw::core::channel::OutgoingMessage;
using channel_tg_test::ScratchDir;

constexpr auto kT0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds{1'000};
constexpr std::string_view kAstral = "\xF0\x9F\x98\x80"; /* U+1F600, four bytes, two UTF-16 units */

std::string emoji_run(std::size_t count) {
    std::string text;
    for (std::size_t i = 0; i < count; ++i)
        text += kAstral;
    return text;
}

} // namespace

/* ---- validate_outbound: the three checks and their order ---- */

TEST_CASE("outbound_policy: an empty text is rejected first, before attachments and authorization",
          "[channel_tg][unit][RULE-CONTENT-01][E2E-LLM-10]") {
    OutgoingMessage m;
    m.attachments.push_back(Attachment{.kind = MediaKind::photo, .unique_id = {}, .data = "/tmp/cat.jpg"});
    /* Both flags set so the first check wins on its own: the empty text is refused whatever else is true. */
    REQUIRE(ctg::validate_outbound(m, false) == ctg::SendRejection::empty_text);
    REQUIRE(ctg::validate_outbound(m, true) == ctg::SendRejection::empty_text);
}

TEST_CASE("outbound_policy: attachments are rejected second, before authorization",
          "[channel_tg][unit][RULE-CONTENT-02][E2E-LLM-11]") {
    OutgoingMessage m;
    m.text = "look";
    m.attachments.push_back(Attachment{.kind = MediaKind::photo, .unique_id = {}, .data = "/tmp/cat.jpg"});
    REQUIRE(ctg::validate_outbound(m, false) == ctg::SendRejection::attachments);
    REQUIRE(ctg::validate_outbound(m, true) == ctg::SendRejection::attachments);
}

TEST_CASE("outbound_policy: a send to an unauthorized channel is refused, an authorized one passes",
          "[channel_tg][unit][RULE-CONTENT-04]") {
    OutgoingMessage m;
    m.text = "hi";
    REQUIRE(ctg::validate_outbound(m, false) == ctg::SendRejection::not_authorized);
    REQUIRE_FALSE(ctg::validate_outbound(m, true).has_value());
}

/* ---- TokenBucket: the arithmetic every RATE bucket stands on (the RATE section's "every bucket" sentence) ---- */

TEST_CASE("token_bucket: the burst is available at once and the next acquire reports the wait", "[channel_tg][unit]") {
    const RateLimit limit{.burst = 3.0, .refill_per_sec = 2.0};
    ctg::TokenBucket bucket(limit, kT0);
    for (int i = 0; i < 3; ++i)
        REQUIRE_FALSE(bucket.try_acquire(kT0).has_value());
    /* Empty: one token at 2 tokens/s is 500ms, and the bucket adds one so a zero wait is never reported. */
    REQUIRE(bucket.try_acquire(kT0) == std::chrono::milliseconds{501});
}

TEST_CASE("token_bucket: tokens refill with elapsed time and are capped at the burst", "[channel_tg][unit]") {
    const RateLimit limit{.burst = 3.0, .refill_per_sec = 2.0};
    ctg::TokenBucket bucket(limit, kT0);
    /* Drain the burst: three go through at the same instant, the fourth reports the wait. */
    for (int i = 0; i < 3; ++i)
        REQUIRE_FALSE(bucket.try_acquire(kT0).has_value());
    REQUIRE(bucket.try_acquire(kT0) == std::chrono::milliseconds{501});
    /* Half a second at 2 tokens/s refills exactly one token: it goes through and the bucket is empty again; at the
       same instant nothing more has arrived, so the whole missing token is the wait again. */
    REQUIRE_FALSE(bucket.try_acquire(kT0 + std::chrono::milliseconds{500}).has_value());
    REQUIRE(bucket.try_acquire(kT0 + std::chrono::milliseconds{500}) == std::chrono::milliseconds{501});
    /* Two seconds later the bucket is back at the burst: three more go through, the fourth is refused. */
    for (int i = 0; i < 3; ++i)
        REQUIRE_FALSE(bucket.try_acquire(kT0 + std::chrono::seconds{2}).has_value());
    REQUIRE(bucket.try_acquire(kT0 + std::chrono::seconds{2}) == std::chrono::milliseconds{501});
}

TEST_CASE("token_bucket: a zero refill rate never refills and reports the longest wait", "[channel_tg][unit]") {
    const RateLimit limit{.burst = 1.0, .refill_per_sec = 0.0};
    ctg::TokenBucket bucket(limit, kT0);
    REQUIRE_FALSE(bucket.try_acquire(kT0).has_value());
    REQUIRE(bucket.try_acquire(kT0 + std::chrono::hours{1}) == std::chrono::milliseconds::max());
}

/* ---- split_message_text: the 4096 boundary and the astral cut ---- */

TEST_CASE("outbound_text: a text of exactly the limit is one part, and so is the empty text",
          "[channel_tg][unit][RULE-CONTENT-03]") {
    REQUIRE(ctg::split_message_text(std::string(ctg::kMaxMessageTextLength, 'a')).size() == 1);
    const auto empty = ctg::split_message_text("");
    REQUIRE(empty.size() == 1);
    REQUIRE(empty.front().empty());
}

TEST_CASE("outbound_text: one over the limit is two parts cut at 4096 units", "[channel_tg][unit][RULE-CONTENT-03]") {
    const auto parts = ctg::split_message_text(std::string(ctg::kMaxMessageTextLength + 1, 'a'));
    REQUIRE(parts.size() == 2);
    REQUIRE(parts.at(0).size() == ctg::kMaxMessageTextLength);
    REQUIRE(parts.at(1) == "a");
}

TEST_CASE("outbound_text: an astral character straddling the boundary is never split: the cut comes earlier",
          "[channel_tg][unit][RULE-CONTENT-03]") {
    /* 4095 ASCII + one emoji = 4097 UTF-16 units: the emoji does not fit in the first part, so the first part is
       the 4095 ASCII and the emoji opens the second. */
    const std::string text = std::string(ctg::kMaxMessageTextLength - 1, 'a') + std::string(kAstral);
    const auto parts = ctg::split_message_text(text);
    REQUIRE(parts.size() == 2);
    REQUIRE(parts.at(0).size() == ctg::kMaxMessageTextLength - 1);
    REQUIRE(parts.at(1) == kAstral);
}

TEST_CASE("outbound_text: the limit is counted in UTF-16 units, so 2048 emoji are one part and 2049 are two",
          "[channel_tg][unit][RULE-CONTENT-03][E2E-LLM-12]") {
    REQUIRE(ctg::split_message_text(emoji_run(2048)).size() == 1);
    const auto over = ctg::split_message_text(emoji_run(2049));
    REQUIRE(over.size() == 2);
    REQUIRE(over.at(0).size() == 2048 * 4);
    REQUIRE(over.at(1) == kAstral);
}

TEST_CASE("outbound_text: a two-byte character at the limit is carried whole in one part",
          "[channel_tg][unit][RULE-CONTENT-03]") {
    /* U+00E9 is two bytes and one UTF-16 unit: 4095 'a' + it is exactly the limit. */
    const std::string text = std::string(ctg::kMaxMessageTextLength - 1, 'a') + "\xC3\xA9";
    const auto parts = ctg::split_message_text(text);
    REQUIRE(parts.size() == 1);
    REQUIRE(parts.at(0) == text);
}

/* ---- validate_photo_file: the file a photo command names ---- */

TEST_CASE("outbound_photo: a file at the cap is taken with its size, and one byte over is refused",
          "[channel_tg][unit]") {
    const ScratchDir dir{"smlq_channel_tg_photo_policy"};
    const auto file = dir.write("photo.png", 16);
    REQUIRE(ctg::validate_photo_file(file.string(), 16) == std::uint64_t{16});
    REQUIRE(ctg::validate_photo_file(file.string(), 15) == std::unexpected{ctg::PhotoRejection::too_large});
}

TEST_CASE("outbound_photo: no path, a missing file and a directory are each refused by the check that fails first",
          "[channel_tg][unit]") {
    const ScratchDir dir{"smlq_channel_tg_photo_policy"};
    REQUIRE(ctg::validate_photo_file("", 16) == std::unexpected{ctg::PhotoRejection::no_path});
    REQUIRE(ctg::validate_photo_file(dir.missing("never-written.png"), 16) ==
            std::unexpected{ctg::PhotoRejection::missing_file});
    REQUIRE(ctg::validate_photo_file(dir.dir(), 16) == std::unexpected{ctg::PhotoRejection::not_a_regular_file});
}
