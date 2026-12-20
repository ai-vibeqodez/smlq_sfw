/** @file telegram.cpp The telegram section: its nlohmann field map, key table and integral ranges, the two credential
    decoders the channel shares, the database key's shape check, and the rules validate_config() reports for it. */

#include "core/config/telegram.hpp"

#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <ctre.hpp>
#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

/* Macros must live in the type's namespace. */
/* A rate object must be complete: a lone key would silently take RateLimit{}'s default instead of the
   tier's default (e.g. contact_rate's 1/3), so the pair is all-or-nothing. */
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(RateLimit, burst, refill_per_sec)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TelegramConfig, api_id, api_hash, phone, tdlib_db_path, husband_user_id,
                                                auth_max_attempts, connect_timeout_sec, connect_attempts,
                                                receive_failure_limit, proxy, tdlib_db_key, contact_rate, husband_rate,
                                                message_rate, outbound_rate, answer_groups)

namespace {

/* The keys of each object, in the order of the macro directly above: parse_telegram() rejects any other key by name
   instead of ignoring it. nlohmann's from_json skips what it is not told to read, so a typo or a setting this build
   no longer has would otherwise take a default in silence. */
constexpr auto kRateLimitKeys = std::to_array<std::string_view>({"burst", "refill_per_sec"});
constexpr auto kTelegramKeys = std::to_array<std::string_view>(
    {"api_id", "api_hash", "phone", "tdlib_db_path", "husband_user_id", "auth_max_attempts", "connect_timeout_sec",
     "connect_attempts", "receive_failure_limit", "proxy", "tdlib_db_key", "contact_rate", "husband_rate",
     "message_rate", "outbound_rate", "answer_groups"});

constexpr auto kTelegramIntegers = std::to_array<config_detail::IntegralField>({
    {"/api_id", std::numeric_limits<int>::min(), std::numeric_limits<int>::max()},
    {"/husband_user_id", std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max()},
    {"/auth_max_attempts", std::numeric_limits<int>::min(), std::numeric_limits<int>::max()},
    {"/connect_timeout_sec", std::numeric_limits<int>::min(), std::numeric_limits<int>::max()},
    {"/connect_attempts", std::numeric_limits<int>::min(), std::numeric_limits<int>::max()},
    {"/receive_failure_limit", std::numeric_limits<int>::min(), std::numeric_limits<int>::max()},
});

constexpr std::string_view kProxyHelp =
    "telegram.proxy must be a tg://proxy?server=…&port=…&secret=… or "
    "tg://socks?server=…&port=… link (https://t.me/proxy?… and https://t.me/socks?… "
    "work too)";

/* Percent-decoding for query values, the encoding Telegram's link generator uses for user and pass. A malformed
   escape is kept as written: whether the value is acceptable is TDLib's call. */
std::string url_decode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text.at(i) == '%' && i + 2 < text.size()) {
            int value = 0;
            const auto [end, ec] = std::from_chars(text.data() + i + 1, text.data() + i + 3, value, 16);
            if (ec == std::errc{} && end == text.data() + i + 3) {
                out.push_back(static_cast<char>(value));
                i += 2;
                continue;
            }
        }
        out.push_back(text.at(i));
    }
    return out;
}

/* Value of `key` in an `a=1&b=2` query, percent-decoded; empty when absent. */
std::string query_arg(std::string_view query, std::string_view key) {
    for (auto rest = query; !rest.empty();) {
        const auto separator = rest.find('&');
        const auto pair = rest.substr(0, separator);
        rest = separator == std::string_view::npos ? std::string_view{} : rest.substr(separator + 1);
        if (pair.starts_with(key) && pair.size() > key.size() && pair.at(key.size()) == '=') {
            return url_decode(pair.substr(key.size() + 1));
        }
    }
    return {};
}

