/** @file speech_cache_test.cpp the key of what a note is, and the directory as a store: both bounds by age, a
    temporary file that is no entry, a note that is not a container, and what survives a restart */

#include "speech_cache.hpp"

#include "log_capture.hpp"
#include "opus_encoder.hpp"
#include "scratch_dir.hpp"
#include "wyoming_fake.hpp"

#include "core/trace_id.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::speech {
namespace {

namespace testing = aw::smlq_sfw::infra::speech::testing;

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
}

/* A real note: a sine wave of `samples` input samples, encoded as the client encodes one. */
std::string note(std::size_t samples) {
    std::vector<std::int16_t> pcm;
    pcm.reserve(samples);
    for (std::size_t n = 0; n < samples; ++n) {
        pcm.push_back(static_cast<std::int16_t>(
            std::lround(8000.0 * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(n) / 22050.0))));
    }
    auto ogg = encode_ogg_opus(pcm, 22050, 1.0);
    REQUIRE(ogg.has_value());
    return *ogg;
}

/* The key of a note that says one letter. */
std::string key_of(char letter) {
    return speech_cache_key("piper", "2.5.5", "", 1.0, std::string{letter});
}

/* Back-dates a kept note, as a note kept an hour ago would be: the age a restart reads is the file's write time. */
void age(const testing::ScratchDir& dir, const std::string& key, std::chrono::hours ago) {
    const auto written = std::filesystem::file_time_type::clock::now() - ago;
    std::filesystem::last_write_time(dir.file(key + ".opus"), written);
}

std::size_t warns(testing::LogCapture& logs) {
    std::size_t count = 0;
    for (const auto& line : logs.lines()) {
        if (line.starts_with("[warning] ") && line.contains("code=tts_cache_error")) ++count;
    }
    return count;
}

} // namespace

/* The key is what the note is (docs/LLM.md § Speech: the synthesizer): a new engine version, another engine, another
   voice, another speed or other words are another note. The signature is the other half of the rule — a trace id, a
   chat and a secret are not among its parameters, so none can reach a file name. */
TEST_CASE("speech: a note's key is the digest of what it is, the same from one run to the next", "[speech][cache]") {
    const std::string text = "Привет, как дела?";
    const auto key = speech_cache_key("piper", "2.5.5", "ru_RU-dmitri-medium", 1.0, text);
    REQUIRE(key.size() == 64);
    CHECK(key.find_first_not_of("0123456789abcdef") == std::string::npos);
    /* Pinned: the encoding of the five pieces is the file name of every note ever kept, so it changes on purpose. */
    CHECK(key == "545bbd77d2c1856559950519ba24a734f3ea55fae65173b3aff6b91eff65d5c5");
    CHECK(key != speech_cache_key("piper", "2.5.6", "ru_RU-dmitri-medium", 1.0, text));
    CHECK(key != speech_cache_key("rhvoice", "2.5.5", "ru_RU-dmitri-medium", 1.0, text));
    CHECK(key != speech_cache_key("piper", "2.5.5", "ru_RU-irina-medium", 1.0, text));
    CHECK(key != speech_cache_key("piper", "2.5.5", "", 1.0, text));
    CHECK(key != speech_cache_key("piper", "2.5.5", "ru_RU-dmitri-medium", 1.5, text));
    CHECK(key != speech_cache_key("piper", "2.5.5", "ru_RU-dmitri-medium", 1.0, "Привет, как дела"));

    /* Normalized: the whitespace at the two ends and the spelling of the speed are not part of a note. The inside of
       the text is left as it is — two spaces and a line break are different to the engine, the second a pause. */
    CHECK(key == speech_cache_key("piper", "2.5.5", " ru_RU-dmitri-medium\t", 1, " \n" + text + " "));
    CHECK(key != speech_cache_key("piper", "2.5.5", "ru_RU-dmitri-medium", 1.0, "Привет,  как дела?"));
    CHECK(key != speech_cache_key("piper", "2.5.5", "ru_RU-dmitri-medium", 1.0, "Привет,\nкак дела?"));
}

