/** @file description_cache_test.cpp the digest key and the store's two bounds: oldest evicted first, and an entry
    bigger than the whole cache is not stored */

#include "description_cache.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>

namespace aw::smlq_sfw::infra::llm {
namespace {

core::media::ImageDescription description(std::string text) {
    return core::media::ImageDescription{.text = std::move(text)};
}

/* The text stored under `key`. A helper keeps the assertion of one case out of every line. */
std::string text_under(const DescriptionCache& cache, const std::string& key) {
    const auto found = cache.find(key);
    return found.has_value() ? found->text : std::string{};
}

} // namespace

/* The model and the prompt are hashed in with the bytes: a config change must not keep answering with the previous
   projector's or the previous question's text, and the separator byte is what makes ("ab", "c") and ("a", "bc")
   different keys. */
TEST_CASE("llm: a description's key is the digest of the model, the prompt and the bytes", "[llm][cache]") {
    const auto key = description_cache_key("chat-test", "describe this", "image-bytes");
    REQUIRE(key.size() == 64);
    CHECK(key == description_cache_key("chat-test", "describe this", "image-bytes"));
    CHECK(key != description_cache_key("chat-test", "describe this", "other-bytes"));
    CHECK(key != description_cache_key("chat-test", "describe that", "image-bytes"));
    CHECK(key != description_cache_key("another-model", "describe this", "image-bytes"));
    /* The same pieces, split differently, are not the same material: ("a", "bc") is not ("ab", "c"). */
    CHECK(description_cache_key("a", "bc", "x") != description_cache_key("ab", "c", "x"));
    CHECK(key.find_first_not_of("0123456789abcdef") == std::string::npos);
}

TEST_CASE("llm: the description cache holds a hit until its bounds evict it", "[llm][cache]") {
    DescriptionCache cache;
    cache.put("first", description("one"), 0);
    REQUIRE(cache.size() == 1);
    REQUIRE(cache.find("first").has_value());
    CHECK(text_under(cache, "first") == "one");
    CHECK_FALSE(cache.find("second").has_value());

    SECTION("a second put of one key replaces it and is counted once") {
        cache.put("first", description("updated"), 0);
        CHECK(cache.size() == 1);
        CHECK(text_under(cache, "first") == "updated");
        CHECK(cache.bytes() == std::string{"updated"}.size());
    }

    SECTION("the entry bound evicts the oldest first") {
        for (std::size_t i = 0; i < DescriptionCache::kMaxEntries; ++i)
            cache.put("k" + std::to_string(i), description("x"), 0);
        CHECK(cache.size() == DescriptionCache::kMaxEntries);
        cache.put("newest", description("x"), 0);
        CHECK(cache.size() == DescriptionCache::kMaxEntries);
        CHECK_FALSE(cache.find("k0").has_value());
        CHECK(cache.find("k1").has_value());
        CHECK(cache.find("newest").has_value());
    }

    SECTION("the byte bound covers the image an entry stands for") {
        constexpr std::size_t kFortyMiB = std::size_t{40} << 20;
        DescriptionCache images;
        images.put("a", description(""), kFortyMiB);
        CHECK(images.bytes() == kFortyMiB);
        /* Two 40 MiB images are 80 MiB: the oldest goes as the second arrives, because the bound is 64. */
        images.put("b", description(""), kFortyMiB);
        CHECK(images.size() == 1);
        CHECK_FALSE(images.find("a").has_value());
        CHECK(images.find("b").has_value());
        /* An entry whose image is bigger than the whole cache would evict everything and still not fit. */
        images.put("huge", description(""), DescriptionCache::kMaxBytes + 1);
        CHECK(images.size() == 1);
        CHECK_FALSE(images.find("huge").has_value());
    }
}

} // namespace aw::smlq_sfw::infra::llm