/* Zero refill would lock a bucket forever, so it is rejected along with burst <= 0. */
std::string check_rate(const char* name, const RateLimit& limit) {
    if (!std::isfinite(limit.burst) || limit.burst <= 0.0) return fmt::format("telegram.{}.burst must be > 0", name);
    if (!std::isfinite(limit.refill_per_sec) || limit.refill_per_sec <= 0.0) {
        return fmt::format("telegram.{}.refill_per_sec must be > 0", name);
    }
    return {};
}

/* TDLib stretches a database key with two PBKDF2 rounds only, on the assumption that it is already random: a
   passphrase would be guessed from the file in hand. Hence hex — the shape `openssl rand -hex` prints — and a
   floor that rules out a few bytes of it. */
constexpr std::size_t kMinTdlibDbKeyBytes = 16;
constexpr std::string_view kDbKeyHelp =
    "telegram.tdlib_db_key must be hex-encoded (make one with `openssl rand -hex 32`)";

/* The shape half of the database key's rule, read without the bytes: an even count of digits and every pair two hex
   digits — from_chars takes no sign and no prefix, and a short read is a bad digit. */
bool is_hex_pairs(std::string_view hex) noexcept {
    if (hex.size() % 2 != 0) return false;
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const char* first = hex.data() + i;
        unsigned value = 0;
        const auto [end, ec] = std::from_chars(first, first + 2, value, 16);
        if (ec != std::errc{} || end != first + 2) return false;
    }
    return true;
}

} // namespace

std::expected<ProxyConfig, std::string> parse_proxy_link(std::string_view link) {
    /* Telegram apps share the https://t.me/… form as readily as the tg:// one; the path and the query are the same. */
    if (link.starts_with("https://t.me/")) {
        link.remove_prefix(std::string_view{"https://t.me/"}.size());
    } else if (link.starts_with("tg://")) {
        link.remove_prefix(std::string_view{"tg://"}.size());
    } else {
        return std::unexpected(std::string{kProxyHelp});
    }
    const bool mtproto = link.starts_with("proxy?");
    if (!mtproto && !link.starts_with("socks?")) return std::unexpected(std::string{kProxyHelp});
    link.remove_prefix(std::string_view{"proxy?"}.size());

    ProxyConfig proxy;
    proxy.kind = mtproto ? ProxyConfig::Kind::mtproto : ProxyConfig::Kind::socks5;
    proxy.server = query_arg(link, "server");
    const auto port = query_arg(link, "port");
    if (proxy.server.empty() || port.empty())
        return std::unexpected(std::string{"telegram.proxy needs server= and port="});
    const auto [end, ec] = std::from_chars(port.data(), port.data() + port.size(), proxy.port);
    if (ec != std::errc{} || end != port.data() + port.size() || proxy.port < 1 || proxy.port > 65535) {
        return std::unexpected(std::string{"telegram.proxy port must be 1-65535"});
    }
    if (mtproto) {
        proxy.secret = query_arg(link, "secret");
        if (proxy.secret.empty())
            return std::unexpected(std::string{"telegram.proxy: a tg://proxy link needs secret="});
    } else {
        proxy.username = query_arg(link, "user");
        proxy.password = query_arg(link, "pass");
    }
    return proxy;
}

bool is_tdlib_db_key_hex(std::string_view hex) noexcept {
    return is_hex_pairs(hex) && hex.size() >= 2 * kMinTdlibDbKeyBytes;
}

std::expected<std::string, std::string> parse_tdlib_db_key(std::string_view hex) {
    if (hex.size() % 2 != 0) return std::unexpected(std::string{kDbKeyHelp});
    std::string bytes(hex.size() / 2, '\0');
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        /* Exactly two hex digits per byte: from_chars takes no sign and no prefix, and a short read is a bad digit. */
        const char* first = hex.data() + (2 * i);
        unsigned value = 0;
        const auto [end, ec] = std::from_chars(first, first + 2, value, 16);
        if (ec != std::errc{} || end != first + 2) return std::unexpected(std::string{kDbKeyHelp});
        bytes.at(i) = static_cast<char>(value);
    }
    if (bytes.size() < kMinTdlibDbKeyBytes) {
        return std::unexpected(fmt::format("telegram.tdlib_db_key must be at least {} bytes ({} hex characters): {}",
                                           kMinTdlibDbKeyBytes, 2 * kMinTdlibDbKeyBytes, kDbKeyHelp));
    }
    return bytes;
}

