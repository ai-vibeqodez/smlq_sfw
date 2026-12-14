# Formatting, lint, the sanitizers and coverage: the common quality targets, run by CI and locally. Reads PYTHON and
# BUILD_TYPE from the root Makefile; the file lists are taken by the recipes themselves, never when the makefiles are
# read (File discovery).

# ── Format and lint inputs ──
CLANG_FORMAT ?= clang-format-22
CLANG_TIDY   ?= clang-tidy-22
CLANGXX      ?= clang++-22
LINT_PRESET  ?= clang-22-libcxx-lint
# The one way to run `make local-gate` on a host without the clang-22 tools (Windows). Without it a missing tool fails
# the lint; a skip that reads as success is how an unlinted change reaches CI.
LINT_SKIP    ?=
# EXCLUDE_FROM_ALL targets must be listed here or their sources are never linted; the lint recipe checks it.
LINT_TARGETS ?= all smlq_sfw_tdlib_leak_probe smlq_sfw_e2e_support smlq_sfw_e2e_tests smlq_sfw_e2e_app
# Empty means serial. Test cases of one binary never overlap (RESOURCE_LOCK); binaries run side by side.
CTEST_JOBS   ?= --parallel
# Deliberately unquoted wherever it is expanded: `CTEST_ARGS='-R brain -E slow'` is several ctest arguments, split by
# the shell on purpose. A space inside one argument needs the caller's own quoting (`CTEST_ARGS='-R "a b"'`).
CTEST_ARGS   ?=

# ── Sanitizers and coverage inputs ──
ASAN_PRESET     ?= gcc-15-asan
TSAN_PRESET     ?= gcc-15-tsan
TSAN_SETARCH    ?= setarch $$(uname -m) -R
COVERAGE_PRESET ?= gcc-15-coverage
COVERAGE_XML    ?= coverage.xml
COVERAGE_HTML   ?= htmlcov
GCOV            ?= gcov-15
GCOVR_FILTERS   ?= app/ lib/
GCOVR_EXCLUDES  ?= lib/.*/tests/ app/tests/ app/main.cpp
# gcovr 8.8's strict function merge refuses an inline constructor a header emits into several TUs at different lines
# (the same `Error::Error` at two lines of core/error.hpp); `merge-use-line-min` is gcovr's own documented way to
# merge that one function to its first line without dropping the function or lowering line coverage.
GCOVR_OPTS      ?= --gcov-ignore-errors=no_working_dir_found --gcov-ignore-parse-errors=negative_hits.warn_once_per_file \
                   --exclude-unreachable-branches --exclude-throw-branches --print-summary \
                   --merge-mode-functions=merge-use-line-min
# Each word on its own, quoted: an option holding a `;` or a `$` must stay one gcovr argument, not shell code.
GCOVR_OPTS_QUOTED = $(foreach option,$(GCOVR_OPTS),'$(option)')

