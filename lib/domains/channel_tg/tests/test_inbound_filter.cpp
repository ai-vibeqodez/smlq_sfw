/** @file test_inbound_filter.cpp The access and kind rules the filter applies — every case tagged with its RULE-*
    IDs */

#include "channel_fixture.hpp"

#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/trace_id.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <catch2/catch_test_macros.hpp>
#include <td/telegram/td_api.h>
#include <td/telegram/td_api.hpp>
#include <fmt/core.h>

#include <chrono>
#include <memory>
#include <string>

namespace td_api = td::td_api;
namespace core = aw::smlq_sfw::core;
namespace testing = aw::smlq_sfw::channel_tg::testing;
using aw::smlq_sfw::core::ReceiveStatus;
using aw::smlq_sfw::core::TelegramConfig;

namespace {

/* The fixture's names, as declarations: the lint forbids a using-directive and the header's namespace keeps them
   out of every other includer. */
using channel_tg_test::Fixture;
using channel_tg_test::husband_config;
using channel_tg_test::kChat;
using channel_tg_test::kFriend;
using channel_tg_test::kHusband;
using channel_tg_test::kSelf;
using channel_tg_test::kServerTime;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;
using channel_tg_test::no_console;

TEST_CASE("channel_tg: accept filter", "[channel_tg][filter][RULE-ACCESS-01][RULE-ACCESS-03][RULE-CHAT-01][RULE-CHAT-"
                                       "02][RULE-CHAT-05][RULE-CHAT-06][RULE-CHAT-08][RULE-CHAT-10]") {
    Fixture f;
    /* TDLib delivers no message before the session is ready, and the backlog boundary is cut at ready: a
       filter test is about a live session unless it says otherwise. */
    f.authorize();
    const auto k = kChat;

    SECTION("stranger rejected before contacts load") {
        REQUIRE_FALSE(f.feed_accepts(k, kFriend, "hi"));
    }
    SECTION("husband accepted before contacts load") {
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
    }
    SECTION("stranger rejected after a getContacts error") {
        f.authorize();
        f.td->respond<td_api::getContacts>(td_api::make_object<td_api::error>(500, "network"));
        f.settle();
        REQUIRE_FALSE(f.feed_accepts(k, kFriend, "hi"));
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
    }
    SECTION("outgoing dropped") {
        /* An own echo leaves no trace at all, so a husband message behind it proves the loop went past it. */
        f.td->push_update(td_api::make_object<td_api::updateNewMessage>(f.make_msg(k, kFriend, "mine", true)));
        f.feed(f.make_msg(k, kHusband, "after"));
        REQUIRE(f.published().size() == 1);
        REQUIRE(f.published().at(0).message.text == "after");
        /* Only the husband's message is inbound traffic; the echo is not even counted. */
        REQUIRE(f.telemetry->received() == std::vector<ReceiveStatus>{ReceiveStatus::accepted});
    }
    SECTION("self-sent dropped") {
        /* kSelf is a contact here, so only the getMe result can be what drops it. */
        f.load_contacts({kSelf});
        f.set_self(kSelf);
        REQUIRE_FALSE(f.feed_accepts(k, kSelf, "hi"));
    }
    SECTION("non-contact dropped once contacts are loaded") {
        f.load_contacts({kFriend});
        REQUIRE(f.feed_accepts(k, kFriend, "hi"));
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
        REQUIRE_FALSE(f.feed_accepts(k, 999, "hi"));
    }
    SECTION("non-text content dropped") {
        auto m = f.make_msg(k, kHusband, "x");
        m->content_ = td_api::make_object<td_api::messageContactRegistered>();
        f.feed(std::move(m));
        m = f.make_msg(k, kHusband, "x");
        m->content_ = nullptr;
        f.feed(std::move(m));
        REQUIRE(f.published().empty());
        REQUIRE(f.telemetry->received() ==
                std::vector<ReceiveStatus>{ReceiveStatus::filtered, ReceiveStatus::filtered});
    }
    SECTION("backlog older than the server-time boundary dropped") {
        auto m = f.make_msg(k, kHusband, "old");
        m->date_ = kServerTime - (3 * 3600);
        f.feed(std::move(m));
        REQUIRE(f.published().empty());
        REQUIRE(f.telemetry->received() == std::vector<ReceiveStatus>{ReceiveStatus::filtered});
    }
    SECTION("backlog boundary is Telegram's clock, so the host clock's skew is irrelevant: 60 s each way") {
        /* The old filter compared msg.date_ with the host's wall clock at start(). A host 60 s ahead dropped every
           message of its first minute as backlog; a host 60 s behind answered the last minute of the backlog. The
           boundary is now the unix_time TDLib reported when the session became ready, and no host clock is read, so
           the same date sequence passes both ways: dated at the server's now it is live, 60 s before it is backlog,
           whatever the host thinks the time is. */
        auto live = f.make_msg(k, kHusband, "live");
        live->date_ = kServerTime;
        f.feed(std::move(live));
        auto stale = f.make_msg(k, kHusband, "stale");
        stale->date_ = kServerTime - 60;
        f.feed(std::move(stale));
        REQUIRE(f.published().size() == 1);
        REQUIRE(f.published().at(0).message.text == "live");
        REQUIRE(f.telemetry->received() ==
                std::vector<ReceiveStatus>{ReceiveStatus::accepted, ReceiveStatus::filtered});
    }
    SECTION("a later unix_time update moves the boundary for the next authorization only") {
        /* The boundary is cut at ready and held: TDLib re-sends unix_time when its offset moves, and a message that
           was live when it arrived must not turn into backlog because the clock was corrected afterwards. */
        f.server_time(kServerTime + 600);
        f.settle();
        auto m = f.make_msg(k, kHusband, "dated before the correction");
        m->date_ = kServerTime + 5;
        f.feed(std::move(m));
        REQUIRE(f.published().size() == 1);
    }
    SECTION("duplicates dropped") {
        auto m = f.make_msg(k, kHusband, "dup");
        const auto id = m->id_;
        f.feed(std::move(m));
        f.feed_duplicate(k, kHusband, id);
        REQUIRE(f.published().size() == 1);
        REQUIRE(f.telemetry->received() ==
                std::vector<ReceiveStatus>{ReceiveStatus::accepted, ReceiveStatus::filtered});
    }
    SECTION("dedup cache stays bounded and still accepts fresh ids") {
        /* Past the 128-entry cache every message is new; refilling the husband bucket keeps the limiter out of the way. */
        for (int i = 0; i < 130; ++i) {
            f.feed(f.make_msg(k, kHusband, "n"));
            f.clock->advance(std::chrono::milliseconds(600));
        }
        REQUIRE(f.published().size() == 130);
    }
    SECTION("dedup cache evicts the oldest entry, not the smallest key") {
        /* 128 messages from eight chats fill the cache, spaced so the husband bucket refills. */
        std::vector<std::int64_t> ids;
        for (int i = 0; i < 128; ++i) {
            auto m = f.make_msg(500 + (i % 8), kHusband, "n");
            ids.push_back(m->id_);
            f.feed(std::move(m));
            f.clock->advance(std::chrono::milliseconds(600));
        }
        REQUIRE(f.published().size() == 128);
        /* Chat 100 with id 1 sorts below every cached pair: the former std::set erased this very insertion. */
        auto m = f.make_msg(100, kHusband, "small");
        m->id_ = 1;
        f.feed(std::move(m));
        REQUIRE(f.published().size() == 129);
        f.feed_duplicate(100, kHusband, 1);
        REQUIRE(f.published().size() == 129);
        /* What went is the first message cached, not the one with the smallest key. */
        f.clock->advance(std::chrono::milliseconds(600));
        f.feed_duplicate(500, kHusband, ids.at(0));
        REQUIRE(f.published().size() == 130);
    }
    SECTION("a message is remembered for ten minutes on the injected clock") {
        auto m = f.make_msg(k, kHusband, "ttl");
        const auto id = m->id_;
        f.feed(std::move(m));
        REQUIRE(f.published().size() == 1);
        f.clock->advance(std::chrono::minutes(10) - std::chrono::seconds{1});
        f.feed_duplicate(k, kHusband, id);
        REQUIRE(f.published().size() == 1);
        f.clock->advance(std::chrono::seconds{2});
        f.feed_duplicate(k, kHusband, id);
        REQUIRE(f.published().size() == 2);
    }
    SECTION("non-user sender is rejected") {
        auto m = f.make_msg(k, kHusband, "x");
        m->sender_id_ = td_api::make_object<td_api::messageSenderChat>(k);
        f.feed(std::move(m));
        REQUIRE(f.published().empty());
        REQUIRE(f.telemetry->received() == std::vector<ReceiveStatus>{ReceiveStatus::filtered});
    }
}

TEST_CASE("channel_tg: husband id 0 is not an implicit contact", "[channel_tg][filter][RULE-ACCESS-02]") {
    Fixture f{TelegramConfig{}};
    f.load_contacts({9});
    REQUIRE(f.feed_accepts(kChat, 9, "hi"));
    REQUIRE_FALSE(f.feed_accepts(kChat, 0, "hi"));
}

/* The message is remembered as seen only once the bus took the event: a bus that refused it has delivered nothing,
   so the same message arriving again is still answerable instead of looking like a duplicate. */
TEST_CASE("channel_tg: a message the bus refuses stays answerable", "[channel_tg][filter][log]") {
    LogCapture logs;
    auto bus = std::make_shared<testing::RefusingBus>();
    bus->refuse<core::channel::MessageReceivedEvent>(testing::RefusingBus::Refusal::logic_error);
    Fixture f{husband_config(),
              no_console(),
              [](const std::string&) -> int { return 0; },
              false,
              std::chrono::milliseconds{0},
              bus};
    f.authorize();

    auto refused = f.make_msg(kChat, kHusband, "refused");
    const auto id = refused->id_;
    f.feed(std::move(refused)); /* the loop's boundary logs the refusal and carries on */
    REQUIRE(f.published().empty());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::err, "receive iteration failed").empty());

    bus->allow();
    f.feed_duplicate(kChat, kHusband, id);
    REQUIRE(f.published().size() == 1);
    REQUIRE(f.published().at(0).message.message_id == id);
}

