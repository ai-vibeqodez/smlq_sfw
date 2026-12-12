/** @file speech_cache.hpp SpeechCache — the bounded store of synthesized notes on disk, and the key a note is kept
    under */

#ifndef INFRA_SPEECH_SPEECH_CACHE_HPP
#define INFRA_SPEECH_SPEECH_CACHE_HPP

/* Private to infra/speech. Why it exists at all: a note is seconds of synthesis at the Piper service, and the same
   sentence is asked for again — a phrase she says often, a turn that is retried — so a note is synthesized once and
   read back afterwards, across restarts. A store of its own and not Hearing's: that one holds texts in memory, this
   one holds audio in files, under bounds of its own. One file per note, named by its key, so a file is an entry and
   nothing else is. */

#include "core/telemetry/itelemetry.hpp"
#include "core/trace_id.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::speech {

/* The key a note is kept under: the SHA-256, hex-encoded, of what the note is — the engine, the engine's version as
   the service's own info names it, the voice, the speed and the text — and of nothing about who asked: a trace id, a
   chat and a secret have no place in it. The voice and the text are trimmed of the whitespace at their ends, and the
   speed is written as its shortest decimal, so 1, 1.0 and 1.000 are one key; the inside of the text is left alone,
   since a line break is a pause to the engine. The digest is also all a log line may name. */
[[nodiscard]] std::string speech_cache_key(std::string_view engine, std::string_view engine_version,
                                           std::string_view voice, double speed, std::string_view text);

/* At most `max_entries` notes and `max_bytes` of them in one directory, the oldest written evicted first — by each
   file's own write time, which is what survives a restart. A note bigger than the whole byte bound is not kept: it
   would evict everything and still not fit. A note is written to a temporary file and renamed into place, so a crash
   leaves no half-written entry — at worst a temporary file, which is no entry. A note is checked to be the OGG/Opus
   container it was stored as before it is returned, and one that is not is dropped: a miss. Every failure is one
   `Warn` under `tts_cache_error`, and the request goes on without the cache — nothing here is ever a failed reply.
   Not thread-safe: the client's one worker thread is its only caller. */
class SpeechCache {
public:
    SpeechCache(std::filesystem::path dir, std::size_t max_entries, std::size_t max_bytes,
                std::shared_ptr<core::ITelemetry> telemetry);

    /* `key` is speech_cache_key's output and nothing else: it is a file name here. The note kept under it, or
       nothing: there is none, or it could not be read, or it is not a container. */
    [[nodiscard]] std::optional<std::string> find(const std::string& key, core::TraceId trace_id);
    /* Keeps `audio` as the note under `key` — in place of the one there — then evicts until both bounds hold. */
    void put(const std::string& key, std::string_view audio, core::TraceId trace_id);

    /* The directory as it is now: one walk each, the same the bounds are enforced on. */
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t bytes() const;

private:
    /* One file of the directory that is an entry. */
    struct Entry {
        std::string name;
        std::size_t bytes = 0;
        std::filesystem::file_time_type written;
    };

    /* Every entry, the oldest written first: the one a bound is about to cross is at the front. */
    [[nodiscard]] std::vector<Entry> entries() const;
    /* Removes the oldest of `found` until both bounds hold, then reports what is left. An entry whose file cannot
       be removed stays counted — it is on disk — and the one `Warn` says how many. */
    void fit(const std::vector<Entry>& found, core::TraceId trace_id);
    [[nodiscard]] std::filesystem::path path_of(std::string_view key) const;

    std::filesystem::path dir_;
    std::size_t max_entries_;
    std::size_t max_bytes_;
    std::shared_ptr<core::ITelemetry> telemetry_;
};

} // namespace aw::smlq_sfw::infra::speech

#endif // INFRA_SPEECH_SPEECH_CACHE_HPP