# ── File discovery ──
# A path in a contributor's branch may hold a space, a `;` or a newline, and a recipe that splices it into the shell
# makes the shell run it. So no file name is ever a make word here: `find -print0` writes every list, and only
# `xargs -0` or a script reading a NUL-separated `--*-from` file turns it back into names.
CPP_DIRS         := app lib
CPP_EXTS         := cpp cxx c hpp hxx h
CPP_FIND_ARGS    := $(patsubst %,-o -name '*.%',$(CPP_EXTS))
CPP_FIND         := find $(CPP_DIRS) -type f \( -false $(CPP_FIND_ARGS) \) -print0
# The @file guard's inputs: the same set as Doxyfile's source patterns, so the check and the generator agree.
DOCS_FIND        := find $(CPP_DIRS) -type f \( -name '*.hpp' -o -name '*.cpp' \) -print0
DOCS_MISSING     := build/docs-missing.list
# The other OS's platform sources are in no CMake target on this host, so clang-tidy cannot see them; scripts/lint.py
# syntax-checks the ones that need no OS headers.
OTHER_OS_SRC     := $(if $(filter Windows_NT,$(OS)),posix,win32)
OTHER_OS_TWIN_SOURCES := $(wildcard lib/shared/platform/src/$(OTHER_OS_SRC)/*.cpp)
# The two lists scripts/lint.py reads (--format-files-from, --sources-from); the twins are the only files left out.
LINT_DIR         := build/lint
LINT_FORMAT_LIST := $(LINT_DIR)/format-files.list
LINT_SOURCE_LIST := $(LINT_DIR)/sources.list
LINT_SOURCE_FIND := find $(CPP_DIRS) -type f \( -name '*.cpp' -o -name '*.cxx' -o -name '*.c' \) \
                      -not -path '*/src/$(OTHER_OS_SRC)/*' -not -name '$(OTHER_OS_SRC)_test.cpp' \
                      -not -path '*/tests/fuzz/*' -print0
# The fuzz targets are compiled only under SMLQ_FUZZ, so they have no compile command in the lint tree; `make fuzz`
# builds them in their own sanitizer tree, and CPP_FIND above still puts them through clang-format here.

.PHONY: format docs lint asan tsan coverage

# make format
format:
	@$(CPP_FIND) | xargs -0 -r $(CLANG_FORMAT) -i

# One invocation on purpose: LINT_SKIP=1 with a missing tool must end the whole target, not one step of it.
# MAKE_COMMAND, not MAKE: GNU make executes a recipe line that contains $(MAKE) even under `make -n`.
# The scripts' own tests run first, unconditionally: the gate covers nothing else under scripts/, so a broken helper
# (deps, lock, coverage, smoke) can otherwise sit under a green gate.
# make lint
# make lint LINT_SKIP=1
lint:
	@$(PYTHON) -m unittest discover -s scripts/tests
	@cmake -E make_directory $(LINT_DIR)
	@$(CPP_FIND) > $(LINT_FORMAT_LIST)
	@$(LINT_SOURCE_FIND) > $(LINT_SOURCE_LIST)
	@$(PYTHON) scripts/lint.py --make="$(MAKE_COMMAND)" --preset=$(LINT_PRESET) --targets $(LINT_TARGETS) \
		--clang-format=$(CLANG_FORMAT) --clang-tidy=$(CLANG_TIDY) --clangxx=$(CLANGXX) \
		$(if $(filter 1,$(LINT_SKIP)),--skip-if-missing) \
		--format-files-from=$(LINT_FORMAT_LIST) --sources-from=$(LINT_SOURCE_LIST) --twins $(OTHER_OS_TWIN_SOURCES)

# Doxygen cannot report a file without a block while EXTRACT_ALL is set, so the guard is here: a source file the
# docs would list without a brief fails the target instead of the reviewer noticing the silent gap. The loop asks
# `grep -q` file by file, so an unreadable file counts as a missing block, and no `grep -L` exit status (1 when every
# file matched, 123 once it goes through xargs) decides anything.
# make docs
docs:
	@command -v doxygen >/dev/null 2>&1 || { echo "ERROR: doxygen not found on PATH -- install it, see docs/DEVELOPMENT.md" >&2; exit 1; }
	@cmake -E make_directory build
	@$(DOCS_FIND) | xargs -0 -r sh -c 'for f do grep -q "@file" "$$f" || printf "%s\n" "$$f"; done' sh > $(DOCS_MISSING)
	@if [ -s $(DOCS_MISSING) ]; then echo "ERROR: no @file block in:" >&2; cat $(DOCS_MISSING) >&2; exit 1; fi
	@cmake -E make_directory build/doxygen
	doxygen Doxyfile
	@echo "Doxygen HTML: build/doxygen/html/index.html"

# The sanitizer presets are gcc-15 (DEVELOPMENT, Toolchains); CTEST_ARGS passes through to the sub-make.
# make asan
# make asan CTEST_ARGS='-R brain'
asan:
	"$(MAKE)" test PRESET=$(ASAN_PRESET)

# make tsan
tsan:
	"$(MAKE)" build PRESET=$(TSAN_PRESET)
	@if command -v setarch >/dev/null 2>&1; then \
		$(TSAN_SETARCH) "$(MAKE)" ctest-only PRESET=$(TSAN_PRESET); \
	else \
		"$(MAKE)" ctest-only PRESET=$(TSAN_PRESET); \
	fi

# make coverage
coverage:
	$(PYTHON) scripts/coverage.py --make="$(MAKE_COMMAND)" --preset=$(COVERAGE_PRESET) --gcov=$(GCOV) \
		--filters $(GCOVR_FILTERS) --excludes $(GCOVR_EXCLUDES) --xml="$(COVERAGE_XML)" --html="$(COVERAGE_HTML)" \
		$(if $(GCOVR_OPTS),-- $(GCOVR_OPTS_QUOTED))
