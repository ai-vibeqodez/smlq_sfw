/** @file character_spec_read_test.cpp What the module reads and what it refuses: over the token cap a scene section
    goes before any core one, and a text with an Index line it cannot read — or no heading at all — is one Warn and the
    whole text */

#include "character_spec.hpp"

#include "log_capture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/format.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::character_spec {

namespace {

using testing::LogCapture;

constexpr std::string_view kTitle = "# Test Woman";

/* One section of `bytes` bytes in all: its heading, its Index line and one padded line. */
std::string section(std::string_view heading, std::string_view role, std::size_t bytes) {
    std::string text = fmt::format("## {}\n\n* **Index:** {}\n* **Pad:** ", heading, role);
    text.append(bytes - text.size(), 'x');
    text.append("\n\n");
    return text;
}

/* A brief's token count, by the estimate the contract names: one token per three UTF-8 bytes, rounded up
   (docs/LLM.md § Drawing: the character brief). */
std::size_t tokens(std::string_view brief) {
    return (brief.size() + 2) / 3;
}

/* A well-formed text of one core and one scene section, and what its brief for the body is. */
constexpr std::string_view kGood = R"spec(# Test Woman

## 1. Identity

* **Index:** core
* **Gender:** Female

## 2. Body Build

* **Index:** scene · tags: тело
* **Body Type:** Slender
)spec";
constexpr std::string_view kGoodBrief =
    "# Test Woman\n\n## 1. Identity\n* **Gender:** Female\n\n## 2. Body Build\n* **Body Type:** Slender";

/* `kGood` with the Index line of its second section replaced by `line`. */
std::string with_second_index(std::string_view line) {
    std::string text{kGood};
    const auto start = text.find("* **Index:** scene");
    const auto end = text.find('\n', start);
    return text.replace(start, end - start, line);
}

} // namespace

TEST_CASE("character_spec: over the cap a scene section goes, the last in the file first, and a core one never",
          "[character_spec][read]") {
    /* docs/LLM.md § Drawing: the character brief states the bound: "at most 2,000 tokens". */
    REQUIRE(core::kCharacterSpecTokens == 2'000);

    testing::LogCapture logs;
    /* Two core sections of 2,000 bytes and three scene modules of 1,100, every module named by the wording: all of them
       are 2,386 tokens, one module fewer 2,033 and two fewer 1,681 — so the third stays and the fourth and fifth go. */
    const CharacterSpec spec{std::string{kTitle} + "\n\n" + section("1. Identity", "core", 2000) +
                             section("2. Face", "core", 2000) + section("3. Body Build", "scene · tags: тело", 1100) +
                             section("4. Hair Style", "scene · tags: причёска", 1100) +
                             section("5. Wardrobe", "scene · tags: куртка", 1100)};

    const auto brief = spec.assemble("тело, причёска и куртка");

    CHECK(tokens(brief) == 1681);
    CHECK(tokens(brief) <= core::kCharacterSpecTokens);
    CHECK(brief.contains("## 1. Identity"));
    CHECK(brief.contains("## 2. Face"));
    CHECK(brief.contains("## 3. Body Build"));
    CHECK_FALSE(brief.contains("## 4. Hair Style"));
    CHECK_FALSE(brief.contains("## 5. Wardrobe"));
    const auto line = logs.line_containing(spdlog::level::debug, "character_spec: brief assembled");
    REQUIRE_FALSE(line.empty());
    INFO(line << " bytes=" << brief.size());
    CHECK(line.contains("core=2 scene=1 dropped=2 fail_open=false"));
    CHECK(logs.line_containing(spdlog::level::warn, "character_spec:").empty());
}

TEST_CASE("character_spec: a core over the cap is kept whole, and says so once", "[character_spec][read]") {
    testing::LogCapture logs;
    /* The two core sections alone are 2,193 tokens. */
    const CharacterSpec spec{std::string{kTitle} + "\n\n" + section("1. Identity", "core", 3300) +
                             section("2. Face", "core", 3300) + section("3. Body Build", "scene · tags: тело", 900)};

    const auto brief = spec.assemble("тело");

    CHECK(brief.contains("## 1. Identity"));
    CHECK(brief.contains("## 2. Face"));
    CHECK_FALSE(brief.contains("## 3. Body Build"));
    CHECK(tokens(brief) > core::kCharacterSpecTokens);
    const auto warn = logs.line_containing(spdlog::level::warn, "the identity core alone is");
    REQUIRE_FALSE(warn.empty());
    CHECK(warn.contains("over the cap of 2000"));
    /* Once, when the text was read — not on every brief; the other two lines are the read's and the brief's Debug. */
    CHECK(logs.lines().size() == 3);
}

TEST_CASE("character_spec: an Index line the module cannot read is one Warn and the whole text",
          "[character_spec][read]") {
    const std::vector<std::pair<std::string, std::string_view>> broken{
        {with_second_index("* **Index:** sceen · tags: тело"), "is neither `core` nor `scene`"},
        {with_second_index("* **Index:** scene"), "is neither `core` nor `scene`"},
        {with_second_index("* **Index:** core · tags: тело"), "is neither `core` nor `scene`"},
        {with_second_index("* **Index:** scene · тело"), "names no `tags:` list"},
        {with_second_index("* **Index:** scene · tags: , ,"), "carries no tag"},
        /* A typo in the mark itself is a section with no Index line. */
        {with_second_index("* **Idex:** core"), "carries no Index line"},
        {with_second_index("* **Index:** scene · tags: тело\n* **Index:** core"), "carries two Index lines"},
        {"# Test Woman\n\nNo heading in this one.\n", "no `## ` section heading"},
    };

    for (const auto& [text, why] : broken) {
        testing::LogCapture logs;
        const CharacterSpec spec{text};

        const auto brief = spec.assemble("тело");

        CHECK(brief == text);
        const auto warn = logs.line_containing(spdlog::level::warn, "character_spec: cannot read the character spec");
        REQUIRE_FALSE(warn.empty());
        CHECK(warn.contains(why));
        /* The line names the section, so the file can be fixed from the log alone. */
        if (why != "no `## ` section heading") CHECK(warn.contains("## 2. Body Build"));
        CHECK(logs.lines().size() == 1);
    }
}

TEST_CASE("character_spec: CRLF line endings and a byte order mark read like the file git stores",
          "[character_spec][read]") {
    std::string windows{"\xEF\xBB\xBF"};
    for (const char byte : kGood) {
        if (byte == '\n') windows.push_back('\r');
        windows.push_back(byte);
    }

    const CharacterSpec stored{std::string{kGood}};
    const CharacterSpec edited{windows};

    REQUIRE(stored.assemble("тело") == kGoodBrief);
    CHECK(edited.assemble("тело") == kGoodBrief);
}

} // namespace aw::smlq_sfw::infra::character_spec