/* The filter infers nothing from an id: a chat is what updateNewChat said, a sender what updateUser said, and
   TDLib guarantees both before any message names them — so what it has not said is dropped, not guessed. */
TEST_CASE("channel_tg: chat and sender types come from TDLib, never from the id",
          "[channel_tg][filter][log][RULE-CHAT-03][RULE-CHAT-04]") {
    /* Declared before the Fixture, so the channel is stopped before the sink goes away. */
    LogCapture logs;
    const auto k = kChat;

    SECTION("a basic group, a supergroup and a secret chat are dropped by the type TDLib gave them") {
        Fixture f;
        f.authorize();
        f.know_chat(-100, td_api::make_object<td_api::chatTypeBasicGroup>());
        f.know_chat(-200, td_api::make_object<td_api::chatTypeSupergroup>());
        f.know_chat(-300, td_api::make_object<td_api::chatTypeSecret>());
        f.feed_unannounced(-100, kHusband, "hi");
        f.feed_unannounced(-200, kHusband, "hi");
        f.feed_unannounced(-300, kHusband, "hi");
        REQUIRE(f.published().empty());
        REQUIRE(f.telemetry->received() == std::vector<ReceiveStatus>(3, ReceiveStatus::filtered));
        /* A group is its own named drop while answering there is off (RULE-CHAT-12); a secret chat is simply not
           answered. Both lines name the type TDLib gave the chat. */
        REQUIRE(logs.line_containing(spdlog::level::debug, "group answering is off chat=-200 msg=")
                    .contains("chat_type=supergroup"));
        REQUIRE(logs.line_containing(spdlog::level::debug, "not a private chat chat=-300 msg=")
                    .contains("chat_type=secret"));
    }
    SECTION("a chat TDLib has not named is dropped until updateNewChat says it is private") {
        Fixture f;
        f.authorize();
        f.feed_unannounced(700, kHusband, "hi");
        REQUIRE(f.published().empty());
        REQUIRE(f.telemetry->received() == std::vector<ReceiveStatus>{ReceiveStatus::filtered});
        f.know_chat(700, td_api::make_object<td_api::chatTypePrivate>());
        f.feed_unannounced(700, kHusband, "hi");
        REQUIRE(f.published().size() == 1);
    }
    SECTION("a bot contact and a deleted husband are dropped, allowlist or not, and the drop names the type") {
        Fixture f;
        f.load_contacts({kFriend});
        f.know_user(kFriend, td_api::make_object<td_api::userTypeBot>());
        f.feed_unannounced(k, kFriend, "hi");
        f.know_user(kHusband, td_api::make_object<td_api::userTypeDeleted>());
        f.feed_unannounced(k, kHusband, "hi");
        REQUIRE(f.published().empty());
        REQUIRE(f.telemetry->received() == std::vector<ReceiveStatus>(2, ReceiveStatus::filtered));
        REQUIRE(logs.line_containing(spdlog::level::debug, "sender is not a regular user").contains("user_type=bot"));
        /* By sender, so the line is the drop and not the Trace of updateUser that reported the type. */
        REQUIRE_FALSE(
            logs.line_containing(spdlog::level::debug, fmt::format("sender={} user_type=deleted", kHusband)).empty());
    }
    SECTION("a pinned husband is dropped until updateUser names him, then accepted") {
        TelegramConfig config = husband_config();
        config.husband_user_id = 77;
        Fixture f{config};
        f.authorize();
        f.feed_unannounced(k, 77, "hi");
        REQUIRE(f.published().empty());
        REQUIRE(logs.line_containing(spdlog::level::debug, "sender type not known yet").contains("sender=77"));
        f.know_user(77);
        REQUIRE(f.feed_accepts(k, 77, "hi"));
    }
}

