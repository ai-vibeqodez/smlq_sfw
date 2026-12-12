/** @file test_request_tracker.cpp Unit pins for the request bookkeeping: the bounded table and the inflight trace
    list on their own. No channel, bus or TDLib here — the integration cases in test_outbound.cpp and
    test_lifecycle.cpp drive the same code through the real send() and stop() and assert its log lines; these pin
    the units at boundaries the integration path reaches only with a fixture. */

#include "fixtures/scratch_dir.hpp"
#include "requests/inflight_sends.hpp"
#include "requests/request_tracker.hpp"

#include "core/trace_id.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace {

namespace ctg = aw::smlq_sfw::channel_tg;
using aw::smlq_sfw::core::ChatId;
using aw::smlq_sfw::core::ErrorCode;
using aw::smlq_sfw::core::MessageId;
using aw::smlq_sfw::core::SequentialTraceIdSource;
using ctg::AuthCredential;
using ctg::RequestKind;

constexpr std::array kAllKinds{
    RequestKind::authorization_state,
    RequestKind::parameters,
    RequestKind::qr_code,
    RequestKind::phone_number,
    RequestKind::code,
    RequestKind::password,
    RequestKind::me,
    RequestKind::contacts,
    RequestKind::send_message,
    RequestKind::send_photo,
    RequestKind::send_voice,
    RequestKind::typing,
    RequestKind::view_messages,
    RequestKind::proxy_add,
    RequestKind::proxy_disable,
    RequestKind::close,
    RequestKind::list_chats,
    RequestKind::chat_info,
    RequestKind::chat_history,
    RequestKind::search_messages,
    RequestKind::search_chats,
};
constexpr std::array kLoginKinds{RequestKind::parameters, RequestKind::qr_code, RequestKind::phone_number,
                                 RequestKind::code, RequestKind::password};

} // namespace

/* ---- RequestTracker: the bound and the take ---- */

/* Pins the number docs/EVENT_FLOW.md routes to docs/DOMAIN_RULES.md RULE-RATE-07: "The bucket maps
   are bounded to 1,024 rows (chats, pending requests)". Change both, in one commit. */
TEST_CASE("request_tracker: the documented bound is 1,024 requests", "[channel_tg][unit][RULE-RATE-07]") {
    STATIC_REQUIRE(ctg::RequestTracker::kMaxPendingRequests == 1024);
}

TEST_CASE("request_tracker: the table holds 1,024 requests; the 1,025th forgets the oldest and reports its id",
          "[channel_tg][unit][RULE-RATE-07]") {
    ctg::RequestTracker tracker;
    constexpr std::uint64_t kBound = ctg::RequestTracker::kMaxPendingRequests;
    for (std::uint64_t i = 1; i <= kBound; ++i) {
        const auto r = tracker.register_request(RequestKind::typing, SequentialTraceIdSource::for_index(i), 500);
        REQUIRE(r.id == i);
        REQUIRE(r.forgotten_id == 0);
    }
    /* Full: the next one makes room by forgetting the oldest — the smallest id — and names it, so the caller can warn
       that its answer will arrive untracked. Nothing else moves. */
    const auto over = tracker.register_request(RequestKind::me, SequentialTraceIdSource::for_index(kBound + 1), 0);
    REQUIRE(over.id == kBound + 1);
    REQUIRE(over.forgotten_id == 1);
    REQUIRE(tracker.take(1) == std::nullopt);
    /* Of the 1,024 typing requests only the forgotten one is gone; the new entry is the only other change. */
    REQUIRE(tracker.count(RequestKind::typing) == ctg::RequestTracker::kMaxPendingRequests - 1);
    REQUIRE(tracker.count(RequestKind::me) == 1);
    REQUIRE(tracker.take(2) == ctg::PendingRequest{RequestKind::typing, SequentialTraceIdSource::for_index(2), 500});
    REQUIRE(tracker.count(RequestKind::typing) == ctg::RequestTracker::kMaxPendingRequests - 2);
    REQUIRE(tracker.take(over.id) ==
            ctg::PendingRequest{RequestKind::me, SequentialTraceIdSource::for_index(kBound + 1), 0});
}

