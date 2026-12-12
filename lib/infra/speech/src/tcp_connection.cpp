/** @file tcp_connection.cpp The production WyomingConnection: platform::TcpStream read in slices short enough that
    the client notices a cancellation and a deadline between two of them */

#include "speech/wyoming_tts_client.hpp"

#include "platform/tcp_stream.hpp"

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace aw::smlq_sfw::infra::speech {

namespace {

/* How long one read waits before the client looks at its cancellation token and its deadline. Half a second keeps
   the answer prompt, and a shutdown waits at most one slice past its request. */
constexpr std::chrono::milliseconds kReadSlice{500};

class TcpConnection final : public WyomingConnection {
public:
    explicit TcpConnection(platform::TcpStream stream)
        : stream_(std::move(stream)) {}

    [[nodiscard]] std::expected<void, core::Error> write(std::string_view bytes) override {
        if (auto sent = stream_.write_all(bytes); !sent) return failed(sent.error());
        return {};
    }

    [[nodiscard]] std::expected<std::optional<std::size_t>, core::Error> read(char* buffer, std::size_t size) override {
        auto got = stream_.read_some(buffer, size);
        if (!got) {
            /* The socket's own timeout is the slice running out with nothing copied: an empty read, not a failure. */
            if (got.error() == std::errc::timed_out) return std::nullopt;
            return failed(got.error());
        }
        return *got;
    }

private:
    /* The OS's reason is the message; the code is the client's, since it is the client that classifies. */
    [[nodiscard]] static std::unexpected<core::Error> failed(const std::error_code& error) {
        return std::unexpected(core::Error{core::ErrorCode::tts_synthesis_fail, error.message()});
    }

    platform::TcpStream stream_;
};

} // namespace

WyomingConnectionFactory tcp_connections(std::chrono::milliseconds connect_timeout) {
    return [connect_timeout](std::string_view host,
                             std::uint16_t port) -> std::expected<std::unique_ptr<WyomingConnection>, std::string> {
        auto stream = platform::TcpStream::connect(host, port, connect_timeout, kReadSlice);
        if (!stream) return std::unexpected(stream.error().message());
        return std::make_unique<TcpConnection>(std::move(*stream));
    };
}

} // namespace aw::smlq_sfw::infra::speech
