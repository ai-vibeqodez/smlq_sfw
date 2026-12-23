/** @file mcp_stdio_test.cpp The stdio transport against the scripted child: the JSON-RPC conversation over its pipes,
    the line framing, the deadlines, the late answers to stalled requests, an answer under an id past int64, the crash
    and its one-minute restart window, a command that cannot be started, the disabled client, the telemetry by
    transport, a hung server that delays nobody else's request and the shutdown that terminates every child */

#include "stdio_fake.hpp"

#include "json_rpc/codec.hpp"
#include "stdio/stdio_transport.hpp"

#include "telemetry/logger.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace mcp = aw::smlq_sfw::infra::mcp;
namespace testing = aw::smlq_sfw::infra::mcp::testing;

namespace {

/* Every FakeChild the factory made answers like the small well-behaved server. */
void answer_normally(testing::FakeFactory& factory) {
    factory.set_setup([](testing::FakeChild& child) {
        child.set_handler([](std::string_view line) { return testing::standard_answers(nlohmann::json::parse(line)); });
    });
}

/* Blocks until `ready` holds or `bound` passed, asking once a millisecond: a wait on another thread's work, so that
   what is bounded afterwards is what the product promises. */
template <typename Ready>
[[nodiscard]] bool wait_for(std::chrono::milliseconds bound, Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + bound;
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

} // namespace

TEST_CASE("mcp: a stdio server answers initialize, tools/list and tools/call over its pipes", "[mcp][stdio]") {
    testing::LogCapture logs;
    testing::StdioRig rig;
    answer_normally(rig.factory);

    /* Nothing is spawned until a list or a call asks for the server. */
    REQUIRE(rig.factory.spawns() == 0);

    const auto listed = rig.list();
    REQUIRE(listed);
    REQUIRE(listed->size() == 1);
    REQUIRE(listed->at(0).name == "run");
    REQUIRE(rig.factory.spawns() == 1);

    /* The child's argument vector is the command and its args verbatim; its environment is the configured map, and
       PATH is the platform's to add. */
    REQUIRE(rig.factory.argv(0) == std::vector<std::string>{"fake-server", "--flag", "two words"});
    REQUIRE(rig.factory.env(0).at("TOKEN") == "env-secret");

    /* The request lines on the child's stdin are the protocol in order: initialize with id 1, the initialized
       notification with no id, then tools/list with id 2. */
    const auto written = rig.factory.child(0)->written();
    REQUIRE(written.size() == 3);
    const auto handshake = nlohmann::json::parse(written.at(0));
    REQUIRE(handshake.at("method") == "initialize");
    REQUIRE(handshake.at("id") == 1);
    const auto initialized = nlohmann::json::parse(written.at(1));
    REQUIRE(initialized.at("method") == "notifications/initialized");
    REQUIRE_FALSE(initialized.contains("id"));
    const auto list = nlohmann::json::parse(written.at(2));
    REQUIRE(list.at("method") == "tools/list");
    REQUIRE(list.at("id") == 2);

    REQUIRE(rig.telemetry->count(core::McpTransport::stdio, core::McpServerState::connected) == 1);
    REQUIRE(rig.client->servers().at(0).transport == core::McpTransport::stdio);
    REQUIRE(rig.client->servers().at(0).state == core::McpServerState::connected);

    const auto called = rig.call("local", "run", R"({"key":"secret-argument"})");
    REQUIRE(called);
    REQUIRE(called->content == "ok");
    REQUIRE_FALSE(called->is_error);
    REQUIRE(rig.telemetry->call_statuses == std::vector<core::McpCallStatus>{core::McpCallStatus::ok});
    REQUIRE_FALSE(rig.telemetry->call_seconds.empty());

    /* No env value, argument or command reaches a log line. */
    for (const auto& line : logs.lines()) {
        REQUIRE_FALSE(line.contains("env-secret"));
        REQUIRE_FALSE(line.contains("secret-argument"));
        REQUIRE_FALSE(line.contains("fake-server"));
    }
    REQUIRE(rig.factory.child(0)->terminate_calls() == 0);

    rig.client->stop();
    REQUIRE(rig.factory.child(0)->terminate_calls() == 1);
}

TEST_CASE("mcp: a stdio answer split across reads and a notification before it are framed", "[mcp][stdio]") {
    testing::StdioRig rig;
    rig.factory.set_setup([](testing::FakeChild& child) {
        /* The reader sees every line a few bytes at a time, so each response is reassembled across reads. */
        child.keep_responses_in_chunks(7);
        child.set_handler([](std::string_view line) {
            auto request = nlohmann::json::parse(line);
            if (request.value("method", "") == "tools/list") {
                return testing::Output{
                    nlohmann::json{{"jsonrpc", "2.0"}, {"method", "notifications/tools/list_changed"}}.dump() + "\r\n",
                    testing::standard_answers(request).at(0)};
            }
            return testing::standard_answers(request);
        });
    });

    const auto listed = rig.list();
    REQUIRE(listed);
    REQUIRE(listed->size() == 1);
    REQUIRE(listed->at(0).name == "run");
    REQUIRE(rig.factory.child(0)->written().size() == 3);
}

TEST_CASE("mcp: a stdio request past its deadline is timed out and the next one is answered", "[mcp][stdio]") {
    testing::LogCapture logs;
    auto server = testing::stdio_server();
    server.call_timeout = std::chrono::milliseconds{100};
    testing::StdioRig rig(server, true, std::chrono::milliseconds{100});

    std::string stall = "tools/list";
    rig.factory.set_setup([&stall](testing::FakeChild& child) {
        child.set_handler([&stall](std::string_view line) {
            auto request = nlohmann::json::parse(line);
            if (request.value("method", "") == stall) {
                stall.clear();
                return testing::Output{};
            }
            return testing::standard_answers(request);
        });
    });

    /* A list that is never answered is mcp_unavailable with one Warn; the child is still there for the next list. */
    const auto timed_list = rig.list();
    REQUIRE_FALSE(timed_list);
    REQUIRE(timed_list.error().code == core::ErrorCode::mcp_unavailable);
    REQUIRE(timed_list.error().message == "the server did not answer before the deadline");
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "mcp: server=local code=mcp_unavailable").empty());
    REQUIRE(rig.factory.spawns() == 1);

    const auto listed = rig.list();
    REQUIRE(listed);
    REQUIRE(listed->size() == 1);

    /* A call past its deadline is mcp_timeout and the call metric counts it as a timeout. */
    stall = "tools/call";
    const auto timed_call = rig.call();
    REQUIRE_FALSE(timed_call);
    REQUIRE(timed_call.error().code == core::ErrorCode::mcp_timeout);
    REQUIRE_FALSE(
        logs.line_containing(spdlog::level::warn, "mcp: call server=local tool=run code=mcp_timeout").empty());
    REQUIRE(std::ranges::find(rig.telemetry->call_statuses, core::McpCallStatus::timeout) !=
            rig.telemetry->call_statuses.end());

    const auto called = rig.call();
    REQUIRE(called);
    REQUIRE(called->content == "ok");
    /* Two lists (three lines each), one stalled call, then a fresh handshake and the answered call: the failed call
       leaves the server uninitialized, so its next call initializes again. */
    REQUIRE(rig.factory.child(0)->written().size() == 10);
}

