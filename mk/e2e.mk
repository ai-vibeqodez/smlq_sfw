# The on-demand end-to-end suite: the scenario catalog under docs/e2e/, run through the test-mode binaries and the
# WireMock double — scripts/e2e_harness/support.py's local HTTP server over the checked-in mappings, no Docker. The
# process cases need a built preset and the installed dist/<preset>/bin/smlq_sfw, so it is never part of local-gate;
# its own unit tests live in scripts/tests and run with make lint. `E2E_ARGS` passes through to the runner.
#
# make e2e
# make e2e E2E_ARGS='--only E2E-ACCESS-'
# make e2e E2E_ARGS='--graph-only --verbose'
E2E_ARGS ?=
E2E_TARGETS = smlq_sfw_e2e_tests smlq_sfw_e2e_app
.PHONY: e2e e2e-coverage-check
e2e:
	cmake --build --preset $(PRESET) --config $(BUILD_TYPE) --target $(E2E_TARGETS) --parallel
	$(PYTHON) scripts/e2e.py --preset $(PRESET) $(E2E_ARGS)

# Text only, no PRESET: CI's floor under make e2e. An [auto-e2e] case has its tag in a .cpp or its process case.
# make e2e-coverage-check
e2e-coverage-check:
	@$(PYTHON) scripts/e2e.py --coverage --sources