TEST_CASE("request_tracker: a request is taken once, by the id it was registered under", "[channel_tg][unit]") {
    ctg::RequestTracker tracker;
    /* An unknown id — never registered, taken already, or forgotten — is just any other untracked response. */
    REQUIRE(tracker.take(42) == std::nullopt);
    const auto first = tracker.register_request(RequestKind::send_message, SequentialTraceIdSource::for_index(7), 500);
    const auto second = tracker.register_request(RequestKind::me, {}, 0);
    REQUIRE(second.id == first.id + 1);
    REQUIRE(tracker.count(RequestKind::send_message) == 1);
    /* The entry comes back whole: what was asked, with the trace and chat it was registered under. */
    REQUIRE(tracker.take(first.id) ==
            ctg::PendingRequest{RequestKind::send_message, SequentialTraceIdSource::for_index(7), 500});
    /* Taken: the same id is unknown from here on, and the entry no longer counts. */
    REQUIRE(tracker.take(first.id) == std::nullopt);
    REQUIRE(tracker.count(RequestKind::send_message) == 0);
    REQUIRE(tracker.count(RequestKind::me) == 1);
}

/* ---- The four tables of a kind ---- */

TEST_CASE("request_kind: every kind is named, by the TDLib call it sends or by the command it carries",
          "[channel_tg][unit]") {
    struct Named {
        RequestKind kind;
        std::string_view name;
    };
    constexpr std::array named{
        Named{RequestKind::authorization_state, "getAuthorizationState"},
        Named{RequestKind::parameters, "setTdlibParameters"},
        Named{RequestKind::qr_code, "requestQrCodeAuthentication"},
        Named{RequestKind::phone_number, "setAuthenticationPhoneNumber"},
        Named{RequestKind::code, "checkAuthenticationCode"},
        Named{RequestKind::password, "checkAuthenticationPassword"},
        Named{RequestKind::me, "getMe"},
        Named{RequestKind::contacts, "getContacts"},
        Named{RequestKind::send_message, "sendMessage"},
        /* The photo and the voice note are named for the command they carry, not the call: TDLib has neither
           sendPhoto nor sendVoice, both are a sendMessage. */
        Named{RequestKind::send_photo, "sendPhoto"},
        Named{RequestKind::send_voice, "sendVoice"},
        Named{RequestKind::typing, "sendChatAction"},
        Named{RequestKind::view_messages, "viewMessages"},
        Named{RequestKind::proxy_add, "addProxy"},
        Named{RequestKind::proxy_disable, "disableProxy"},
        Named{RequestKind::close, "close"},
        Named{RequestKind::list_chats, "getChats"},
        Named{RequestKind::chat_info, "getChat"},
        Named{RequestKind::chat_history, "getChatHistory"},
        Named{RequestKind::search_messages, "searchChatMessages"},
        Named{RequestKind::search_chats, "searchChats"},
    };
    static_assert(named.size() == kAllKinds.size());
    for (const auto& [kind, name] : named)
        REQUIRE(ctg::request_name(kind) == name);
}

TEST_CASE("request_kind: a rejected request is reported under a stable core code, by what was asked",
          "[channel_tg][unit][RULE-CONTENT-06]") {
    struct Coded {
        RequestKind kind;
        ErrorCode code;
    };
    constexpr std::array coded{
        Coded{RequestKind::authorization_state, ErrorCode::channel_connection_fail},
        Coded{RequestKind::parameters, ErrorCode::channel_auth_fail},
        Coded{RequestKind::qr_code, ErrorCode::channel_auth_fail},
        Coded{RequestKind::phone_number, ErrorCode::channel_auth_fail},
        Coded{RequestKind::code, ErrorCode::channel_auth_fail},
        Coded{RequestKind::password, ErrorCode::channel_auth_fail},
        Coded{RequestKind::me, ErrorCode::channel_send_fail},
        Coded{RequestKind::contacts, ErrorCode::channel_connection_fail},
        Coded{RequestKind::send_message, ErrorCode::channel_send_fail},
        Coded{RequestKind::send_photo, ErrorCode::channel_send_fail},
        Coded{RequestKind::send_voice, ErrorCode::channel_send_fail},
        Coded{RequestKind::typing, ErrorCode::channel_send_fail},
        Coded{RequestKind::view_messages, ErrorCode::channel_send_fail},
        Coded{RequestKind::proxy_add, ErrorCode::config_invalid},
        Coded{RequestKind::proxy_disable, ErrorCode::config_invalid},
        Coded{RequestKind::close, ErrorCode::channel_connection_fail},
        Coded{RequestKind::list_chats, ErrorCode::channel_query_fail},
        Coded{RequestKind::chat_info, ErrorCode::channel_query_fail},
        Coded{RequestKind::chat_history, ErrorCode::channel_query_fail},
        Coded{RequestKind::search_messages, ErrorCode::channel_query_fail},
        Coded{RequestKind::search_chats, ErrorCode::channel_query_fail},
    };
    static_assert(coded.size() == kAllKinds.size());
    for (const auto& [kind, code] : coded)
        REQUIRE(ctg::request_error_code(kind) == code);
}