/* An answer's id is read as a whole number that fits: one past int64, read as a signed number, would wrap to a
   negative, pass for the late answer to an older request and be dropped, and the request would wait its deadline out
   for an answer that had come. */
TEST_CASE("mcp: a stdio answer whose id is past int64 is a protocol error", "[mcp][stdio]") {
    testing::LogCapture logs;
    /* A short deadline, so the drop would cost the case its wait and no more. */
    testing::StdioRig rig(testing::stdio_server(), true, std::chrono::milliseconds{100});
    rig.factory.set_setup([](testing::FakeChild& child) {
        child.set_handler([](std::string_view line) {
            const auto request = nlohmann::json::parse(line);
            auto output = testing::standard_answers(request);
            if (request.value("method", "") == "tools/list") {
                /* The list's own answer, under 2^64 - 1 instead of the request's id. */
                auto result = nlohmann::json::parse(output.at(0)).at("result");
                output.at(0) =
                    nlohmann::json{{"jsonrpc", "2.0"}, {"id", 18446744073709551615ULL}, {"result", std::move(result)}}
                        .dump() +
                    "\n";
            }
            return output;
        });
    });

    const auto listed = rig.list();
    REQUIRE_FALSE(listed);
    REQUIRE(listed.error().code == core::ErrorCode::mcp_unavailable);
    REQUIRE(listed.error().message == "the answer's id is not the request's");
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn,
                                       "mcp: server=local code=mcp_unavailable: the answer's id is not the request's")
                      .empty());
    /* The child is still there: the answer was refused, and nothing ended. */
    REQUIRE(rig.factory.spawns() == 1);
    REQUIRE(rig.factory.child(0)->terminate_calls() == 0);
}

