/** @file character_spec.hpp create_character_spec — the embedded character specification behind core::ICharacterSpec */

#ifndef INFRA_CHARACTER_SPEC_CHARACTER_SPEC_HPP
#define INFRA_CHARACTER_SPEC_CHARACTER_SPEC_HPP

/* The character brief as an implementation of core::ICharacterSpec: the specification under tools/ComfyUI is read by
   CMake when it configures and compiled into this module, so the binary carries the text and no run opens a path or
   names a setting. The composition root injects what this returns into the tool that engineers a picture's prompt;
   the type behind it is the module's own. */

#include "core/character/character_spec.hpp"

#include <memory>

namespace aw::smlq_sfw::infra::character_spec {

/* The specification the build embedded, parsed once. The one way it can fail is a text the module cannot read: that
   is one Warn from here and the whole text from then on, so a broken file costs the prompt its focus and never a
   picture. */
[[nodiscard]] std::shared_ptr<core::ICharacterSpec> create_character_spec();

} // namespace aw::smlq_sfw::infra::character_spec

#endif // INFRA_CHARACTER_SPEC_CHARACTER_SPEC_HPP
