/** @file character_spec.hpp The character brief as a photo case scripts it: one brief for every wording, and every
    wording recorded */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_CHARACTER_SPEC_HPP
#define TOOLS_TESTS_FAKES_CHARACTER_SPEC_HPP

#include "core/character/character_spec.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace tools_test {

/* The brief itself is the character_spec module's to assemble and its own cases to pin; what a photo case needs is
   that the tool asked with the request's wording, and a text to find in the engineering call. */
struct FakeSpec final : aw::smlq_sfw::core::ICharacterSpec {
    std::string brief = "## 4. Facial Architecture\nDeep light blue eyes, freckles across the nose bridge";
    mutable std::vector<std::string> wordings;

    [[nodiscard]] std::string assemble(std::string_view scene) const override {
        wordings.emplace_back(scene);
        return brief;
    }
};

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_CHARACTER_SPEC_HPP
