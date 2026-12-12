/** @file character_spec.hpp ICharacterSpec::assemble — the character brief a picture's prompt is engineered from, and
    the bound one brief is held to */

#ifndef CORE_CHARACTER_CHARACTER_SPEC_HPP
#define CORE_CHARACTER_CHARACTER_SPEC_HPP

/* The character specification as a query on an injected interface. The specification is one file in the tree, and a
   picture's prompt is engineered from the parts of it the request touches: the identity core, always, and the scene
   modules whose tags the request's wording names. The tool that asks is in domains/tools, which is why the query is
   injected; the implementation in infra/character_spec holds the text the build embedded, so the caller never sees a
   path and no run reads a file. */

#include <cstddef>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::core {

/* The most one brief may hold, in the implementer's byte estimate: one token per three UTF-8 bytes, rounded up. The
   shipped specification is under it whole, so the bound is for one that grows — a scene module goes before any part
   of the core does, and the core is never cut (docs/LLM.md § Drawing: the character brief). */
inline constexpr std::size_t kCharacterSpecTokens = 2'000;

class ICharacterSpec {
public:
    ICharacterSpec() = default;
    virtual ~ICharacterSpec() = default;
    ICharacterSpec(const ICharacterSpec&) = delete;
    ICharacterSpec& operator=(const ICharacterSpec&) = delete;

    /* The brief for a picture of `scene` — the request's wording and the conversation around it. Synchronous by
       contract, like a catalog snapshot: a pure computation over text that was parsed once, with nothing to suspend
       for, and safe to call from any thread. */
    [[nodiscard]] virtual std::string assemble(std::string_view scene) const = 0;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CHARACTER_CHARACTER_SPEC_HPP
