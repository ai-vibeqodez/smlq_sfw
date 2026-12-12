/** @file speech_cache.cpp the key of what a note is; the directory walked, bounded and reported; the note written
    through a temporary file, renamed into place and checked before it is returned */

#include "speech_cache.hpp"

#include "opus_encoder.hpp"

#include "platform/private_dir.hpp"
#include "sha256/sha256.hpp"
#include "telemetry/logger.hpp"

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::speech {

namespace {

/* An entry's file name: the 64 hex digits of a SHA-256 and the container's extension. Anything else in the directory
   is not an entry — a temporary file a crash left half-written included — and is left where it is. */
constexpr std::size_t kKeyBytes = 64;
constexpr std::string_view kEntrySuffix = ".opus";
constexpr std::string_view kTemporarySuffix = ".tmp";

[[nodiscard]] bool is_entry_name(std::string_view name) {
    const auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    return name.size() == kKeyBytes + kEntrySuffix.size() && name.ends_with(kEntrySuffix) &&
           std::ranges::all_of(name.substr(0, kKeyBytes), hex);
}

/* ASCII whitespace only: the C locale would call other bytes space under a single-byte locale, and a continuation
   byte of a Cyrillic letter is one of them. */
[[nodiscard]] bool is_space(char c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

[[nodiscard]] std::string_view trimmed(std::string_view text) {
    while (!text.empty() && is_space(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && is_space(text.back()))
        text.remove_suffix(1);
    return text;
}

/* One cache failure: a `Warn` under the cache's own code, naming the trace, the key's digest and the reason — never
   the text, never a byte of the audio. */
void warn(core::TraceId trace_id, std::string_view what) {
    tel::Warn("speech: the cache failed trace_id={} code={}: {}", trace_id,
              core::Error{core::ErrorCode::tts_cache_error, std::string{what}}.code_name(), what);
}

/* A file read whole and exactly, or nothing: a file that cannot be opened or that fails under the read. */
[[nodiscard]] std::optional<std::string> read_file(const std::filesystem::path& path, std::size_t expected) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return std::nullopt;
    std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (in.bad() || bytes.size() != expected) return std::nullopt;
    return bytes;
}

} // namespace

std::string speech_cache_key(std::string_view engine, std::string_view engine_version, std::string_view voice,
                             double speed, std::string_view text) {
    /* The speed as the fewest digits that read back as the same number, with no locale in the way. The caller
       checked it to be a finite number in 0.5-2.0 before asking; to_chars cannot fail on one. */
    std::array<char, 64> digits{};
    const auto written = std::to_chars(digits.data(), digits.data() + digits.size(), speed);
    const std::string pace{digits.data(), written.ptr};
    /* The five pieces as one JSON array: an encoding in which no piece can end where another begins — a separator
       byte would be defeated by the same byte inside the text. */
    const nlohmann::json material =
        nlohmann::json::array({std::string{engine}, std::string{engine_version}, std::string{trimmed(voice)}, pace,
                               std::string{trimmed(text)}});
    return shared::sha256_hex(material.dump());
}

SpeechCache::SpeechCache(std::filesystem::path dir, std::size_t max_entries, std::size_t max_bytes,
                         std::shared_ptr<core::ITelemetry> telemetry)
    : dir_(std::move(dir)),
      max_entries_(max_entries),
      max_bytes_(max_bytes),
      telemetry_(std::move(telemetry)) {
    /* What a previous run left is the cache, under the bounds as they are now: a bound lowered since the last run
       evicts here, with no request behind it. A directory that cannot be read is simply empty for now; the first
       note that cannot be written into it is what reports it. */
    fit(entries(), core::TraceId{});
}

std::optional<std::string> SpeechCache::find(const std::string& key, core::TraceId trace_id) {
    const auto path = path_of(key);
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        /* No such note is the ordinary miss. Anything else is the directory's fault and is said once. */
        if (ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory) {
            warn(trace_id, fmt::format("a note kept under {} could not be looked up: {}", key, ec.message()));
        }
        return std::nullopt;
    }
    auto audio = read_file(path, static_cast<std::size_t>(size));
    if (!audio) {
        warn(trace_id, fmt::format("a note kept under {} could not be read", key));
    } else if (auto checked = check_ogg_opus(*audio); !checked) {
        warn(trace_id, fmt::format("a note kept under {} is not an OGG/Opus container: {}", key, checked.error()));
        audio.reset();
    }
    if (audio) return audio;
    /* What is not a note is dropped, so it costs no bound and is not looked at again; the next request for the same
       words synthesizes it anew. */
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    fit(entries(), trace_id);
    return std::nullopt;
}

void SpeechCache::put(const std::string& key, std::string_view audio, core::TraceId trace_id) {
    if (audio.empty()) return;
    if (audio.size() > max_bytes_) {
        tel::Debug("speech: a note past the cache's byte bound is not kept trace_id={} bytes={}", trace_id,
                   audio.size());
        return;
    }
    const auto fail = [&key, trace_id](std::string what) {
        warn(trace_id, "a note under " + key + " could not be kept: " + what);
    };
    if (auto made = platform::ensure_private_directory(dir_); !made) {
        fail("the directory could not be made: " + made.error().message());
        return;
    }
    const auto path = path_of(key);
    auto temporary = path;
    temporary += kTemporarySuffix;
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) {
            fail("the file could not be opened");
            return;
        }
        out.write(audio.data(), static_cast<std::streamsize>(audio.size()));
        /* The close flushes: a disk that filled up reports it here and not from a destructor. */
        out.close();
        if (out.fail()) {
            fail("the bytes could not be written");
            return;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temporary, path, ec);
    if (ec) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        fail("the file could not be moved into place: " + ec.message());
        return;
    }
    fit(entries(), trace_id);
}