/* Ids rise from the client's one counter and a transport serves one request at a time, so a response id below the
   pending request's is the late answer to a request that already timed out. */
TEST_CASE(
    "mcp: a late stdio answer is told by its id: older is stale, the same is the answer, newer is a protocol error",
    "[mcp][stdio]") {
    /* Older: stale, and the transport drops it. */
    REQUIRE(mcp::is_stale_response(6, 7));
    /* The same: the answer the request waits for. */
    REQUIRE_FALSE(mcp::is_stale_response(7, 7));
    /* Newer: no request of this transport carries it, so the transport hands it over and the codec refuses it. */
    REQUIRE_FALSE(mcp::is_stale_response(8, 7));
    const auto refused = mcp::parse_json_result(R"({"jsonrpc":"2.0","id":8,"result":{}})", 7);
    REQUIRE_FALSE(refused);
    REQUIRE(refused.error().code == core::ErrorCode::mcp_protocol_error);
    REQUIRE(refused.error().message == "the answer's id is not the request's");
}

TEST_CASE("mcp: late answers to stalled stdio requests are ignored while idle and while a newer request waits",
          "[mcp][stdio]") {
    testing::StdioRig rig(testing::stdio_server(), true, std::chrono::milliseconds{100});

    /* The first three initialize requests are never answered in time; from then on the child answers every request
       with those three late answers first and its own last. */
    std::vector<std::string> late;
    int stalls = 3;
    rig.factory.set_setup([&late, &stalls](testing::FakeChild& child) {
        child.set_handler([&late, &stalls](std::string_view line) {
            auto request = nlohmann::json::parse(line);
            testing::Output output;
            if (stalls > 0 && request.at("method") == "initialize") {
                --stalls;
                late.push_back(testing::standard_answers(request).at(0));
                return output;
            }
            output.insert(output.end(), late.begin(), late.end());
            auto own = testing::standard_answers(request);
            output.insert(output.end(), own.begin(), own.end());
            return output;
        });
    });

    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto timed_out = rig.list();
        REQUIRE_FALSE(timed_out);
        REQUIRE(timed_out.error().code == core::ErrorCode::mcp_unavailable);
        REQUIRE(timed_out.error().message == "the server did not answer before the deadline");
    }
    REQUIRE(late.size() == 3);
    REQUIRE(rig.factory.spawns() == 1);

    /* While no request waits, the late answers are pushed for the reader to take. Which check drops them is not fixed:
       the idle one when the reader has dealt with them before the next request, else the pending request's stale-id
       predicate, on a slow machine. The outcome is the same either way, and what follows does not depend on it. */
    const auto child = rig.factory.child(0);
    std::string pushed;
    for (const auto& answer : late)
        pushed += answer;
    child->push_stdout(pushed);
    REQUIRE(child->wait_stdout_taken(std::chrono::milliseconds{1000}));

    /* While a newer request waits, the same three lines come again before its own answer: all ignored, and the newer
       request still receives its own answer. */
    const auto listed = rig.list();
    REQUIRE(listed);
    REQUIRE(listed->size() == 1);
    REQUIRE(listed->at(0).name == "run");

    /* A following request succeeds on the same child. */
    const auto called = rig.call();
    REQUIRE(called);
    REQUIRE(called->content == "ok");
    REQUIRE(rig.factory.spawns() == 1);
    /* Three stalled initialize lines, then initialize, initialized and tools/list, then tools/call. */
    REQUIRE(child->written().size() == 7);
}