/* A reply in a group is a broadcast: it happens only when the operator says so, and the setting is off by default.
   The group is one TDLib kind for a supergroup and its channel, and the message goes through every later check —
   sender, media, backlog, dedupe — as a private chat's does. */
TEST_CASE("channel_tg: a group is answered only when telegram.answer_groups is on",
          "[channel_tg][filter][RULE-CHAT-12][log]") {
    constexpr std::int64_t kGroupChat = -200;

    SECTION("off by default: a group message is a named drop and nothing is published") {
        LogCapture logs;
        Fixture f;
        f.authorize();
        f.know_chat(kGroupChat, td_api::make_object<td_api::chatTypeSupergroup>());
        f.feed_unannounced(kGroupChat, kHusband, "hi");
        REQUIRE(f.published().empty());
        REQUIRE(f.telemetry->received() == std::vector<ReceiveStatus>{ReceiveStatus::filtered});
        const auto line = logs.line_containing(spdlog::level::debug, "group answering is off");
        REQUIRE(line.contains("chat_type=supergroup"));
        REQUIRE(line.contains("telegram.answer_groups"));
    }
    SECTION("on: the husband's group message is published like a private chat's") {
        TelegramConfig config = husband_config();
        config.answer_groups = true;
        Fixture f{config};
        f.authorize();
        f.know_chat(kGroupChat, td_api::make_object<td_api::chatTypeBasicGroup>());
        REQUIRE(f.feed_accepts(kGroupChat, kHusband, "hi"));
        REQUIRE(f.published().at(0).message.chat_id == kGroupChat);
        /* The switch opens the chat: the next message is answered too, by the same rules as a private chat's. */
        REQUIRE(f.feed_accepts(kGroupChat, kHusband, "still there"));
    }
}

