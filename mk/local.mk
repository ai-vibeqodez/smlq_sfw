# The developer's loop and the four local ways to run the bot — on the host beside Compose sidecars or in the
# development container, each with the real servers or the WireMock double — after the inner test cycle, the commit
# gate, the lock and dependency refreshes, cleaning, running and smoke-testing the installed binary. Reads PYTHON,
# the COMPOSE_* inputs, DEPS_STAMP, CONFIGURE_STAMP, SMLQ_BIN and VERSION from the root Makefile; LOCK_ARGS comes
# from ci.mk. The production Compose targets are mk/prod.mk's.

# COMPOSE_LLM_OBS=1 (the default) adds the dashboards; any other value leaves them out.
LOCAL_OBS          = $(if $(filter 1,$(COMPOSE_LLM_OBS)),--obs)
LOCAL_OBS_SERVICES = $(if $(filter 1,$(COMPOSE_LLM_OBS)),prometheus grafana)
LOCAL_COMPOSE      = $(PYTHON) scripts/compose.py run --scenario=local --brain=$(COMPOSE_LLM_BRAIN) \
                     --embed=$(COMPOSE_LLM_EMBED) $(LOCAL_OBS)
LOCAL_MOCK_COMPOSE = $(PYTHON) scripts/compose.py run --scenario=local --mock $(LOCAL_OBS)
# The dev GPU swap: the broker creates/starts qwen and ComfyUI itself; only CPU embed/rerank and Piper are fragments.
LOCAL_SWAP_COMPOSE = $(PYTHON) scripts/compose.py run --scenario=local --swap $(LOCAL_OBS)
LOCAL_SWAP_CREATE  = $(PYTHON) scripts/compose.py run --scenario=local --brain=gpu --embed=cpu
# The dev container's Conan cache lives in its writable layer while build/<preset> is a host bind whose `.deps.stamp`
# outlives `make local-down`: after a recreated container lost the cache, the generated CMakeDeps files still name
# package folders under /root/.conan2 that are gone, and configure stops at find_package with "Library 'aw_tpl' not
# found in package". Drop the stamp when any named folder is missing, so the local-run that follows runs `make deps`
# in the container instead of trusting the stale stamp.
LOCAL_DEPS_CHECK   = sh -c 'for d in $$(sed -n \
                     "s/^set([A-Za-z0-9_]*_PACKAGE_FOLDER_[A-Z_]* \"\([^\"]*\)\")/\1/p" \
                     build/$${PRESET}/*-data.cmake 2>/dev/null | sort -u); do \
                     [ -d "$$d" ] || { rm -f build/$${PRESET}/.deps.stamp; echo "Conan cache lost $$d: rebuilding dependencies"; break; }; done'

.PHONY: local-update-deps local-lock local-quick local-gate local-clean local-run smoke traces trace eval fuzz \
        local local-docker local-mock local-docker-mock local-swap local-down local-logs local-shell local-config local-models

