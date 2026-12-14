/** @file test_inbound_policy.cpp Unit pins for the inbound policy: the drop reasons in the filter's fixed order, each
    reached by facts that pass every earlier check and fail exactly one, the strict backlog comparison, and the two
    media branches' own order. No TDLib, channel, bus or clock here: test_inbound_filter.cpp and test_inbound_media.cpp
    drive the same decide() through the real update path and asserts the log lines. */

#include "inbound/inbound_policy.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>

namespace {

namespace ctg = aw::smlq_sfw::channel_tg;
namespace core = aw::smlq_sfw::core;
using ctg::ChatKind;
using ctg::decide;
using ctg::DropReason;
using ctg::FilterRules;
using ctg::InboundFacts;
using ctg::SenderKind;

constexpr std::int64_t kBoundary = 1000;

/* The media section as an operator configures it: a transcriber named, vision on and the two documented caps. */
constexpr std::uint64_t kMaxFileBytes = std::uint64_t{20} * 1024U * 1024U;

FilterRules filter_rules() {
    return {.answer_groups = false,
            .transcriber = true,
            .max_file_bytes = kMaxFileBytes,
            .voice_max_seconds = 300,
            .vision = true,
            .analyse_contacts = false,
            .max_image_bytes = kMaxFileBytes};
}

/* The message that passes every check: a text from the admitted husband in a private chat, dated at the boundary,
    never seen. */
InboundFacts passing_facts() {
    return {.is_outgoing = false,
            .is_self = false,
            .chat_kind = ChatKind::private_chat,
            .user_sender = true,
            .sender_kind = SenderKind::regular,
            .admitted = true,
            .has_text = true,
            .backlog_boundary = kBoundary,
            .date = kBoundary,
            .duplicate = false};
}

/* The voice note the facts carry. Every caller builds its facts with passing_voice(), which sets it. */
[[nodiscard]] core::channel::Attachment& carried_note(InboundFacts& facts) {
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — passing_voice() always sets the attachment
    return *facts.media;
}

/* The same message spoken: no text, a voice note from the husband, a second long and a kilobyte. */
InboundFacts passing_voice() {
    auto facts = passing_facts();
    facts.has_text = false;
    facts.husband = true;
    facts.media = core::channel::Attachment{.kind = core::channel::MediaKind::voice,
                                            .file_id = 7,
                                            .unique_id = "unique-7",
                                            .size_bytes = 1024,
                                            .duration_seconds = 1,
                                            .data = {}};
    return facts;
}

/* The same message as a photo: no text, an image from the husband, a kilobyte. Every image section builds its facts
   with passing_image(), which sets it. */
InboundFacts passing_image() {
    auto facts = passing_voice();
    carried_note(facts).kind = core::channel::MediaKind::photo;
    carried_note(facts).duration_seconds = 0;
    return facts;
}

/* One way to break the facts per check, in the filter's order: each breaks exactly one check. A triplet writes one
    field (chat_kind: chat_unknown / not_private / group_answering_off; sender_kind: sender_unknown / not_regular),
    which the order section below accounts for. The two media branches' reasons are pinned by their own sections below,
    because they change the facts' shape rather than one field. */
struct Break {
    DropReason reason;
    void (*break_it)(InboundFacts&);
};

constexpr std::array kBreaks{
    Break{DropReason::outgoing, [](InboundFacts& f) { f.is_outgoing = true; }},
    Break{DropReason::self_sent, [](InboundFacts& f) { f.is_self = true; }},
    Break{DropReason::chat_unknown, [](InboundFacts& f) { f.chat_kind = std::nullopt; }},
    Break{DropReason::not_private, [](InboundFacts& f) { f.chat_kind = ChatKind::secret; }},
    Break{DropReason::group_answering_off, [](InboundFacts& f) { f.chat_kind = ChatKind::basic_group; }},
    Break{DropReason::non_user_sender, [](InboundFacts& f) { f.user_sender = false; }},
    Break{DropReason::sender_unknown, [](InboundFacts& f) { f.sender_kind = std::nullopt; }},
    Break{DropReason::not_regular, [](InboundFacts& f) { f.sender_kind = SenderKind::bot; }},
    Break{DropReason::not_admitted, [](InboundFacts& f) { f.admitted = false; }},
    Break{DropReason::non_text, [](InboundFacts& f) { f.has_text = false; }},
    Break{DropReason::before_ready, [](InboundFacts& f) { f.backlog_boundary = std::nullopt; }},
    Break{DropReason::backlog, [](InboundFacts& f) { --f.date; }},
    Break{DropReason::duplicate, [](InboundFacts& f) { f.duplicate = true; }},
};
static_assert(kBreaks.size() == 13);

/* The passing facts with the one check that names `reason` broken. */
InboundFacts broken(DropReason reason) {
    auto facts = passing_facts();
    for (const auto& b : kBreaks) {
        if (b.reason == reason) b.break_it(facts);
    }
    return facts;
}

} // namespace

