VERSION := $(shell cat VERSION)
# The default follows the host, like PYTHON below: msvc-debug needs cl and the msvc Conan profile, which do not exist
# on Linux, and clang-22-libcxx-debug needs clang-22, which does not exist on Windows. Every command still takes
# PRESET=<preset>; this is what a bare `make build` resolves to.
PRESET  ?= $(if $(filter Windows_NT,$(OS)),msvc-debug,clang-22-libcxx-debug)

# ── Common toolchain, dependency, build and test inputs ──
# The multi-step recipes (deps, lint, local-lock, coverage, smoke) are Python 3 standard-library scripts under scripts/.
# This is the interpreter that runs them: python3 on Linux, python on Windows, where python3 does not exist.
PYTHON ?= $(if $(filter Windows_NT,$(OS)),python,python3)

# Debug for every preset but *-release: what Conan's --build-type and CMake's --config are given.
BUILD_TYPE    := $(if $(filter %-release,$(PRESET)),Release,Debug)

# The stamps and the installed executable live here, not in the module that makes them, so every module derives the
# same paths from PRESET; the rules behind the stamps are mk/build.mk's.
DEPS_STAMP      := build/$(PRESET)/.deps.stamp
CONFIGURE_STAMP := build/$(PRESET)/.configure.stamp
# The installed executable of the current preset (relative to the repository root; `./` so a shell never consults PATH).
SMLQ_BIN         := $(if $(filter Windows_NT,$(OS)),,./)dist/$(PRESET)/bin/smlq_sfw$(if $(filter Windows_NT,$(OS)),.exe)

# ── Compose scenario inputs ──
# Read by the local-* and prod-* targets in mk/local.mk and mk/prod.mk; CI reads none of them. scripts/compose.py
# turns them into -f files and --profile flags.
#
# Two independent device choices — the reply (brain) server and the embedding server — each cpu or gpu, plus the
# dashboards on or off (their default). COMPOSE_SERVICE is the container logs/shell/login act on.
COMPOSE_LLM_BRAIN  ?= gpu
COMPOSE_LLM_EMBED  ?= cpu
COMPOSE_LLM_OBS    ?= 1
COMPOSE_SERVICE    ?= smlq_sfw
# The `name:` of docker/compose.yml; its volumes are <project>_<name>, which local-models mounts by hand.
COMPOSE_PROJECT    ?= smlq
COMPOSE_MODELS_SRC ?= data/llm
# The config file each run target passes to the binary as --config: local-run itself defaults to app/config.local.json,
# and every entry point names its mode's file (app/config.local-docker.json, app/config.local-wiremock.json, ...). A command-line
# SMLQ_CONFIG_PATH wins. The binary also reads the same-named environment variable when no --config is given.
SMLQ_CONFIG_PATH   ?=

.DEFAULT_GOAL := help

# One module per group of zones (docs/DEVELOPMENT.md, Targets are grouped by ownership), each with its own .PHONY
# line. The root defines everything a module reads before the includes, so a `:=` in a module sees the value the
# single file used to give it. build.mk comes first: ci.mk reads its Conan variables. Recipes that call $(MAKE) name
# targets across modules freely — they run after every file has been read.
include mk/build.mk
include mk/quality.mk
include mk/local.mk
include mk/e2e.mk
include mk/prod.mk
include mk/ci.mk