# make local-update-deps PRESET=clang-22-libcxx-debug
local-update-deps:
	rm -f $(DEPS_STAMP)
	rm -f build/*/.deps.stamp
	cd ../tpl && git pull
	cd ../tobus && git pull
	conan remove "aw_tpl/*" -c
	conan remove "aw_tobus/*" -c
	"$(MAKE)" deps

# The explicit lock refresh; how it and ci-lock-check seed Conan differently is written next to LOCK_ARGS in ci.mk.
# make local-lock PRESET=gcc-15-debug
local-lock: $(DEPS_STAMP)
	$(PYTHON) scripts/lock.py create $(LOCK_ARGS)

# Every domain `local-quick` accepts: `<domain>_tests` is the target, app's is smlq_sfw_app_tests. An unknown DOMAIN
# is a typo in the command line, not a ctest filter, so it fails while the makefiles are read — before configure,
# build or ctest. The empty one the recipe's first line catches.
QUICK_DOMAINS := core platform qr telemetry comfy http llm speech storage web character_spec mcp channel_tg brain tools app
QUICK_TARGET  = $(if $(filter app,$(DOMAIN)),smlq_sfw_app_tests,$(DOMAIN)_tests)
ifneq ($(DOMAIN),)
  ifeq ($(filter $(DOMAIN),$(QUICK_DOMAINS)),)
    $(error DOMAIN=$(DOMAIN) is not one of: $(QUICK_DOMAINS))
  endif
endif
# make local-quick DOMAIN=brain PRESET=clang-22-libcxx-debug
# make local-quick DOMAIN=core CTEST_ARGS='-R trace'
local-quick: $(CONFIGURE_STAMP)
	@test -n "$(DOMAIN)" || { echo "usage: make local-quick DOMAIN=<domain> [CTEST_ARGS='-R <regex>']" >&2; exit 2; }
	cmake --build --preset $(PRESET) --config $(BUILD_TYPE) --parallel --target $(QUICK_TARGET)
	ctest --preset $(PRESET) -C $(BUILD_TYPE) --output-on-failure --no-tests=error $(CTEST_JOBS) -L '^$(DOMAIN)$$' $(CTEST_ARGS)

# Commit gate: everything AGENTS.md requires, fail-fast. Never narrowed by hand.
# make local-gate PRESET=clang-22-libcxx-debug
# make local-gate PRESET=msvc-debug LINT_SKIP=1
local-gate:
	"$(MAKE)" format
	"$(MAKE)" lines-check
	"$(MAKE)" test
	"$(MAKE)" lint
	"$(MAKE)" rules-check
	"$(MAKE)" debt-check
	"$(MAKE)" docs-check
	@echo "GATE PASSED ($(PRESET))"

# An empty COVERAGE_HTML or COVERAGE_XML would make the removal below delete whatever an empty word names, so both
# are checked first; `--` keeps a path that starts with `-` from reading as an option.
# make local-clean
local-clean:
	@[ -n "$(COVERAGE_HTML)" ] && [ -n "$(COVERAGE_XML)" ] \
		|| { echo "ERROR: COVERAGE_HTML/COVERAGE_XML is empty -- refusing to delete" >&2; exit 2; }
	cmake -E rm -rf build dist
	cmake -E rm -rf -- "$(COVERAGE_HTML)" "$(COVERAGE_XML)"

# The journal and the eval suite's inputs: the config each command reads, the recent-turn bound, the one trace id and
# the eval suite's passthrough. All overridable on the command line; `make traces` alone uses the host file.
TRACE   ?=
LIMIT   ?= 20
CONFIG  ?= app/config.local.json
CASES   ?=
TOOLS   ?=
EVAL_ARGS ?=

# make local-run PRESET=gcc-15-debug
# The file every run target passes to the binary: `SMLQ_CONFIG_PATH=<mode file>` on the command line wins, and the
# binary itself reads the same variable when no --config is given. `make local-run` alone uses the host file.
local-run: SMLQ_CONFIG_PATH := $(or $(SMLQ_CONFIG_PATH),app/config.local.json)
local-run: build
	$(SMLQ_BIN) --config $(SMLQ_CONFIG_PATH)

# The debug journal's two inspection commands, over the file the run target uses. `LIMIT` bounds the recent list
# (1..500); `TRACE` is the 16-hex id `make traces` printed. Neither starts the bot or needs Telegram.
# make traces
# make traces LIMIT=5 SMLQ_CONFIG_PATH=app/config.local.json
# make trace TRACE=0000000000000001
traces: build
	$(SMLQ_BIN) --traces --limit $(or $(LIMIT),20) --config $(or $(SMLQ_CONFIG_PATH),app/config.local.json)

trace: build
	@test -n "$(TRACE)" || { echo "usage: make trace TRACE=<16-character trace id>" >&2; exit 2; }
	$(SMLQ_BIN) --trace $(TRACE) --config $(or $(SMLQ_CONFIG_PATH),app/config.local.json)

# The on-demand AI regression suite. It needs the local llama.cpp server (make local, or the Compose brain service), so
# it is never part of local-gate; its own unit tests under scripts/tests are. The default mode runs each case through
# the installed binary's headless turn pipeline, so the target builds it first. `EVAL_ARGS` passes through to the
# script, e.g. EVAL_ARGS='--only tool-', EVAL_ARGS='--skip-judge' or EVAL_ARGS='--mode model'.
# make eval
# make eval EVAL_ARGS='--only tool-'
# make eval CONFIG=app/config.local.json CASES=tools/evals/cases.jsonl
eval: build
	$(PYTHON) scripts/eval.py --config $(or $(CONFIG),app/config.local.json) --bin $(abspath $(SMLQ_BIN)) \
		$(if $(CASES),--cases $(CASES),) $(if $(TOOLS),--tools $(TOOLS),) $(EVAL_ARGS)

# The libFuzzer smoke run: its own sanitizer tree (the preset carries -fsanitize=fuzzer,address,undefined), built only
# as the targets themselves and run against the checked-in seed corpora. The corpus under lib/ stays read-only; new
# units libFuzzer finds go to the build tree, and a crash's reproducer goes beside them. Bounded per target: FUZZ_RUNS
# and FUZZ_TIME stop the run, so a green `make fuzz` is a smoke check, not a fuzzing campaign.
# make fuzz
# make fuzz FUZZ_RUNS=5000 FUZZ_TIME=30
# make fuzz FUZZ_TIMEOUT=10
FUZZ_PRESET     ?= clang-22-libstdcxx-fuzz
FUZZ_RUNS       ?= 2000
FUZZ_TIME       ?= 10
FUZZ_TIMEOUT    ?= 5
FUZZ_MANIFEST    = build/$(FUZZ_PRESET)/fuzz-targets.txt
FUZZ_CORPUS_DIR  = build/$(FUZZ_PRESET)/fuzz/corpus
FUZZ_ARTIFACT_DIR = build/$(FUZZ_PRESET)/fuzz/artifacts

fuzz:
	@"$(MAKE)" configure PRESET=$(FUZZ_PRESET)
	@targets=$$(cut -d'|' -f1 $(FUZZ_MANIFEST) | sed 's|^.*/||' | tr '\n' ' '); \
		cmake --build --preset $(FUZZ_PRESET) --config Debug --parallel --target $$targets
	@set -eu; \
		mkdir -p "$(FUZZ_CORPUS_DIR)" "$(FUZZ_ARTIFACT_DIR)"; \
		while IFS='|' read -r binary corpus max_len; do \
			[ -n "$$binary" ] || continue; \
			target=$$(basename "$$binary" .exe); \
			mkdir -p "$(FUZZ_CORPUS_DIR)/$$target" "$(FUZZ_ARTIFACT_DIR)/$$target"; \
			max_args=; \
			if [ -n "$$max_len" ]; then max_args="-max_len=$$max_len"; fi; \
			echo "fuzz: $$target -- $(FUZZ_RUNS) runs, $(FUZZ_TIME)s cap"; \
			"$$binary" -runs=$(FUZZ_RUNS) -max_total_time=$(FUZZ_TIME) -timeout=$(FUZZ_TIMEOUT) $$max_args \
				-artifact_prefix="$(FUZZ_ARTIFACT_DIR)/$$target/" \
				"$(FUZZ_CORPUS_DIR)/$$target" "$$corpus"; \
		done < $(FUZZ_MANIFEST)