TEST_CASE("inbound_policy: the first failing check names the drop, in the filter's fixed order",
          "[channel_tg][unit][RULE-CHAT-01][RULE-CHAT-02][RULE-CHAT-03][RULE-CHAT-04][RULE-CHAT-05][RULE-CHAT-06]"
          "[RULE-CHAT-09][RULE-CHAT-10][RULE-CHAT-12][RULE-CHAT-13][RULE-CHAT-14]") {
    const auto rules = filter_rules();

    SECTION("every check passes: nothing to drop") {
        CHECK(decide(passing_facts(), rules) == std::nullopt);
    }
    SECTION("outgoing") {
        CHECK(decide(broken(DropReason::outgoing), rules) == DropReason::outgoing);
    }
    SECTION("self-sent") {
        CHECK(decide(broken(DropReason::self_sent), rules) == DropReason::self_sent);
    }
    SECTION("chat unknown") {
        CHECK(decide(broken(DropReason::chat_unknown), rules) == DropReason::chat_unknown);
    }
    SECTION("not a private chat") {
        CHECK(decide(broken(DropReason::not_private), rules) == DropReason::not_private);
    }
    SECTION("a group with the answering switch off") {
        CHECK(decide(broken(DropReason::group_answering_off), rules) == DropReason::group_answering_off);
    }
    SECTION("non-user sender") {
        CHECK(decide(broken(DropReason::non_user_sender), rules) == DropReason::non_user_sender);
    }
    SECTION("sender unknown") {
        CHECK(decide(broken(DropReason::sender_unknown), rules) == DropReason::sender_unknown);
    }
    SECTION("not a regular user") {
        CHECK(decide(broken(DropReason::not_regular), rules) == DropReason::not_regular);
    }
    SECTION("not admitted") {
        CHECK(decide(broken(DropReason::not_admitted), rules) == DropReason::not_admitted);
    }
    SECTION("non-text") {
        CHECK(decide(broken(DropReason::non_text), rules) == DropReason::non_text);
    }
    SECTION("backlog before the session was ready") {
        CHECK(decide(broken(DropReason::before_ready), rules) == DropReason::before_ready);
    }
    SECTION("backlog") {
        CHECK(decide(broken(DropReason::backlog), rules) == DropReason::backlog);
    }
    SECTION("duplicate") {
        CHECK(decide(broken(DropReason::duplicate), rules) == DropReason::duplicate);
    }

    /* A whole tail of checks broken at once — last-first, so that where two checks read one field (chat_unknown and
       not_private read chat_kind, sender_unknown and not_regular read sender_kind) the first broken check's value is
       the one that stands — and the earliest broken check is the reason, whatever fails after it. */
    SECTION("the first failing check wins, whatever fails after it") {
        std::size_t broken_count = 0;
        for (const auto& first : kBreaks) {
            ++broken_count;
            auto facts = passing_facts();
            for (const auto& later : std::views::reverse(kBreaks)) {
                if (&later >= &first) later.break_it(facts);
            }
            INFO(broken_count << " checks fail; the first one decides");
            CHECK(decide(facts, rules) == first.reason);
        }
    }

    /* The group branch: a group or a channel is a named drop until the operator opens answering, then every later
       check applies to it as it does to a private chat. A secret chat stays out of scope whatever the setting says. */
    SECTION("a group is a named drop while the answering switch is off") {
        auto off = filter_rules();
        for (const auto kind : {ChatKind::basic_group, ChatKind::supergroup}) {
            auto facts = passing_facts();
            facts.chat_kind = kind;
            CHECK(decide(facts, off) == DropReason::group_answering_off);
        }
    }
    SECTION("a group is answered once the operator opened it") {
        auto open = filter_rules();
        open.answer_groups = true;
        for (const auto kind : {ChatKind::basic_group, ChatKind::supergroup}) {
            auto facts = passing_facts();
            facts.chat_kind = kind;
            CHECK(decide(facts, open) == std::nullopt);
        }
    }
    SECTION("a secret chat is not answered whatever the setting says") {
        auto open = filter_rules();
        open.answer_groups = true;
        auto facts = passing_facts();
        facts.chat_kind = ChatKind::secret;
        CHECK(decide(facts, open) == DropReason::not_private);
    }

    /* The two media branches, each in its own order: a message with no text and a voice note, or an image, from the
       husband passes; each later check of a branch is reached by a message that passed the earlier ones. */
    SECTION("a voice note from the husband passes when a transcriber is configured") {
        CHECK(decide(passing_voice(), rules) == std::nullopt);
    }
    SECTION("a contact's voice note is dropped") {
        auto facts = passing_voice();
        facts.husband = false;
        CHECK(decide(facts, rules) == DropReason::media_from_contact);
    }
    SECTION("no transcriber is a name, not an apology") {
        auto facts = passing_voice();
        auto off = filter_rules();
        off.transcriber = false;
        CHECK(decide(facts, off) == DropReason::media_disabled);
    }
    SECTION("a note over the byte cap is dropped") {
        auto facts = passing_voice();
        carried_note(facts).size_bytes = kMaxFileBytes + 1;
        CHECK(decide(facts, rules) == DropReason::media_too_large);
    }
    SECTION("a note at the byte cap passes, one byte over does not") {
        auto facts = passing_voice();
        carried_note(facts).size_bytes = kMaxFileBytes;
        CHECK(decide(facts, rules) == std::nullopt);
        carried_note(facts).size_bytes = kMaxFileBytes + 1;
        CHECK(decide(facts, rules) == DropReason::media_too_large);
    }
    SECTION("a note over the seconds cap is dropped") {
        auto facts = passing_voice();
        carried_note(facts).duration_seconds = 301;
        CHECK(decide(facts, rules) == DropReason::media_too_long);
    }
    SECTION("a note exactly at the seconds cap passes") {
        auto facts = passing_voice();
        carried_note(facts).duration_seconds = 300;
        CHECK(decide(facts, rules) == std::nullopt);
    }
    SECTION("the voice branch is checked before the backlog, as the fixed order says") {
        auto facts = passing_voice();
        carried_note(facts).duration_seconds = 301;
        --facts.date;
        CHECK(decide(facts, rules) == DropReason::media_too_long);
    }
    SECTION("an unknown media kind is carried as unknown and dropped as non-text") {
        auto facts = passing_voice();
        carried_note(facts).kind = core::channel::MediaKind::unknown;
        CHECK(decide(facts, rules) == DropReason::non_text);
        /* A kind core names and no phase reads is the same drop, whichever of them it is. */
        carried_note(facts).kind = core::channel::MediaKind::video;
        CHECK(decide(facts, rules) == DropReason::non_text);
        carried_note(facts).kind = core::channel::MediaKind::document;
        CHECK(decide(facts, rules) == DropReason::non_text);
    }
    SECTION("an image from the husband passes when vision is on, whichever of the three kinds it is") {
        CHECK(decide(passing_image(), rules) == std::nullopt);
        for (const auto kind : {core::channel::MediaKind::sticker, core::channel::MediaKind::video_note}) {
            auto facts = passing_image();
            carried_note(facts).kind = kind;
            CHECK(decide(facts, rules) == std::nullopt);
        }
    }
    SECTION("a contact's image is dropped") {
        auto facts = passing_image();
        facts.husband = false;
        CHECK(decide(facts, rules) == DropReason::image_from_contact);
    }
    SECTION("a contact's image passes once the operator opted in") {
        auto facts = passing_image();
        facts.husband = false;
        auto opted_in = filter_rules();
        opted_in.analyse_contacts = true;
        CHECK(decide(facts, opted_in) == std::nullopt);
    }
    SECTION("vision off is a name, not an apology") {
        auto facts = passing_image();
        auto off = filter_rules();
        off.vision = false;
        CHECK(decide(facts, off) == DropReason::vision_disabled);
    }
    SECTION("an image over the byte cap is dropped") {
        auto facts = passing_image();
        carried_note(facts).size_bytes = kMaxFileBytes + 1;
        CHECK(decide(facts, rules) == DropReason::image_too_large);
    }
    SECTION("an image at the byte cap passes, one byte over does not") {
        auto facts = passing_image();
        carried_note(facts).size_bytes = kMaxFileBytes;
        CHECK(decide(facts, rules) == std::nullopt);
        carried_note(facts).size_bytes = kMaxFileBytes + 1;
        CHECK(decide(facts, rules) == DropReason::image_too_large);
    }
    SECTION("the image branch is checked before the backlog, as the fixed order says") {
        auto facts = passing_image();
        carried_note(facts).size_bytes = kMaxFileBytes + 1;
        --facts.date;
        CHECK(decide(facts, rules) == DropReason::image_too_large);
    }
}

TEST_CASE("inbound_policy: a message dated at the boundary passes and one a second before is backlog",
          "[channel_tg][unit][RULE-CHAT-08]") {
    const auto rules = filter_rules();
    auto facts = passing_facts();
    const auto boundary = kBoundary - ctg::kBacklogToleranceSec;

    facts.date = boundary;
    CHECK(decide(facts, rules) == std::nullopt);

    facts.date = boundary - 1;
    CHECK(decide(facts, rules) == DropReason::backlog);

    facts.date = boundary + 3600;
    CHECK(decide(facts, rules) == std::nullopt);
}