/* The allowlist is access control, so it follows Telegram live: updateUser is how a contact added or removed
   reaches the client, and a re-authorisation must not carry ids from the previous session's set. */
TEST_CASE("channel_tg: the allowlist follows updateUser",
          "[channel_tg][filter][contacts][RULE-ACCESS-04][RULE-ACCESS-05]") {
    const auto k = kChat;

    SECTION("a contact removed via updateUser is rejected afterwards") {
        Fixture f;
        f.load_contacts({kFriend});
        REQUIRE(f.feed_accepts(k, kFriend, "hi"));
        f.contact_change(kFriend, false);
        REQUIRE_FALSE(f.feed_accepts(k, kFriend, "hi"));
        /* The filter closed for that one id, not for everyone. */
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
    }
    SECTION("a contact added via updateUser is accepted") {
        Fixture f;
        f.load_contacts({});
        REQUIRE_FALSE(f.feed_accepts(k, kFriend, "hi"));
        f.contact_change(kFriend, true);
        REQUIRE(f.feed_accepts(k, kFriend, "hi"));
    }
    SECTION("the husband survives an is_contact = false update") {
        Fixture f;
        f.authorize();
        f.contact_change(kHusband, false);
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
    }
    SECTION("the husband stays when he was a loaded contact too") {
        Fixture f;
        f.load_contacts({kHusband, kFriend});
        f.contact_change(kHusband, false);
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
        /* Only the husband was reported; the other contact is untouched. */
        REQUIRE(f.feed_accepts(k, kFriend, "hi"));
    }
    SECTION("the allowlist is rebuilt from scratch on every authorizationStateReady") {
        Fixture f;
        f.load_contacts({kFriend});
        REQUIRE(f.feed_accepts(k, kFriend, "hi"));
        /* A second ready state: the answer no longer names kFriend. */
        f.auth(td_api::make_object<td_api::authorizationStateReady>());
        f.td->respond<td_api::getContacts>(td_api::make_object<td_api::users>(0, std::vector<std::int64_t>{}));
        f.settle();
        REQUIRE_FALSE(f.feed_accepts(k, kFriend, "hi"));
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
        /* The fresh set is live again: the same id can still be added and removed through updateUser. */
        f.contact_change(kFriend, true);
        REQUIRE(f.feed_accepts(k, kFriend, "hi"));
        f.contact_change(kFriend, false);
        REQUIRE_FALSE(f.feed_accepts(k, kFriend, "hi"));
    }
    SECTION("an update that changes nothing changes nothing") {
        Fixture f;
        f.load_contacts({kFriend});
        f.contact_change(kFriend, true); /* already a contact */
        f.contact_change(999, false);    /* never was one */
        REQUIRE(f.feed_accepts(k, kFriend, "hi"));
        REQUIRE_FALSE(f.feed_accepts(k, 999, "hi"));
    }
    SECTION("a null user payload is ignored") {
        Fixture f;
        f.authorize();
        f.td->push_update(td_api::make_object<td_api::updateUser>(nullptr));
        f.settle();
        REQUIRE(f.feed_accepts(k, kHusband, "hi"));
    }
}