TEST_CASE("request_kind: the five login requests are the ones a new prompt can fix; code and password are typed in",
          "[channel_tg][unit]") {
    for (const auto kind : kAllKinds) {
        REQUIRE(ctg::is_login_request(kind) == std::ranges::contains(kLoginKinds, kind));
        std::optional<AuthCredential> expected;
        if (kind == RequestKind::code) expected = AuthCredential::code;
        if (kind == RequestKind::password) expected = AuthCredential::password;
        REQUIRE(ctg::request_credential(kind) == expected);
    }
}

/* A text, a photo and a voice note are the three requests that put a message into a chat: the chat's quota, the
   dropped count and the shutdown's first wait are theirs, and no other request's. */
TEST_CASE("request_kind: a text, a photo and a voice note are the three requests that put a message in a chat",
          "[channel_tg][unit][RULE-RATE-03]") {
    for (const auto kind : kAllKinds) {
        const bool message =
            kind == RequestKind::send_message || kind == RequestKind::send_photo || kind == RequestKind::send_voice;
        REQUIRE(ctg::is_message_request(kind) == message);
    }
}

/* ---- InflightSends: the trace a send's outcome is logged under ---- */

TEST_CASE("inflight_sends: a provisional message keeps its trace until the outcome takes it, once",
          "[channel_tg][unit][RULE-CONTENT-06]") {
    ctg::InflightSends sends;
    constexpr ChatId kChat = 500;
    sends.remember(kChat, 10, SequentialTraceIdSource::for_index(1));
    sends.remember(kChat, 11, SequentialTraceIdSource::for_index(2));
    sends.remember(501, 10, SequentialTraceIdSource::for_index(3));
    REQUIRE(sends.size() == 3);
    /* Keyed by chat and provisional id together: the same id in another chat is another message, and an unknown
       pair leaves the list alone. */
    REQUIRE(sends.take(502, 10) == std::nullopt);
    REQUIRE(sends.take(kChat, 12) == std::nullopt);
    REQUIRE(sends.size() == 3);
    REQUIRE(sends.take(kChat, 11) == ctg::InflightSend{SequentialTraceIdSource::for_index(2), {}});
    REQUIRE(sends.take(kChat, 11) == std::nullopt);
    REQUIRE(sends.take(501, 10) == ctg::InflightSend{SequentialTraceIdSource::for_index(3), {}});
    REQUIRE(sends.take(kChat, 10) == ctg::InflightSend{SequentialTraceIdSource::for_index(1), {}});
    REQUIRE(sends.size() == 0);
}

/* An outcome update can arrive without its message, and then it names no chat: the provisional id alone is the key,
   so the entry is freed rather than left to look like a send still in flight. */
TEST_CASE("inflight_sends: an outcome without its message is freed by the provisional id alone",
          "[channel_tg][unit][RULE-CONTENT-06]") {
    ctg::InflightSends sends;
    sends.remember(500, 10, SequentialTraceIdSource::for_index(1));
    sends.remember(501, 11, SequentialTraceIdSource::for_index(2));
    REQUIRE(sends.take_by_id(99) == std::nullopt);
    REQUIRE(sends.size() == 2);
    REQUIRE(sends.take_by_id(11) == ctg::InflightSend{SequentialTraceIdSource::for_index(2), {}});
    REQUIRE(sends.take_by_id(11) == std::nullopt);
    /* The chat-keyed lookup still finds its own entry. */
    REQUIRE(sends.take(500, 10) == ctg::InflightSend{SequentialTraceIdSource::for_index(1), {}});
    REQUIRE(sends.size() == 0);
}

