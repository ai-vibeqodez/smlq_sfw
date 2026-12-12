/** @file tcp_stream.cpp The Win32 half of TcpStream: Winsock started once per process, GetAddrInfoW, a non-blocking
    connect waited for by select() under the connect timeout, the stream timeouts as SO_RCVTIMEO and SO_SNDTIMEO in
    milliseconds, and reads and writes that resume after an interruption */

#include "platform/tcp_stream.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace aw::smlq_sfw::platform {

namespace {

std::error_code last_error() noexcept {
    return {::WSAGetLastError(), std::system_category()};
}

/* Winsock is started once per process and never stopped: a static starts it before the first connection, so no
   stream can outlive the session it was made under and nothing at exit touches a socket that is still in use. The
   OS reclaims the session with the process. */
std::error_code ensure_winsock() noexcept {
    static const std::error_code started = [] {
        WSADATA data{};
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0 ? std::error_code{} : last_error();
    }();
    return started;
}

std::error_code timed_out() noexcept {
    return std::make_error_code(std::errc::timed_out);
}

std::error_code set_timeouts(SOCKET handle, std::chrono::milliseconds timeout) noexcept {
    /* The Winsock options take a DWORD of milliseconds. */
    const auto milliseconds = static_cast<DWORD>(timeout.count());
    const auto length = static_cast<int>(sizeof(milliseconds));
    if (::setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&milliseconds), length) ==
        SOCKET_ERROR) {
        return last_error();
    }
    if (::setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&milliseconds), length) ==
        SOCKET_ERROR) {
        return last_error();
    }
    return {};
}

std::wstring widened(std::string_view ascii) {
    return std::wstring{ascii.begin(), ascii.end()};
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
    ::closesocket(static_cast<SOCKET>(handle_));
    handle_ = kClosed;
}

std::expected<TcpStream, std::error_code> TcpStream::connect(std::string_view host, std::uint16_t port,
                                                             std::chrono::milliseconds connect_timeout,
                                                             std::chrono::milliseconds stream_timeout) {
    if (auto started = ensure_winsock(); started) return std::unexpected(started);

    /* The host was checked to be ASCII letters, digits, dots and hyphens, so the widening is the identity. */
    const std::wstring name = widened(host);
    const std::wstring service = widened(std::to_string(port));
    addrinfoW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfoW* found = nullptr;
    if (::GetAddrInfoW(name.c_str(), service.c_str(), &hints, &found) != 0) {
        return std::unexpected(last_error());
    }
    const std::unique_ptr<addrinfoW, decltype(&::FreeAddrInfoW)> addresses{found, ::FreeAddrInfoW};

    std::error_code last = std::make_error_code(std::errc::host_unreachable);
    for (const addrinfoW* address = found; address != nullptr; address = address->ai_next) {
        const SOCKET handle = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (handle == INVALID_SOCKET) {
            last = last_error();
            continue;
        }
        /* A blocking connect() has no timeout of its own, so the socket connects without blocking and select()
           waits for it under the budget; it goes back to blocking before the stream is handed out. */
        u_long nonblocking = 1;
        std::error_code failed{};
        if (::ioctlsocket(handle, FIONBIO, &nonblocking) == SOCKET_ERROR) {
            failed = last_error();
        }
        if (!failed && ::connect(handle, address->ai_addr, static_cast<int>(address->ai_addrlen)) == SOCKET_ERROR) {
            if (::WSAGetLastError() != WSAEWOULDBLOCK) {
                failed = last_error();
            } else {
                fd_set writable;
                fd_set failed_set;
                FD_ZERO(&writable);
                FD_ZERO(&failed_set);
                FD_SET(handle, &writable);
                FD_SET(handle, &failed_set);
                const auto wait = static_cast<long>(connect_timeout.count());
                timeval budget{};
                budget.tv_sec = wait / 1000;
                budget.tv_usec = (wait % 1000) * 1000;
                const int ready = ::select(0, nullptr, &writable, &failed_set, &budget);
                if (ready == 0) {
                    failed = timed_out();
                } else if (ready == SOCKET_ERROR) {
                    failed = last_error();
                } else {
                    int pending = 0;
                    auto length = static_cast<int>(sizeof(pending));
                    if (::getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&pending), &length) ==
                        SOCKET_ERROR) {
                        failed = last_error();
                    } else if (pending != 0) {
                        failed = {pending, std::system_category()};
                    }
                }
            }
        }
        /* Blocking again however the connect went: a connect that completed at once returns 0, and leaves the socket
           as non-blocking as one still in progress. */
        nonblocking = 0;
        if (::ioctlsocket(handle, FIONBIO, &nonblocking) == SOCKET_ERROR && !failed) failed = last_error();
        if (!failed) failed = set_timeouts(handle, stream_timeout);
        if (failed) {
            last = failed;
            ::closesocket(handle);
            continue;
        }
        return TcpStream{static_cast<std::uintptr_t>(handle)};
    }
    return std::unexpected(last);
}

std::expected<void, std::error_code> TcpStream::write_all(std::string_view bytes) const {
    const SOCKET handle = static_cast<SOCKET>(handle_);
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const int count = ::send(handle, bytes.data() + sent, static_cast<int>(bytes.size() - sent), 0);
        if (count > 0) {
            sent += static_cast<std::size_t>(count);
            continue;
        }
        /* An interruption, or a send buffer that stayed full for the stream timeout: resent from where it stopped. */
        if (count == SOCKET_ERROR) {
            const int error = ::WSAGetLastError();
            if (error == WSAEINTR || error == WSAETIMEDOUT) continue;
            return std::unexpected(std::error_code{error, std::system_category()});
        }
        return std::unexpected(last_error());
    }
    return {};
}

std::expected<std::size_t, std::error_code> TcpStream::read_some(char* buffer, std::size_t size) const {
    const SOCKET handle = static_cast<SOCKET>(handle_);
    const int wanted = static_cast<int>(std::min(size, static_cast<std::size_t>(INT_MAX)));
    while (true) {
        const int count = ::recv(handle, buffer, wanted, 0);
        if (count > 0) return static_cast<std::size_t>(count);
        if (count == 0) return std::size_t{0};
        const int error = ::WSAGetLastError();
        if (error == WSAEINTR) continue;
        /* Nothing was copied: the wait ran out before any byte arrived, and the caller may try again. */
        if (error == WSAETIMEDOUT) return std::unexpected(timed_out());
        return std::unexpected(std::error_code{error, std::system_category()});
    }
}

} // namespace aw::smlq_sfw::platform