# make smoke PRESET=clang-22-libcxx-debug
smoke: build
	@$(PYTHON) scripts/smoke.py $(SMLQ_BIN) $(VERSION)

# ── Local Compose ──
# The three ways to run it. COMPOSE_LLM_BRAIN / COMPOSE_LLM_EMBED pick each server's device (reply gpu, embedding cpu by default; the
# reranker follows the embedding server) and COMPOSE_LLM_OBS=1 (the default) adds Prometheus + Grafana. The servers of
# a run that is not the double's are the three model servers, ComfyUI, which the image generator calls, and Piper,
# which the speech client calls. The scenarios and their files: DOCKER, Compose services; the helpers below the entry
# points maintain the stack.
# make local
# make local COMPOSE_LLM_BRAIN=gpu COMPOSE_LLM_EMBED=gpu
# make local COMPOSE_LLM_OBS=0
# ComfyUI and Piper are named beside the three servers: the host-run bot is not a service Compose would start the
# dependencies of, and a photo or a voice request would otherwise find no server.
local:
	$(LOCAL_COMPOSE) up -d llama-server-$(COMPOSE_LLM_BRAIN) llama-embed-$(COMPOSE_LLM_EMBED) llama-rerank-$(COMPOSE_LLM_EMBED) comfyui tts $(LOCAL_OBS_SERVICES)
	"$(MAKE)" local-run

# The local GPU swap: llama-server-gpu and comfyui are created but left stopped; llama-swap owns their start/stop and
# gpu-gate protects a render from background LLM calls. The bot runs with its own config and the CPU embed/rerank pair.
# make local-swap
local-swap:
	$(LOCAL_SWAP_CREATE) create llama-server-gpu comfyui
	$(LOCAL_SWAP_COMPOSE) up -d --build llama-swap gpu-gate llama-embed-cpu llama-rerank-cpu tts $(LOCAL_OBS_SERVICES)
	"$(MAKE)" local-run SMLQ_CONFIG_PATH=$(or $(SMLQ_CONFIG_PATH),app/config.local-swap.json)

