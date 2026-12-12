/** @file tcp_stream.cpp The POSIX half of TcpStream: getaddrinfo, a non-blocking connect waited for by poll() under
    the connect timeout, the stream timeouts as SO_RCVTIMEO/SO_SNDTIMEO, and reads and writes that resume after a
    signal */

#include "platform/tcp_stream.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <netdb.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace aw::smlq_sfw::platform {

namespace {

std::error_code last_error() noexcept {
    return {errno, std::generic_category()};
}

std::error_code timed_out() noexcept {
    return std::make_error_code(std::errc::timed_out);
}

/* fcntl is variadic, as POSIX declares it: the one place this file calls it with a value. */
int set_flags(int handle, int flags) noexcept {
    return ::fcntl(handle, F_SETFL, flags); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
}

/* A wait past what poll()'s int holds is clipped: nobody passes one, and an overflow would be a zero wait. */
int clipped(std::chrono::milliseconds wait) noexcept {
    return static_cast<int>(std::min(wait.count(), static_cast<std::chrono::milliseconds::rep>(INT_MAX)));
}

/* The stream timeout as the socket options take it. */
timeval to_timeval(std::chrono::milliseconds timeout) noexcept {
    const auto count = timeout.count();
    return {.tv_sec = static_cast<time_t>(count / 1000), .tv_usec = static_cast<suseconds_t>((count % 1000) * 1000)};
}

std::error_code set_timeouts(int handle, std::chrono::milliseconds timeout) noexcept {
    const auto value = to_timeval(timeout);
    const auto length = static_cast<socklen_t>(sizeof(value));
    if (::setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, &value, length) == -1) return last_error();
    if (::setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO, &value, length) == -1) return last_error();
    return {};
}

} // namespace

TcpStream::~TcpStream() {
    close();
}

TcpStream::TcpStream(TcpStream&& other) noexcept
    : handle_(std::exchange(other.handle_, kClosed)) {}

TcpStream& TcpStream::operator=(TcpStream&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, kClosed);
    }
    return *this;
}

void TcpStream::close() noexcept {
    if (handle_ == kClosed) return;
    ::close(static_cast<int>(handle_));
    handle_ = kClosed;
}

std::expected<TcpStream, std::error_code> TcpStream::connect(std::string_view host, std::uint16_t port,
                                                             std::chrono::milliseconds connect_timeout,
                                                             std::chrono::milliseconds stream_timeout) {
    const std::string name{host};
    const std::string service = std::to_string(port);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    /* A name that does not resolve is the one failure getaddrinfo reports by its own code and not errno's, so it
       is answered with the errno that says the same thing to the caller. */
    if (::getaddrinfo(name.c_str(), service.c_str(), &hints, &found) != 0) {
        return std::unexpected(std::make_error_code(std::errc::host_unreachable));
    }
    const std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> addresses{found, ::freeaddrinfo};

    std::error_code last = std::make_error_code(std::errc::host_unreachable);
    for (const addrinfo* address = found; address != nullptr; address = address->ai_next) {
        const int handle = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (handle == -1) {
            last = last_error();
            continue;
        }
        /* A blocking connect() has no timeout of its own, so the socket connects without blocking and poll() waits
           for it under the budget; it goes back to blocking before the stream is handed out. */
        const int flags = ::fcntl(handle, F_GETFL, 0); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
        if (flags == -1 || set_flags(handle, flags | O_NONBLOCK) == -1) {
            last = last_error();
            ::close(handle);
            continue;
        }
        std::error_code failed{};
        if (::connect(handle, address->ai_addr, address->ai_addrlen) == -1) {
            if (errno != EINPROGRESS) {
                failed = last_error();
            } else {
                pollfd waiter{};
                waiter.fd = handle;
                waiter.events = POLLOUT;
                const int ready = ::poll(&waiter, 1, clipped(connect_timeout));
                if (ready == 0) {
                    failed = timed_out();
                } else if (ready == -1) {
                    failed = last_error();
                } else {
                    int pending = 0;
                    auto length = static_cast<socklen_t>(sizeof(pending));
                    if (::getsockopt(handle, SOL_SOCKET, SO_ERROR, &pending, &length) == -1) {
                        failed = last_error();
                    } else if (pending != 0) {
                        failed = {pending, std::generic_category()};
                    }
                }
            }
        }
        /* Blocking again however the connect went: a connect that completed at once returns 0, and leaves the
           socket as non-blocking as one still in progress. */
        if (set_flags(handle, flags) == -1 && !failed) failed = last_error();
        if (!failed) failed = set_timeouts(handle, stream_timeout);
        if (failed) {
            last = failed;
            ::close(handle);
            continue;
        }
        return TcpStream{static_cast<std::uintptr_t>(handle)};
    }
    return std::unexpected(last);
}

std::expected<void, std::error_code> TcpStream::write_all(std::string_view bytes) const {
    const int handle = static_cast<int>(handle_);
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t count = ::send(handle, bytes.data() + sent, bytes.size() - sent, 0);
        if (count > 0) {
            sent += static_cast<std::size_t>(count);
            continue;
        }
        /* A signal, or a send buffer that stayed full for the stream timeout: resent from where it stopped. */
        if (count == -1 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return std::unexpected(last_error());
    }
    return {};
}

std::expected<std::size_t, std::error_code> TcpStream::read_some(char* buffer, std::size_t size) const {
    const int handle = static_cast<int>(handle_);
    while (true) {
        const ssize_t count = ::recv(handle, buffer, size, 0);
        if (count > 0) return static_cast<std::size_t>(count);
        if (count == 0) return std::size_t{0};
        if (errno == EINTR) continue;
        /* Nothing was copied: the wait ran out before any byte arrived, and the caller may try again. */
        if (errno == EAGAIN || errno == EWOULDBLOCK) return std::unexpected(timed_out());
        return std::unexpected(last_error());
    }
}

} // namespace aw::smlq_sfw::platform