TEST_CASE("speech: the note cache keeps a hit until a bound evicts the oldest, and never everything for one note",
          "[speech][cache]") {
    testing::ScratchDir dir{"bounds"};
    auto telemetry = std::make_shared<testing::Recorder>();
    /* Four notes of growing length: a tenth of a second of speech more each, so the byte bound reads as time. */
    const auto a = note(2205);
    const auto b = note(4410);
    const auto c = note(6615);
    const auto d = note(8820);
    const auto whole = a.size() + b.size() + c.size();
    SpeechCache cache{dir.path(), 3, 1U << 20U, telemetry};
    CHECK(cache.size() == 0);
    CHECK(cache.bytes() == 0);
    /* The gauge is reported on arrival, too: an empty directory reads zero. */
    REQUIRE(telemetry->cache_bytes.size() == 1);
    CHECK(telemetry->cache_bytes.back() == 0);

    cache.put(key_of('a'), a, trace());
    age(dir, key_of('a'), std::chrono::hours{3});
    cache.put(key_of('b'), b, trace());
    age(dir, key_of('b'), std::chrono::hours{2});
    cache.put(key_of('c'), c, trace());
    age(dir, key_of('c'), std::chrono::hours{1});
    REQUIRE(cache.size() == 3);
    CHECK(cache.bytes() == whole);
    REQUIRE(telemetry->cache_bytes.back() == whole);
    /* A hit is the note itself, byte for byte; a note never kept is the ordinary miss. */
    CHECK(cache.find(key_of('a'), trace()) == std::optional<std::string>{a});
    CHECK(cache.find(key_of('e'), trace()) == std::nullopt);

    SECTION("the entry bound evicts the oldest written, and only as many as the new note needs") {
        cache.put(key_of('d'), d, trace());
        CHECK(cache.size() == 3);
        CHECK(!std::filesystem::exists(dir.file(key_of('a') + ".opus")));
        CHECK(cache.find(key_of('b'), trace()) == std::optional<std::string>{b});
        CHECK(cache.find(key_of('c'), trace()) == std::optional<std::string>{c});
        CHECK(cache.find(key_of('d'), trace()) == std::optional<std::string>{d});
        CHECK(telemetry->cache_bytes.back() == b.size() + c.size() + d.size());
    }

    SECTION("the byte bound evicts from the oldest until the new note fits") {
        /* Exactly the three kept notes fit under it; a fourth needs their room. */
        SpeechCache tight{dir.path(), 10, whole, telemetry};
        CHECK(tight.size() == 3);
        tight.put(key_of('d'), d, trace());
        /* a goes, then b, then c: each alone leaves the directory over the bound. */
        CHECK(tight.size() == 1);
        CHECK(tight.find(key_of('d'), trace()) == std::optional<std::string>{d});
        CHECK(tight.bytes() == d.size());
        CHECK(telemetry->cache_bytes.back() == d.size());
    }

    SECTION("a note past the whole byte bound is not kept, and evicts nothing for it") {
        SpeechCache small{dir.path(), 10, whole, telemetry};
        auto longer = note(44100);
        REQUIRE(longer.size() > whole);
        small.put(key_of('d'), longer, trace());
        CHECK(small.size() == 3);
        CHECK(small.bytes() == whole);
        CHECK(!std::filesystem::exists(dir.file(key_of('d') + ".opus")));
        CHECK(small.find(key_of('a'), trace()) == std::optional<std::string>{a});
        CHECK(telemetry->cache_bytes.back() == whole);
    }

    SECTION("a note kept again under its key replaces the old one and is counted once") {
        cache.put(key_of('b'), d, trace());
        CHECK(cache.size() == 3);
        CHECK(cache.bytes() == a.size() + c.size() + d.size());
        CHECK(cache.find(key_of('b'), trace()) == std::optional<std::string>{d});
        /* The temporary file is gone once the note is in place. */
        CHECK(!std::filesystem::exists(dir.file(key_of('b') + ".opus.tmp")));
    }
}

/* A crash leaves a temporary file, never a half-written entry: only a complete file name is an entry, and what is
   not one is ignored — left where it is, costing no bound. */
TEST_CASE("speech: a temporary file a crash left is no entry of the note cache", "[speech][cache]") {
    testing::ScratchDir dir{"leftover"};
    auto telemetry = std::make_shared<testing::Recorder>();
    const auto key = key_of('a');
    {
        std::ofstream half{dir.file(key_of('z') + ".opus.tmp"), std::ios::binary | std::ios::trunc};
        half << note(2205).substr(0, 100);
        std::ofstream other{dir.file("notes.txt"), std::ios::binary | std::ios::trunc};
        other << "OggS";
    }
    testing::LogCapture logs;
    SpeechCache cache{dir.path(), 10, 1U << 20U, telemetry};
    CHECK(cache.size() == 0);
    CHECK(cache.bytes() == 0);
    CHECK(warns(logs) == 0);

    const auto whole = note(2205);
    cache.put(key, whole, trace());
    REQUIRE(cache.size() == 1);
    CHECK(cache.find(key, trace()) == std::optional<std::string>{whole});
    CHECK(std::filesystem::exists(dir.file(key_of('z') + ".opus.tmp")));
    CHECK(std::filesystem::exists(dir.file("notes.txt")));
}

