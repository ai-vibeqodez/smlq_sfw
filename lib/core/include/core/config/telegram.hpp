/** @file telegram.hpp RateLimit, ProxyConfig and TelegramConfig, with the two credential decoders the channel shares
    and the shape check that admits the database key without decoding it */

#ifndef CORE_CONFIG_TELEGRAM_HPP
#define CORE_CONFIG_TELEGRAM_HPP

#include "core/types.hpp"

#include <expected>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::core {

/* Token bucket parameters: `burst` tokens max, refilled at `refill_per_sec`. */
struct RateLimit {
    double burst = 1.0;
    double refill_per_sec = 1.0;
};

/* A Telegram proxy share link, parsed: tg://proxy?server=…&port=…&secret=… is MTProto, tg://socks?server=…&port=…
   is SOCKS5 (with optional user= and pass=), and the same two paths under https://t.me/ are accepted too. */
struct ProxyConfig {
    enum class Kind : std::uint8_t { mtproto, socks5 };
    Kind kind = Kind::mtproto;
    std::string server;
    int port = 0;
    /* MTProto: hex or base64url, the dd/ee-prefixed secure forms included. TDLib validates the bytes, the link only
       has to carry the value. Never logged. */
    std::string secret;
    /* SOCKS5 credentials; either may be empty. Never logged. */
    std::string username;
    std::string password;
};

struct TelegramConfig {
    int api_id = 0;
    std::string api_hash;
    /* The account's number in international form (+15551234567): when set, the channel logs in by the code Telegram
     * sends to it instead of by QR. Never logged. */
    std::string phone;
    /* The container path (same as config.base.json): a container that omits the key keeps its session on the
       state volume instead of the image's read-only working directory. Local runs set their own. */
    std::string tdlib_db_path = "/var/lib/smlq/tdlib_db";
    UserId husband_user_id = 0;
    /* How many times a rejected login code or 2FA password may be entered before the channel fails. */
    int auth_max_attempts = 3;
    /* TDLib's connect timeout in seconds; the LLM's 2 s connect is LlamaClientOptions::connect_timeout. */
    int connect_timeout_sec = 60;
    /* Connect windows tolerated before the failure is terminal: a blip costs one window, a blocked network
       costs all of them. Reaching ready resets the count. A session authorised from disk but unable to reach
       Telegram must fail loudly, not sit in silence — just not on the first hiccup. */
    int connect_attempts = 5;
    /* Receive iterations in a row that may throw — a handler, or the bus refusing the event — before the channel
       fails terminally. A response handled cleanly starts the count over; an idle receive does not, so a bus that
       refuses every event reaches the limit however sparse the traffic is. */
    int receive_failure_limit = 3;
    /* Proxy share link (see ProxyConfig); empty connects directly. TDLib remembers the enabled proxy in its session
       directory, so the channel disables whatever an earlier link left behind whenever this is empty. */
    std::string proxy;
    /* Hex-encoded key TDLib encrypts its session database with (database_encryption_key); make one with
       `openssl rand -hex 32`. The database holds the account's authorisation key, and an empty key here means
       TDLib's own default — a fixed string published in its source — so anyone who can read the directory is the
       account. A session made under another key cannot be opened (TDLib answers 401) and is never re-keyed: the
       channel fails with the migration step. Never logged. */
    std::string tdlib_db_key;
    /* Inbound per-sender quotas: strict for contacts, generous for the husband. */
    RateLimit contact_rate{3.0, 1.0 / 3.0};
    RateLimit husband_rate{20.0, 2.0};
    /* Per-chat ceiling on sendMessage: two replies at once, then one every 3 seconds. */
    RateLimit message_rate{2.0, 1.0 / 3.0};
    /* Process-wide ceiling on every throttled outbound TDLib request (messages, typing, read receipts): 20 a minute. */
    RateLimit outbound_rate{20.0, 20.0 / 60.0};
    /* Whether a message in a group or a channel is answered at all. Off by default: a reply in a group is a broadcast,
       never an accident (RULE-CHAT-12). It opens answering only — a management operation is the owner's command
       whatever it says. Restart-only on a reload: the filter's rules are cut when the channel is built. */
    bool answer_groups = false;
};

/** Parses a proxy share link: tg://proxy?…, tg://socks?…, or the same paths under https://t.me/. The error names the
 *  rule broken and never echoes the link, which carries the secret. */
std::expected<ProxyConfig, std::string> parse_proxy_link(std::string_view link);

/** Whether telegram.tdlib_db_key has the shape parse_tdlib_db_key accepts — even-length hex, at least 16 bytes —
 *  decided on the text alone. Validation cannot wipe a string it builds (core links no platform), so it never
 *  builds the bytes: the channel decodes, once, into the SecretString it wipes. */
[[nodiscard]] bool is_tdlib_db_key_hex(std::string_view hex) noexcept;

/** Decodes telegram.tdlib_db_key (hex, at least 16 bytes) to the bytes TDLib takes. The error names the rule
 *  broken and never echoes the key. */
std::expected<std::string, std::string> parse_tdlib_db_key(std::string_view hex);

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_TELEGRAM_HPP
