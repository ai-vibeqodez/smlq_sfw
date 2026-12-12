/** @file tcp_stream.hpp TcpStream — one blocking TCP connection whose every wait is bounded: the byte stream a client
    that does not speak HTTP reads a service's own protocol from and writes its frames to */

#ifndef PLATFORM_TCP_STREAM_HPP
#define PLATFORM_TCP_STREAM_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>
#include <system_error>

namespace aw::smlq_sfw::platform {

/** One TCP connection: opened by connect(), closed by destruction or by a move away from it. A write sends all of
 *  its bytes or stops at the error; a read waits at most the stream timeout for some bytes and never fills more than
 *  the buffer. The errors are the OS's own (std::system_category on Win32, std::generic_category on POSIX), except
 *  that a wait which ran out is std::errc::timed_out — and a read reports it having copied nothing, so its caller
 *  may simply try again. A signal interrupts nothing: a read or write stopped by one resumes. One reader and one
 *  writer at a time. */
class TcpStream {
public:
    /* A connection to `host` — a DNS name or an IPv4 literal — on `port`, or the error that stopped it: the name not
     * resolved (std::errc::host_unreachable), no connection within `connect_timeout` (timed_out), refused, or
     * unreachable. Every later read and write waits at most `stream_timeout`. */
    [[nodiscard]] static std::expected<TcpStream, std::error_code> connect(std::string_view host, std::uint16_t port,
                                                                           std::chrono::milliseconds connect_timeout,
                                                                           std::chrono::milliseconds stream_timeout);

    ~TcpStream();

    TcpStream(TcpStream&& other) noexcept;
    TcpStream& operator=(TcpStream&& other) noexcept;
    TcpStream(const TcpStream&) = delete;
    TcpStream& operator=(const TcpStream&) = delete;

    /* Sends all of `bytes`, or the error that stopped it. */
    /* ponytail: a write waits for a peer that stops reading — a slice-bounded write its caller retries */
    [[nodiscard]] std::expected<void, std::error_code> write_all(std::string_view bytes) const;

    /* Up to `size` bytes into `buffer`, `size` positive: zero means the peer closed the connection, and
     * std::errc::timed_out means none arrived within the stream timeout and nothing was copied. */
    [[nodiscard]] std::expected<std::size_t, std::error_code> read_some(char* buffer, std::size_t size) const;

private:
    /* The OS handle as one portable word: a POSIX descriptor (-1) and a Win32 SOCKET (INVALID_SOCKET) are both all
       ones when closed, whichever width the platform gives them. */
    static constexpr std::uintptr_t kClosed = ~std::uintptr_t{0};

    explicit TcpStream(std::uintptr_t handle) noexcept
        : handle_(handle) {}

    void close() noexcept;

    std::uintptr_t handle_ = kClosed;
};

} // namespace aw::smlq_sfw::platform

#endif // PLATFORM_TCP_STREAM_HPP
