# The read-only checks CI runs on every pull request and push, and the scheduled pin report beside them. Reads
# CONAN_FILE, CONAN_PROFILE_PATH, BUILD_TYPE and the lock comment below from build.mk, and DEPS_STAMP from the root
# Makefile — which is why build.mk is included first. local-lock, the one lock target that writes, lives in local.mk
# and shares LOCK_ARGS.

FIRST_PARTY_REQUIRES := aw_tpl/* aw_tobus/* tdlib/*
# The two lock targets seed Conan differently, and that is the point: `create` resolves the graph unlocked with
# --update and writes the lock; `check` resolves it against the committed lock and compares the two by recipe
# name/version. Why the first-party recipes are stripped (and stay out of the lock on purpose):
# docs/DEPENDENCIES.md, What is pinned, and what floats.
LOCK_ARGS = --file=$(CONAN_FILE) --profile=$(CONAN_PROFILE_PATH) --build-type=$(BUILD_TYPE) \
            --out=build/$(PRESET)/conan.lock.fresh --committed=$(CONAN_LOCK) --preset=$(PRESET) \
            $(foreach req,$(FIRST_PARTY_REQUIRES),--strip="$(req)")

.PHONY: ci-lock-check rules-check debt-check docs-check lines-check ci-docker-check tdlib-pin

# No prerequisite on purpose: $(DEPS_STAMP) lists conanfile.py as a prerequisite, so hanging off it would rebuild the
# stamp first and let `conan install`, not this check, report (or pass) the drift. It only needs the graph to resolve.
# make ci-lock-check PRESET=clang-22-libcxx-debug
ci-lock-check:
	@$(PYTHON) scripts/lock.py check $(LOCK_ARGS)

# make rules-check
rules-check:
	@$(PYTHON) scripts/gen_domain_rules.py --check

# Every `ponytail:` marker in app/ and lib/ is in docs/DEBT.md, and the page lists no marker that is gone.
# make debt-check
debt-check:
	@$(PYTHON) scripts/gen_debt.py --check

# The split index: every human page (docs/*.md) linked from README, every agent page (docs/skills, docs/ai-agents)
# linked from AGENTS.md and AGENTS.md inside its 130-line router ceiling, every scenario page (docs/e2e) linked from
# docs/E2E_SCENARIOS.md, inside its 200-line ceiling and stating each case in the grammar that page defines, no human
# page naming or linking the agent tree, every local-*/prod-*/ci-* target named in a page, every relative link and
# #anchor resolving. Text only, so the gate runs it on every OS and CI needs no toolchain.
# make docs-check
docs-check:
	@$(PYTHON) scripts/docs_check.py

# Every C++ file under app/ and lib/ is at or below the 500-line ceiling of docs/CODING_CONVENTIONS.md, Testing —
# headers included, so logic cannot be moved into one to dodge the rule. Text only: no PRESET, no toolchain.
# make lines-check
lines-check:
	@$(PYTHON) scripts/lines_check.py

# make ci-docker-check
ci-docker-check:
	@$(PYTHON) scripts/compose.py check --swap

# How far the pinned TDLib is behind upstream master, and never a bump: the recipe is the pin. The one target here
# that needs the network, which is why no gate runs it — an unreachable API is an error (exit 2), not evidence.
# make tdlib-pin
tdlib-pin:
	@$(PYTHON) scripts/tdlib_pin.py