/* A media send is told from a text's by what was asked: its entry alone carries the medium the delivery publishes
   and counts — a photo's bytes, a voice note's bytes, words and file. */
TEST_CASE("inflight_sends: a media entry carries what its delivery publishes and counts, and a text's carries none",
          "[channel_tg][unit]") {
    using aw::smlq_sfw::core::MessageKind;
    ctg::InflightSends sends;
    sends.remember(500, 10, SequentialTraceIdSource::for_index(1));
    sends.remember(500, 11, SequentialTraceIdSource::for_index(2), ctg::MediaSend{MessageKind::image, 4096, {}, {}});
    sends.remember(500, 12, SequentialTraceIdSource::for_index(3),
                   ctg::MediaSend{MessageKind::voice, 4096, "", "привет"});
    REQUIRE(sends.take(500, 10) == ctg::InflightSend{SequentialTraceIdSource::for_index(1), {}});
    REQUIRE(sends.take_by_id(11) ==
            ctg::InflightSend{SequentialTraceIdSource::for_index(2), ctg::MediaSend{MessageKind::image, 4096, {}, {}}});
    REQUIRE(sends.take_by_id(12) == ctg::InflightSend{SequentialTraceIdSource::for_index(3),
                                                      ctg::MediaSend{MessageKind::voice, 4096, "", "привет"}});
}

/* A voice note's file is the channel's own: an entry that is forgotten — the list is bounded — or left behind when
   the channel goes down takes its file with it, since nobody else will remove it. */
TEST_CASE("inflight_sends: a forgotten or abandoned voice note takes its file with it", "[channel_tg][unit]") {
    const channel_tg_test::ScratchDir dir{"smlq_channel_tg_inflight_notes"};
    const auto note = dir.write("voice-note.opus", 8);
    REQUIRE(std::filesystem::exists(note));
    {
        ctg::InflightSends sends;
        sends.remember(500, 1, SequentialTraceIdSource::for_index(1),
                       ctg::MediaSend{aw::smlq_sfw::core::MessageKind::voice, 8, note.string(), {}});
        /* The bound is reached: the oldest entry is forgotten, and its file goes rather than staying for nothing. */
        for (std::size_t i = 2; i <= ctg::InflightSends::kMaxInflightSends + 1; ++i) {
            sends.remember(500, static_cast<MessageId>(i), SequentialTraceIdSource::for_index(i));
        }
        REQUIRE(std::filesystem::exists(note) == false);
        sends.remember(500, 9999, SequentialTraceIdSource::for_index(9999),
                       ctg::MediaSend{aw::smlq_sfw::core::MessageKind::voice, 8, note.string(), {}});
    }
    /* The list is gone with its entries unsettled: the note written after the first was taken goes too. */
    REQUIRE(std::filesystem::exists(note) == false);
}

TEST_CASE("inflight_sends: the list holds 256 sends; the 257th forgets the oldest and its trace",
          "[channel_tg][unit]") {
    ctg::InflightSends sends;
    constexpr std::size_t kBound = ctg::InflightSends::kMaxInflightSends;
    static_assert(kBound == 256);
    for (std::size_t i = 1; i <= kBound; ++i) {
        sends.remember(500, static_cast<MessageId>(i), SequentialTraceIdSource::for_index(i));
    }
    REQUIRE(sends.size() == kBound);
    sends.remember(500, static_cast<MessageId>(kBound + 1), SequentialTraceIdSource::for_index(kBound + 1));
    REQUIRE(sends.size() == kBound);
    /* The oldest lost its trace: its outcome is logged without one, the rest keep theirs. */
    REQUIRE(sends.take(500, 1) == std::nullopt);
    REQUIRE(sends.take(500, 2) == ctg::InflightSend{SequentialTraceIdSource::for_index(2), {}});
    REQUIRE(sends.take(500, static_cast<MessageId>(kBound + 1)) ==
            ctg::InflightSend{SequentialTraceIdSource::for_index(kBound + 1), {}});
}