/* The read side of the store: a note comes back only if it is still the container it was kept as, and one that is
   not is a miss that costs one `Warn` — then the note is dropped, so the next request synthesizes it anew. */
TEST_CASE("speech: a kept note that is not an OGG/Opus container any more is a miss, and is dropped",
          "[speech][cache]") {
    testing::ScratchDir dir{"corrupt"};
    auto telemetry = std::make_shared<testing::Recorder>();
    const auto key = key_of('a');
    const auto whole = note(2205);
    SpeechCache cache{dir.path(), 10, 1U << 20U, telemetry};
    cache.put(key, whole, trace());
    REQUIRE(cache.find(key, trace()) == std::optional<std::string>{whole});

    /* The same size and no container: a torn write, a stray edit. Read by a cache that has just loaded the
       directory, as the next run does. */
    {
        std::ofstream torn{dir.file(key + ".opus"), std::ios::binary | std::ios::trunc};
        torn << std::string(whole.size(), 'x');
    }
    testing::LogCapture logs;
    SpeechCache again{dir.path(), 10, 1U << 20U, telemetry};
    CHECK(again.size() == 1);
    CHECK(again.find(key, trace()) == std::nullopt);
    CHECK(warns(logs) == 1);
    CHECK(logs.line_containing(spdlog::level::warn, "the cache failed").contains("code=tts_cache_error"));
    CHECK(again.size() == 0);
    CHECK(telemetry->cache_bytes.back() == 0);
    CHECK(!std::filesystem::exists(dir.file(key + ".opus")));
    /* Nothing to read at all is the ordinary miss, and not a failure. */
    CHECK(again.find(key_of('e'), trace()) == std::nullopt);
    CHECK(warns(logs) == 1);
}

/* The cache survives a restart: the entries are files, so a second cache on the same directory — the next run —
   finds what the first kept, under the bounds as they are now. */
TEST_CASE("speech: a second note cache on the same directory finds what the first kept", "[speech][cache]") {
    testing::ScratchDir dir{"restart"};
    auto telemetry = std::make_shared<testing::Recorder>();
    const auto a = key_of('a');
    const auto b = key_of('b');
    const auto note_a = note(2205);
    const auto note_b = note(4410);
    {
        SpeechCache first{dir.path(), 10, 1U << 20U, telemetry};
        first.put(a, note_a, trace());
        age(dir, a, std::chrono::hours{2});
        first.put(b, note_b, trace());
        age(dir, b, std::chrono::hours{1});
    }
    SpeechCache second{dir.path(), 10, 1U << 20U, telemetry};
    CHECK(second.size() == 2);
    CHECK(second.bytes() == note_a.size() + note_b.size());
    REQUIRE(telemetry->cache_bytes.back() == note_a.size() + note_b.size());
    CHECK(second.find(a, trace()) == std::optional<std::string>{note_a});
    CHECK(second.find(b, trace()) == std::optional<std::string>{note_b});

    /* A bound lowered since the last run evicts here, on arrival, the oldest first. */
    SpeechCache smaller{dir.path(), 1, 1U << 20U, telemetry};
    CHECK(smaller.size() == 1);
    CHECK(!std::filesystem::exists(dir.file(a + ".opus")));
    CHECK(smaller.find(b, trace()) == std::optional<std::string>{note_b});
    CHECK(telemetry->cache_bytes.back() == note_b.size());
}

/* A store that cannot store: the failure is one `Warn` a request, and a read of it is the ordinary miss. */
TEST_CASE("speech: a note the cache cannot keep costs one Warn, and nothing else", "[speech][cache]") {
    testing::ScratchDir dir{"unwritable"};
    auto telemetry = std::make_shared<testing::Recorder>();
    {
        std::ofstream in_the_way{dir.file("not-a-directory"), std::ios::binary | std::ios::trunc};
        in_the_way << "a file where the directory should be";
    }
    testing::LogCapture logs;
    SpeechCache cache{dir.file("not-a-directory"), 10, 1U << 20U, telemetry};
    CHECK(warns(logs) == 0);
    cache.put(key_of('a'), note(2205), trace());
    CHECK(warns(logs) == 1);
    CHECK(logs.line_containing(spdlog::level::warn, "the cache failed").contains("code=tts_cache_error"));
    CHECK(cache.find(key_of('a'), trace()) == std::nullopt);
    CHECK(warns(logs) == 1);
    CHECK(cache.size() == 0);
}

} // namespace aw::smlq_sfw::infra::speech
