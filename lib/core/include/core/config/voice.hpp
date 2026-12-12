/** @file voice.hpp VoiceConfig — whether she speaks at all, the one engine that synthesizes, where it listens inside
    Compose, the most text one voice note may carry, and where the notes are cached and within what bounds */

#ifndef CORE_CONFIG_VOICE_HPP
#define CORE_CONFIG_VOICE_HPP

#include "core/config/address.hpp"

#include <cstdint>
#include <string>

namespace aw::smlq_sfw::core {

/* What the speech client reads (docs/LLM.md § Speech: the synthesizer). `enabled` false is the documented "no
   voice": the composition root builds no client, so the tool of the voice phase is not registered and nothing
   connects to the service. */
struct VoiceConfig {
    /* On by default: the Piper service is part of every run that starts the model servers, and a request is made
       only when something asks for a voice note. */
    bool enabled = true;
    /* The engine this build speaks to. `piper` is the one there is — the Wyoming Piper service of the Compose
       graph — and the composition root picks the client by it; another name is a typo and fails the start. It is
       part of the speech cache's key, so a new engine invalidates what was synthesized before. */
    std::string engine = "piper";
    /* Where the service listens inside Compose; a bot run on the host writes `tcp://127.0.0.1:10200`
       (docs/DOCKER.md § Profiles). Checked by the type's rule whether or not voice is enabled. */
    TcpEndpoint endpoint = TcpEndpoint::parse("tcp://tts:10200").value();
    /* The most text one request carries, in code points, checked by the client before a connection is opened:
       about a minute of speech, the length a messenger voice note is meant to be — and the bound on what one
       request makes the service say. A whole number >= 1; voice's off switch is `enabled`, not a zero here. */
    std::uint32_t max_chars = 1000;
    /* Where synthesized notes are kept between requests and across restarts, default `/var/lib/smlq/tts-cache` on
       the state volume; a bot run on the host writes `data/tts-cache`. One file per note, named by the SHA-256 of
       what it is. Empty is the documented "no cache": every request is synthesized, and nothing is read or written.
       A non-empty value must carry no control byte, because it is logged. Checked whether or not voice is enabled. */
    std::string cache_dir = "/var/lib/smlq/tts-cache";
    /* The two bounds of that directory: at most this many notes, and at most this many bytes of them, the oldest
       written evicted first. A note bigger than the whole bound is not kept. Both whole numbers >= 1; the cache's off
       switch is the empty `cache_dir`, not a zero here. */
    std::uint32_t cache_max_entries = 2000;
    std::uint64_t cache_max_bytes = std::uint64_t{2} << 30U;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_VOICE_HPP