.PHONY: help
# The zones are the ones docs/DEVELOPMENT.md names: common targets run in CI and locally, ci-* only in the pipeline,
# local-* on a developer's box, prod-* against the production Compose scenario. One line per target.
# make help
help:
	@echo "smlq_sfw Makefile (v$(VERSION), default PRESET=$(PRESET))"
	@echo ""
	@echo "Common — CI and local:"
	@echo "  make deps / ext-deps         Install the Conan dependencies for PRESET (cached ones; the local recipes)"
	@echo "  make configure / build       Configure; build and install into dist/<preset>"
	@echo "  make test / ctest-only       Run the ctest suite (test builds first; ctest-only runs the binaries as they are)"
	@echo "  make format                  Rewrite every C/C++ file with clang-format"
	@echo "  make lint                    scripts' unit tests, then clang-format check and clang-tidy ($(LINT_PRESET)); LINT_SKIP=1 without the tools"
	@echo "  make docs                    Render the per-file @file blocks into build/doxygen/html/ with Doxygen (file-blocks-check runs first; no PRESET)"
	@echo "  make rules-check             Fail when docs/DOMAIN_RULES.md is stale or cites a test case that no longer exists"
	@echo "  make debt-check              Fail when docs/DEBT.md is out of date with a ponytail: marker in app/ or lib"
	@echo "  make docs-check              Fail when a page is unindexed or outside the human/agent split, an e2e case breaks its grammar, a target undocumented or a link broken"
	@echo "  make lines-check             Fail when a C++ file under app/ or lib/ is over 500 lines (headers included)"
	@echo "  make file-blocks-check       Fail when a .hpp or .cpp under app/ or lib/ has no @file block (make docs runs it first)"
	@echo "  make e2e-coverage-check      Fail when an [auto-e2e] case under docs/e2e/ has no implementation (text only: source tags + the process registry; no PRESET)"
	@echo "  make smoke                   Start the installed dist/<preset>/bin/smlq_sfw with --version and --help (no credentials)"
	@echo "  make asan / tsan             Build and run the tests under ASan+UBSan ($(ASAN_PRESET)) / TSan ($(TSAN_PRESET))"
	@echo "  make coverage                Build, test, and write the coverage report ($(COVERAGE_PRESET))"
	@echo ""
	@echo "CI — read-only checks that never update anything:"
	@echo "  make ci-lock-check           Fail when conan/conan.lock is out of date with conanfile.py"
	@echo "  make ci-docker-check         Fail when a compose file breaks a rule: unpinned image, depends_on outside its fragment, a scenario that adds a service"
	@echo "  make tdlib-pin               Show how far the TDLib pin is behind upstream (needs the network; never in the gate)"
	@echo ""
	@echo "Local developer loop:"
	@echo "  make local-quick DOMAIN=<d>  Build and run one domain's tests: core|platform|qr|telemetry|llm|storage|channel_tg|brain|app"
	@echo "  make local-gate              Commit gate: format, lines-check, test, lint, rules-check, debt-check, docs-check"
	@echo "  make local-run               deps -> build -> install -> start dist/<preset>/bin/smlq_sfw"
	@echo "  make traces                  Print the recent turn traces from the run's database"
	@echo "  make trace TRACE=<id>        Print one turn's steps"
	@echo "  make eval                    Run the AI regression suite through the headless turn (needs the server)"
	@echo "  make e2e                     Run the end-to-end scenario catalog (on demand; the double is a local HTTP server, no Docker)"
	@echo "  make fuzz                    Bounded libFuzzer smoke run ($(FUZZ_PRESET); FUZZ_RUNS/FUZZ_TIME override)"
	@echo "  make local-lock              Refresh conan/conan.lock with Conan --update (run make deps first); commit the result"
	@echo "  make local-update-deps       Pull ../tpl and ../tobus, drop their Conan packages, and make deps again"
	@echo "  make local-clean             Remove build/, dist/, and coverage artifacts"
	@echo ""
	@echo "Ways to run — COMPOSE_LLM_BRAIN=<cpu|gpu>, COMPOSE_LLM_EMBED=<cpu|gpu> (reply gpu, embedding cpu by default),"
	@echo "                COMPOSE_LLM_OBS=<1|0> (the dashboards, on by default):"
	@echo "  make local                   Bot on the host, its servers and dashboards in Docker"
	@echo "  make local-docker            The bot in the development container too (source and build mounted: cached builds)"
	@echo "  make local-mock              Bot on the host, every HTTP service is the WireMock double"
	@echo "  make local-docker-mock       The bot in the development container against the double"
	@echo "  make prod                    Everything in Docker, the release image"
	@echo "  Each target passes its own app/config.<mode>.json; copy that file's .example first (docs/CONFIGURATION.md)."
	@echo ""
	@echo "Local Compose helpers (after one of the local targets):"
	@echo "  make local-down              Stop every local service of every profile, the WireMock double included"
	@echo "  make local-logs              Follow COMPOSE_SERVICE's logs (default smlq_sfw)"
	@echo "  make local-shell             bash in the development container"
	@echo "  make local-config            Render the merged model, without starting anything"
	@echo "  make local-models            Load the GGUFs from ./data/llm into the models volume (once per host); prints their SHA-256"
	@echo "  make local-run               Build and start the host binary alone, no Docker"
	@echo ""
	@echo "Production helpers (the same model volumes and COMPOSE_* variables; the double is refused):"
	@echo "  make prod-down / prod-logs / prod-shell / prod-config / prod-models   As their local counterparts"
	@echo "  make prod-login              First login: stop the bot, run its entrypoint once with a TTY, start it again"
	@echo ""
	@echo "Scenarios and their files: docs/DOCKER.md. Variables: docs/DEVELOPMENT.md."
