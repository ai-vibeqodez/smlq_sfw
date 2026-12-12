/** @file character_spec_brief_test.cpp The brief a character text answers with: the embedded specification is read
    whole and every section has a role, the identity core is in every brief, a scene names its modules whatever the
    case of its letters, and a scene no tag names includes them all */

#include "character_spec.hpp"

#include "character_spec/character_spec.hpp"

#include "log_capture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::character_spec {

namespace {

using testing::LogCapture;

/* The ten headings of tools/ComfyUI/character_spec.md, by the role their Index lines give them. */
constexpr std::array<std::string_view, 7> kCoreHeadings{
    "## 1. Meta Data",
    "## 2. Identity",
    "## 4. Facial Architecture",
    "## 5. Hair Colour and Texture",
    "## 7. Skin and Modification Details",
    "## 8. Piercings and Permanent Accessories",
    "## 10. Mirroring and Perspective Rules",
};
constexpr std::string_view kBody = "## 3. Body Build";
constexpr std::string_view kHairStyle = "## 6. Hair Style";
constexpr std::string_view kWardrobe = "## 9. Style and Wardrobe";
constexpr std::array<std::string_view, 3> kSceneHeadings{kBody, kHairStyle, kWardrobe};

/* A specification in the file's grammar — a comment for the editor, a title, two core sections and two scene ones —
   small enough to compare a brief with whole. */
constexpr std::string_view kSpec = R"spec(<!--
A comment for whoever edits the file, and for no prompt.
-->

# Character Specification: Test Woman

## 1. Identity

* **Index:** core
* **Gender:** Female
* **Apparent Age:** 30 years old

## 2. Face

* **Index:** core
* **Eyes Color:** Grey
* **Beauty Mark:** on the left cheek

## 3. Body Build

* **Index:** scene · tags: тело, фигура
* **Body Type:** Slender

## 4. Style and Wardrobe

* **Index:** scene · tags: одежда, куртка
* **Default Top:** Leather jackets
)spec";

} // namespace

TEST_CASE("character_spec: a brief is the title, the core and the scene sections the wording names",
          "[character_spec][brief]") {
    testing::LogCapture logs;
    const CharacterSpec spec{std::string{kSpec}};

    const auto brief = spec.assemble("Сделай фото: на ней куртка");

    /* The comment and the Index lines are left out: the first is for the file's editor and the second for this
       module. A blank line separates two blocks, and a section is its heading over its prose. */
    constexpr std::string_view kExpected = R"expected(# Character Specification: Test Woman

## 1. Identity
* **Gender:** Female
* **Apparent Age:** 30 years old

## 2. Face
* **Eyes Color:** Grey
* **Beauty Mark:** on the left cheek

## 4. Style and Wardrobe
* **Default Top:** Leather jackets)expected";
    REQUIRE(brief == kExpected);

    /* The log carries counts, never the brief or the wording. */
    const auto line = logs.line_containing(spdlog::level::debug, "character_spec: brief assembled");
    REQUIRE_FALSE(line.empty());
    CHECK(line.contains("core=2 scene=1 dropped=0 fail_open=false"));
    CHECK_FALSE(line.contains("куртка"));
    CHECK(logs.lines().size() == 2);
}

TEST_CASE("character_spec: the shipped specification is read, and every one of its sections has a role",
          "[character_spec][embedded]") {
    testing::LogCapture logs;
    const auto spec = create_character_spec();

    const auto brief = spec->assemble("a hammock between two pines, nobody in the frame");

    /* A section without a role, or with an Index line the module cannot read, undoes the whole read — and the brief is
       then the text as it is written, comment and Index lines included. */
    REQUIRE(brief.starts_with("# Character Specification: Samantha Lambarquni"));
    for (const auto heading : kCoreHeadings)
        REQUIRE(brief.contains(heading));
    for (const auto heading : kSceneHeadings)
        REQUIRE(brief.contains(heading));
    CHECK_FALSE(brief.contains("Index:"));
    CHECK_FALSE(brief.contains("<!--"));
    CHECK(logs.line_containing(spdlog::level::warn, "character_spec:").empty());
    CHECK_FALSE(logs.line_containing(spdlog::level::debug, "read 10 sections, 7 of them core").empty());
}

TEST_CASE("character_spec: the identity core is in every brief", "[character_spec][embedded]") {
    const auto spec = create_character_spec();

    for (const auto scene : {std::string_view{}, std::string_view{"в джинсах и худи"}, std::string_view{"хвост"},
                             std::string_view{"a beach at sunset"}}) {
        const auto brief = spec->assemble(scene);
        for (const auto heading : kCoreHeadings)
            CHECK(brief.contains(heading));
    }
}

TEST_CASE("character_spec: a wardrobe scene brings the wardrobe and leaves out the body and the hair style",
          "[character_spec][embedded]") {
    const auto spec = create_character_spec();

    const auto brief = spec->assemble("Сделай фото: она в джинсах и худи");

    REQUIRE(brief.contains(kWardrobe));
    CHECK_FALSE(brief.contains(kBody));
    CHECK_FALSE(brief.contains(kHairStyle));
}

TEST_CASE("character_spec: a tag is found whatever the case of its letters", "[character_spec][brief]") {
    /* One tag per scene section, and each tag in the capital letters of one UTF-8 run of the Cyrillic block: ПИКА is
       А to П (D0 90..D0 9F), ХВОСТ is Р to Я (D0 A0..D0 AF), and the Ё of ПРИЧЁСКА is U+0400..U+040F (D0 80..D0 8F).
       A tag is alone in its scene on purpose: beside another it would hide behind that one's match. */
    const CharacterSpec spec{std::string{R"spec(# Test Woman

## 1. Body Build

* **Index:** scene · tags: пика
* **Body Type:** Slender

## 2. Hair Style

* **Index:** scene · tags: хвост
* **Hair Style:** A ponytail

## 3. Accessories

* **Index:** scene · tags: причёска
* **Default Top:** A hair pin
)spec"}};

    /* A capital the module cannot fold matches nothing, and nothing matched is every section — so the brief of the
       capitals must be the brief of the lowercase wording, and that one names a single module. */
    for (const auto& [capitals, lower] :
         {std::pair{"ПИКА", "пика"}, std::pair{"ХВОСТ", "хвост"}, std::pair{"ПРИЧЁСКА", "причёска"}}) {
        const auto brief = spec.assemble(capitals);
        INFO(capitals);
        CHECK(brief == spec.assemble(lower));
        /* The title's one `#` and one heading's two: a single module, as the lowercase brief names it. */
        CHECK(std::ranges::count(brief, '#') == 3);
    }
    CHECK(spec.assemble("ПИКА").contains("## 1. Body Build"));
    CHECK(spec.assemble("ХВОСТ").contains("## 2. Hair Style"));
    CHECK(spec.assemble("ПРИЧЁСКА").contains("## 3. Accessories"));
}

TEST_CASE("character_spec: a scene no tag names includes every scene section", "[character_spec][embedded]") {
    const auto spec = create_character_spec();

    for (const auto scene : {std::string_view{}, std::string_view{"она спит в гамаке между двумя соснами"},
                             std::string_view{"a hammock"}}) {
        const auto brief = spec->assemble(scene);
        for (const auto heading : kSceneHeadings)
            CHECK(brief.contains(heading));
    }
}

} // namespace aw::smlq_sfw::infra::character_spec
