/** @file opensocket_test.cpp The one http test that dials a real socket: a request that refuses non-public addresses
    opens none to a loopback listener, and the same request without the refusal puts its connection in the listener's
    backlog. POSIX-only: CMake compiles it only where the POSIX half of lib/platform is built, so a Windows build
    carries no Winsock copy of this listener that no test run has ever exercised. The decision itself — every range,
    both families — is public_address_test.cpp, which runs on both hosts. */

#include "http/http_transport.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <netdb.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace aw::smlq_sfw::infra::http {

namespace {

using namespace std::chrono_literals;

/* A listener on the loopback, on a port the kernel picks, that never accepts: a client's connect completes into its
   backlog while its request is never answered. Non-blocking from its creation, so asking for a queued connection
   returns at once. */
struct NeverAccepts final {
    int fd = -1;
    /* The port the kernel picked, as the text the address carries. */
    std::string port;

    /* The connection waiting in the backlog, to be closed by the caller, or -1 when there is none. */
    [[nodiscard]] int queued() const { return ::accept(fd, nullptr, nullptr); }

    ~NeverAccepts() { ::close(fd); }
};

/* The address getaddrinfo built for the loopback, freed with the scope it was asked in. The parameter cannot reuse
   the member's name: GCC's -Wshadow flags a constructor parameter that hides a field. */
struct Resolved final {
    explicit Resolved(addrinfo* found)
        : info(found) {}
    Resolved(const Resolved&) = delete;
    Resolved& operator=(const Resolved&) = delete;
    ~Resolved() { ::freeaddrinfo(info); }

    addrinfo* info;
};

/* bind, listen and getsockname all take the sockaddr getaddrinfo builds for the loopback, so no address of this
   file's own is cast into one. */
NeverAccepts listen_on_loopback() {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;
    addrinfo* found = nullptr;
    REQUIRE(::getaddrinfo("127.0.0.1", "0", &hints, &found) == 0);
    Resolved loopback{found};
    const int fd =
        ::socket(loopback.info->ai_family, loopback.info->ai_socktype | SOCK_NONBLOCK, loopback.info->ai_protocol);
    REQUIRE(fd >= 0);
    REQUIRE(::bind(fd, loopback.info->ai_addr, loopback.info->ai_addrlen) == 0);
    REQUIRE(::getsockname(fd, loopback.info->ai_addr, &loopback.info->ai_addrlen) == 0);
    REQUIRE(::listen(fd, 1) == 0);
    /* The port the kernel picked, read back from the bound socket as the text the address carries. */
    std::array<char, 16> service{};
    REQUIRE(::getnameinfo(loopback.info->ai_addr, loopback.info->ai_addrlen, nullptr, 0, service.data(),
                          static_cast<socklen_t>(service.size()), NI_NUMERICSERV) == 0);
    return NeverAccepts{fd, std::string{service.data()}};
}

} // namespace

/* Pins docs/LLM.md § The transport, "a request that asks for it refuses a non-public address at connect": with the flag
   set, the transport opens no socket to a loopback listener and answers `http_unavailable` with the fixed message;
   with it unset, the connection is made and sits in the listener's backlog while the request waits out its deadline.
   The first run is the whole point of the flag: the loopback address reached the transport under a public scheme, and
   nothing was dialled. */
TEST_CASE("http: a request that refuses non-public addresses opens no socket to a loopback listener", "[http]") {
    const NeverAccepts listener = listen_on_loopback();
    auto transport = make_curl_transport([] { return std::chrono::steady_clock::now(); });
    REQUIRE(transport);
    const auto url = fmt::format("http://127.0.0.1:{}/", listener.port);

    HttpRequest request;
    request.url = url;
    request.total_timeout = 500ms;
    request.trace_id = "0123456789abcdef";
    request.refuse_non_public_addresses = true;
    const auto refused = transport->get(std::move(request));
    REQUIRE(!refused);
    CHECK(refused.error().code == core::ErrorCode::http_unavailable);
    CHECK(refused.error().message == kNonPublicAddress);
    CHECK(refused.error().trace_id == "0123456789abcdef");
    /* Nothing was dialled: the backlog is empty, which on a non-blocking listener is EAGAIN. Both are read before any
       assertion: a reporter call could overwrite `errno`. */
    const int backlog = listener.queued();
    const int backlog_errno = errno;
    CHECK(backlog == -1);
    CHECK((backlog_errno == EAGAIN || backlog_errno == EWOULDBLOCK));

    /* The same request without the refusal: the connection is made — it sits in the backlog — and the listener never
       answering is what ends the call, by its deadline. */
    HttpRequest plain;
    plain.url = url;
    plain.total_timeout = 500ms;
    plain.trace_id = "0123456789abcdef";
    const auto unanswered = transport->get(std::move(plain));
    REQUIRE(!unanswered);
    CHECK(unanswered.error().code == core::ErrorCode::http_timeout);
    const int queued = listener.queued();
    REQUIRE(queued >= 0);
    ::close(queued);
    CHECK(listener.queued() == -1);
}

} // namespace aw::smlq_sfw::infra::http