TEST_CASE("mcp: a stdio child that ends is mcp_unavailable and restarts at most once a minute", "[mcp][stdio]") {
    testing::LogCapture logs;
    testing::StdioRig rig;
    bool crash_next = true;
    rig.factory.set_setup([&crash_next](testing::FakeChild& child) {
        if (!crash_next) {
            child.set_handler(
                [](std::string_view line) { return testing::standard_answers(nlohmann::json::parse(line)); });
            return;
        }
        crash_next = false;
        child.set_handler([&child](std::string_view line) {
            auto request = nlohmann::json::parse(line);
            if (request.value("method", "") == "tools/list") {
                /* The server closes its stdout without answering. */
                child.close_stdout();
                return testing::Output{};
            }
            return testing::standard_answers(request);
        });
    });

    const auto crashed = rig.list();
    REQUIRE_FALSE(crashed);
    REQUIRE(crashed.error().code == core::ErrorCode::mcp_unavailable);
    REQUIRE(rig.factory.spawns() == 1);
    /* One Warn names the server and the code. */
    int warnings = 0;
    for (const auto& line : logs.lines()) {
        if (line.contains("mcp: server=local code=mcp_unavailable")) ++warnings;
    }
    REQUIRE(warnings == 1);

    /* Inside the restart window no second child is started: the failure is mcp_unavailable again. */
    const auto refused = rig.list();
    REQUIRE_FALSE(refused);
    REQUIRE(refused.error().code == core::ErrorCode::mcp_unavailable);
    REQUIRE(rig.factory.spawns() == 1);

    /* A minute later the server is started again and the list is answered. */
    rig.clock->advance(std::chrono::minutes{1});
    const auto listed = rig.list();
    REQUIRE(listed);
    REQUIRE(listed->size() == 1);
    REQUIRE(rig.factory.spawns() == 2);
    REQUIRE(rig.factory.child(1)->written().size() == 3);
    REQUIRE(rig.telemetry->count(core::McpTransport::stdio, core::McpServerState::connected) == 1);
}

TEST_CASE("mcp: a stdio command that cannot be started is mcp_unavailable, not a failed start", "[mcp][stdio]") {
    testing::LogCapture logs;
    testing::StdioRig rig;
    rig.factory.fail_next_spawn();

    const auto listed = rig.list();
    REQUIRE_FALSE(listed);
    REQUIRE(listed.error().code == core::ErrorCode::mcp_unavailable);
    REQUIRE(listed.error().message == "the server's process could not be started");
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "mcp: server=local code=mcp_unavailable").empty());
    REQUIRE(rig.factory.spawns() == 1);
    REQUIRE(rig.client->servers().at(0).state == core::McpServerState::failed);

    /* The failed launch counts as the attempt: a retry inside the window starts nothing. */
    const auto refused = rig.list();
    REQUIRE_FALSE(refused);
    REQUIRE(rig.factory.spawns() == 1);

    /* A disabled client starts no child at all and names its server `disabled`. */
    testing::StdioRig disabled(testing::stdio_server(), false);
    const auto off = disabled.list();
    REQUIRE_FALSE(off);
    REQUIRE(off.error().code == core::ErrorCode::mcp_unavailable);
    REQUIRE(off.error().message == "MCP is disabled");
    REQUIRE(disabled.factory.spawns() == 0);
    REQUIRE(disabled.client->servers().at(0).state == core::McpServerState::disabled);
    REQUIRE(disabled.telemetry->count(core::McpTransport::stdio, core::McpServerState::disabled) == 1);
}