namespace config_detail {

std::expected<TelegramConfig, std::string> parse_telegram(const nlohmann::json& doc) {
    const auto section = doc.find("telegram");
    if (section == doc.end()) return TelegramConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "telegram.", kTelegramKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        for (const char* rate : {"contact_rate", "husband_rate", "message_rate", "outbound_rate"}) {
            const auto* limit = value_at(*section, fmt::format("/{}", rate));
            if (limit == nullptr || !limit->is_object()) continue;
            if (auto unknown = first_unknown_key(*limit, fmt::format("telegram.{}.", rate), kRateLimitKeys);
                !unknown.empty()) {
                return std::unexpected(fmt::format("unknown key '{}'", unknown));
            }
        }
        if (auto bad = first_bad_integer(*section, "telegram.", kTelegramIntegers); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
    }
    return decode<TelegramConfig>(*section);
}

std::string validate_telegram(const TelegramConfig& cfg) {
    /* Credentials first: the mode templates' placeholders must be named before any derived check fires. */
    if (cfg.api_id <= 0) return "telegram.api_id must be > 0";
    if (!ctre::match<R"([0-9a-fA-F]{32})">(cfg.api_hash)) return "telegram.api_hash must be 32 hexadecimal characters";
    /* The number goes to Telegram as written, and Telegram answers a malformed one only at login time — after the
     * session directory, the proxy and the key were already handled. E.164: a country code never starts with 0, and
     * the number has at most 15 digits. The message names the rule, never the number. */
    if (!cfg.phone.empty() && !ctre::match<R"(\+[1-9][0-9]{4,14})">(cfg.phone)) {
        return "telegram.phone must be an international number — '+' followed by 5-15 digits — or empty to log in by "
               "QR";
    }
    if (cfg.husband_user_id <= 0) return "telegram.husband_user_id must be > 0";
    if (cfg.tdlib_db_path.empty()) return "telegram.tdlib_db_path must be non-empty";
    if (cfg.auth_max_attempts <= 0) return "telegram.auth_max_attempts must be > 0";
    if (cfg.connect_timeout_sec <= 0) return "telegram.connect_timeout_sec must be > 0";
    if (cfg.connect_attempts <= 0) return "telegram.connect_attempts must be > 0";
    if (cfg.receive_failure_limit <= 0) return "telegram.receive_failure_limit must be > 0";
    if (!cfg.proxy.empty()) {
        if (auto proxy = parse_proxy_link(cfg.proxy); !proxy) return proxy.error();
    }
    /* The key's shape, never its bytes: core cannot wipe a string, so the one decode is the channel's, into the
     * SecretString it wipes. The decoder's order picks the message — a key that breaks both rules is named for its
     * shape. */
    if (!cfg.tdlib_db_key.empty() && !is_tdlib_db_key_hex(cfg.tdlib_db_key)) {
        return is_hex_pairs(cfg.tdlib_db_key)
                   ? fmt::format("telegram.tdlib_db_key must be at least {} bytes ({} hex characters): {}",
                                 kMinTdlibDbKeyBytes, 2 * kMinTdlibDbKeyBytes, kDbKeyHelp)
                   : std::string{kDbKeyHelp};
    }
    for (const auto& [name, limit] :
         {std::pair{"contact_rate", cfg.contact_rate}, std::pair{"husband_rate", cfg.husband_rate},
          std::pair{"message_rate", cfg.message_rate}, std::pair{"outbound_rate", cfg.outbound_rate}}) {
        if (auto msg = check_rate(name, limit); !msg.empty()) return msg;
    }
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