std::size_t SpeechCache::size() const {
    return entries().size();
}

std::size_t SpeechCache::bytes() const {
    std::size_t total = 0;
    for (const auto& entry : entries())
        total += entry.bytes;
    return total;
}

std::vector<SpeechCache::Entry> SpeechCache::entries() const {
    std::vector<Entry> found;
    std::error_code ec;
    for (std::filesystem::directory_iterator it{dir_, ec}, end; it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (!is_entry_name(name) || !it->is_regular_file(ec)) continue;
        const auto bytes = it->file_size(ec);
        if (ec) continue;
        const auto written = it->last_write_time(ec);
        if (ec) continue;
        found.push_back(Entry{.name = name, .bytes = static_cast<std::size_t>(bytes), .written = written});
    }
    /* The write time, then the name: two files written in one tick of a coarse clock keep a fixed order. */
    std::ranges::sort(found, {}, [](const Entry& entry) { return std::tie(entry.written, entry.name); });
    return found;
}

void SpeechCache::fit(const std::vector<Entry>& found, core::TraceId trace_id) {
    std::size_t kept = found.size();
    std::size_t total = 0;
    for (const auto& entry : found)
        total += entry.bytes;
    std::size_t stuck = 0;
    for (auto it = found.begin(); it != found.end() && (kept > max_entries_ || total > max_bytes_); ++it) {
        std::error_code ec;
        std::filesystem::remove(dir_ / it->name, ec);
        if (ec) {
            ++stuck;
            continue;
        }
        --kept;
        total -= it->bytes;
    }
    if (stuck > 0) {
        warn(trace_id, fmt::format("{} old notes a bound refused could not be removed", stuck));
    }
    telemetry_->set_tts_cache_bytes(total);
}

std::filesystem::path SpeechCache::path_of(std::string_view key) const {
    return dir_ / fmt::format("{}{}", key, kEntrySuffix);
}

} // namespace aw::smlq_sfw::infra::speech