TEST_CASE("mcp: stopping the client terminates and reaps every stdio child", "[mcp][stdio]") {
    testing::ManualClock clock;
    testing::FakeFactory factory;
    factory.set_setup([](testing::FakeChild& child) {
        child.set_handler([](std::string_view line) { return testing::standard_answers(nlohmann::json::parse(line)); });
    });
    auto telemetry = std::make_shared<testing::Recorder>();
    mcp::McpClientOptions options;
    options.servers = {testing::stdio_server("a"), testing::stdio_server("b")};
    options.child_factory = [&factory](std::vector<std::string> argv, std::map<std::string, std::string> env) {
        return factory(std::move(argv), std::move(env));
    };
    auto client = std::make_shared<mcp::McpClient>(nullptr, options, telemetry, [&clock] { return clock(); });

    REQUIRE(client->list_tools("a").result());
    REQUIRE(client->list_tools("b").result());
    REQUIRE(factory.spawns() == 2);
    REQUIRE(factory.child(0)->terminate_calls() == 0);
    REQUIRE(factory.child(1)->terminate_calls() == 0);

    client->stop();
    /* Every child was terminated with a positive grace and the reader threads are joined before stop returned. */
    for (std::size_t index = 0; index < 2; ++index) {
        REQUIRE(factory.child(index)->terminate_calls() == 1);
        REQUIRE(factory.child(index)->last_grace() > std::chrono::milliseconds{0});
        INFO(factory.child(index)->written().size());
        REQUIRE_FALSE(factory.child(index)->written().empty());
    }
    /* Idempotent: a second stop terminates nothing again. */
    client->stop();
    REQUIRE(factory.child(0)->terminate_calls() == 1);
    REQUIRE(factory.child(1)->terminate_calls() == 1);
}

/* Every server's requests ran on the client's one thread, so a server that never answered held another server's tool
   call behind it until its own timeout had passed. Each server's requests now have a thread of their own. */
TEST_CASE("mcp: a hung stdio server does not delay another server's tool call", "[mcp][stdio]") {
    /* Server `a` never answers: its child is the first spawned, because its list is the first request. Server `b` is
       the small well-behaved one. The deadlines here are the transport's, on the real steady clock: the rig's
       ManualClock drives only the restart window. */
    std::size_t spawns = 0;
    testing::StdioRig rig({testing::stdio_server("b"), testing::stdio_server("a")}, true,
                          std::chrono::milliseconds{1000});
    rig.factory.set_setup([&spawns](testing::FakeChild& child) {
        if (spawns++ == 0) return;
        child.set_handler([](std::string_view line) { return testing::standard_answers(nlohmann::json::parse(line)); });
    });

    std::atomic<bool> a_done{false};
    /* An expected holds its value by default, a successful empty list, which a's failure cannot be mistaken for. */
    std::expected<std::vector<core::McpToolSpec>, core::Error> a_listed;
    std::jthread a_thread{[&] {
        a_listed = rig.list("a");
        a_done = true;
    }};
    /* a's list is in flight once its child has the initialize line. */
    REQUIRE(wait_for(std::chrono::seconds{10},
                     [&] { return rig.factory.spawns() == 1 && !rig.factory.child(0)->written().empty(); }));

    /* b's call is answered while a's list still waits: a has a second, b needs milliseconds. */
    const auto started = std::chrono::steady_clock::now();
    const auto called = rig.call("b");
    const auto elapsed = std::chrono::steady_clock::now() - started;
    REQUIRE(called);
    REQUIRE(called->content == "ok");
    REQUIRE(elapsed < std::chrono::milliseconds{500});
    REQUIRE_FALSE(a_done.load());

    a_thread.join();
    REQUIRE_FALSE(a_listed.has_value());
    REQUIRE(a_listed.error().code == core::ErrorCode::mcp_unavailable);
    REQUIRE(a_listed.error().message == "the server did not answer before the deadline");

    /* Every request the two children saw carries an id of its own: the counter is shared by the request threads. */
    REQUIRE(rig.factory.spawns() == 2);
    std::vector<std::int64_t> ids;
    for (std::size_t index = 0; index < 2; ++index) {
        for (const auto& line : rig.factory.child(index)->written()) {
            const auto request = nlohmann::json::parse(line);
            if (request.contains("id")) ids.push_back(request.at("id").get<std::int64_t>());
        }
    }
    /* a's initialize, then b's initialize and tools/call; the initialized notification carries no id. */
    REQUIRE(ids.size() == 3);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        for (std::size_t j = i + 1; j < ids.size(); ++j)
            REQUIRE(ids.at(i) != ids.at(j));
    }
}
