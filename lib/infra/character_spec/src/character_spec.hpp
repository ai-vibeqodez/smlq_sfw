/** @file character_spec.hpp CharacterSpec — one character text parsed once into core and scene sections, and the brief
    assemble(scene) answers with */

#ifndef INFRA_CHARACTER_SPEC_SRC_CHARACTER_SPEC_HPP
#define INFRA_CHARACTER_SPEC_SRC_CHARACTER_SPEC_HPP

/* Private to infra/character_spec. The specification is read here, once, from the text it is constructed with — in
   production the text the build embedded — and every brief is assembled from what was read: the core sections, the
   scene sections whose tags the request's wording names, and a bound a scene section leaves before a core one does. */

#include "core/character/character_spec.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::character_spec {

/* One `##` section of the text as a brief carries it. */
struct Section {
    /* The heading and the lines under it that are not its `Index:` line — that line is for the parser, not a prompt. */
    std::string text;
    bool core = false;
    /* Lowercased, as the wording a tag is looked for in is. */
    std::vector<std::string> tags;
};

class CharacterSpec final : public core::ICharacterSpec {
public:
    /* Parses `text` here, once. A text the module cannot read — a `##` section without an `Index:` line, a line that
       names no role, a `scene` line without a tag — is one Warn from here and the whole text from then on: the brief
       loses its focus and a picture is still made. */
    explicit CharacterSpec(std::string text);

    [[nodiscard]] std::string assemble(std::string_view scene) const override;

private:
    /* The whole text: what every brief is when the text could not be parsed. */
    std::string text_;
    /* The document's `# ` line when it has one: the brief opens with it, since it names the character. */
    std::string title_;
    /* In file order; empty when the text could not be parsed. */
    std::vector<Section> sections_;
};

} // namespace aw::smlq_sfw::infra::character_spec

#endif // INFRA_CHARACTER_SPEC_SRC_CHARACTER_SPEC_HPP