TEST_CASE("channel_tg: contact changes are logged at debug", "[channel_tg][filter][contacts][log][RULE-ACCESS-05]") {
    /* Declared before the Fixture, so the channel is stopped before the sink goes away. */
    LogCapture logs;
    Fixture f;
    f.load_contacts({kFriend});
    f.contact_change(kFriend, false);
    f.contact_change(kFriend, true);

    /* The level is asserted, not just the text: a change is a Debug line, with the id and the new size. */
    const auto removed = logs.line_containing(spdlog::level::debug, "contact removed");
    REQUIRE(removed.contains(fmt::format("user={}", kFriend)));
    REQUIRE(removed.contains("allowlist_size=1")); /* the husband alone */
    const auto added = logs.line_containing(spdlog::level::debug, "contact added");
    REQUIRE(added.contains(fmt::format("user={}", kFriend)));
    REQUIRE(added.contains("allowlist_size=2"));
}

/* The contacts back-off runs on the injected steady clock: the retry fires exactly when the test says time has
   passed, and not before — no wall-clock sleep anywhere in the case. */
TEST_CASE("channel_tg: a failed getContacts is retried on the injected clock with capped back-off",
          "[channel_tg][filter][contacts][RULE-ACCESS-06]") {
    Fixture f;
    f.authorize();
    /* authorize() already sent the first getContacts; the fake answers it with the error below. */
    REQUIRE(f.count_sent(td_api::getContacts::ID) == 1);

    f.td->respond<td_api::getContacts>(td_api::make_object<td_api::error>(500, "network"));
    f.settle();

    /* Back-off is 2s after the first failure: not yet. */
    f.clock->advance(std::chrono::milliseconds{1999});
    f.settle();
    REQUIRE(f.count_sent(td_api::getContacts::ID) == 1);

    f.clock->advance(std::chrono::milliseconds{1});
    REQUIRE(f.td->wait_for_function(td_api::getContacts::ID, kWait, 2));
    f.settle();
    REQUIRE(f.count_sent(td_api::getContacts::ID) == 2);

    /* Second failure doubles the delay to 4s. */
    f.td->respond<td_api::getContacts>(td_api::make_object<td_api::error>(500, "network"));
    f.settle();
    f.clock->advance(std::chrono::milliseconds{3999});
    f.settle();
    REQUIRE(f.count_sent(td_api::getContacts::ID) == 2);
    f.clock->advance(std::chrono::milliseconds{1});
    REQUIRE(f.td->wait_for_function(td_api::getContacts::ID, kWait, 3));
}

} // namespace