# The bot in the development container too. The image is built once and the source, ./build, ./dist, ./data and the
# ccache volume are mounted, so a code change rebuilds only what ninja sees stale. `local-run` runs inside the
# container — Ctrl+C stops the bot, `local-down` the containers. app/config.local-docker.json must name the Compose
# service endpoints (LOCAL, The development container); SMLQ_CONFIG_PATH=<path inside the mounted tree> picks another.
# make local-docker
# make local-docker COMPOSE_LLM_BRAIN=gpu
# make local-docker COMPOSE_LLM_BRAIN=gpu SMLQ_CONFIG_PATH=app/config.local-docker.json
local-docker:
	$(LOCAL_COMPOSE) up -d
	$(LOCAL_COMPOSE) exec "$(COMPOSE_SERVICE)" $(LOCAL_DEPS_CHECK)
	$(LOCAL_COMPOSE) exec "$(COMPOSE_SERVICE)" make local-run SMLQ_CONFIG_PATH=$(or $(SMLQ_CONFIG_PATH),app/config.local-docker.json)

# The double answers both the completion and the embedding call: set llm.use_mock to true (LOCAL, Test double). The
# host-run bot reaches it on 127.0.0.1:8080, the container one as http-mock:8080.
# make local-mock
# make local-mock COMPOSE_LLM_OBS=0
local-mock:
	$(LOCAL_MOCK_COMPOSE) up -d http-mock $(LOCAL_OBS_SERVICES)
	"$(MAKE)" local-run SMLQ_CONFIG_PATH=$(or $(SMLQ_CONFIG_PATH),app/config.local-wiremock.json)

# make local-docker-mock
# make local-docker-mock SMLQ_CONFIG_PATH=app/config.local-docker-wiremock.json
local-docker-mock:
	$(LOCAL_MOCK_COMPOSE) up -d
	$(LOCAL_MOCK_COMPOSE) exec "$(COMPOSE_SERVICE)" $(LOCAL_DEPS_CHECK)
	$(LOCAL_MOCK_COMPOSE) exec "$(COMPOSE_SERVICE)" make local-run SMLQ_CONFIG_PATH=$(or $(SMLQ_CONFIG_PATH),app/config.local-docker-wiremock.json)

# --profile '*': a down without it leaves every profiled server running (DOCKER, Use service profiles). Rendered with
# the mock scenario, the widest local model: http-mock lives only in that file, and a `down` whose model lacks a
# service treats its container as an orphan and leaves it running.
# make local-down
local-down:
	$(LOCAL_MOCK_COMPOSE) --profiles-all down

# make local-logs
# make local-logs COMPOSE_SERVICE=http-mock
local-logs:
	$(LOCAL_COMPOSE) --profiles-all logs -f --tail=200 "$(COMPOSE_SERVICE)"

# make local-shell
local-shell:
	$(LOCAL_COMPOSE) exec "$(COMPOSE_SERVICE)" bash

# Renders the merged model of the scenario + the server choices + observability, without starting anything.
# make local-config COMPOSE_LLM_BRAIN=gpu
local-config:
	$(LOCAL_COMPOSE) config

# Load the GGUFs and their projector into the `models` volume — once per host, through the Docker API (tar over
# stdin), not a bind: the daemon resolves binds against its own filesystem and cannot see a checkout on a network
# share (LOCAL, One service alone). Verify the hashes it prints against DOCKER, Profiles. One volume serves every
# scenario (the project name is the same), so prod-models is this recipe too.
# make local-models
# make local-models COMPOSE_MODELS_SRC=/mnt/models
local-models:
	@ls "$(COMPOSE_MODELS_SRC)"/*.gguf >/dev/null 2>&1 || { echo "no .gguf in $(COMPOSE_MODELS_SRC)"; exit 2; }
	tar -C "$(COMPOSE_MODELS_SRC)" -cf - -- *.gguf | docker run --rm -i -v $(COMPOSE_PROJECT)_models:/m alpine:3.21 sh -c \
		'tar -xf - -C /m && cd /m && sha256sum *.gguf'
	@echo "loaded into $(COMPOSE_PROJECT)_models; compare hashes with docs/DOCKER.md, then restart the servers"
