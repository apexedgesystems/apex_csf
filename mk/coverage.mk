# ==============================================================================
# mk/coverage.mk - Code coverage instrumentation and reporting
#
# LLVM source-based coverage using Clang: annotated sources in HTML, the figures
# of each library's directory, and an LCOV export for CI integration.
#
# Coverage builds get their own CMake preset and build directory so they
# don't invalidate the normal `make debug` build.
# ==============================================================================

ifndef COVERAGE_MK_GUARD
COVERAGE_MK_GUARD := 1

# ------------------------------------------------------------------------------
# Configuration
# ------------------------------------------------------------------------------
# Note: Coverage is native-only. Cross-compiled and bare-metal targets
# don't support host-side coverage instrumentation.

COVERAGE_PRESET ?= hosted-x86_64-coverage
COVERAGE_DIR    := build/$(COVERAGE_PRESET)

# Minimum aggregate coverage required by `make coverage-check`. The aggregate is
# the union of the per-library measure: each library is scored against its own
# sources only, so each file counts once and shared headers are not multiplied
# across the libraries that include them. Floors sit a few points below the
# observed region/line numbers -- tight enough to catch a regression, with margin
# for normal churn. Ratchet up over time, never down; `?=` allows a per-run
# override. Ratcheted 55/58 -> 58/62 against observed 61.66/66.43 (nightly,
# 2026-07-03) after the sim/gnc/shm additions landed.
COVERAGE_MIN_LINE   ?= 58
COVERAGE_MIN_REGION ?= 62

# ------------------------------------------------------------------------------
# Targets
# ------------------------------------------------------------------------------

coverage: prep
	$(call _build,Coverage,$(COVERAGE_PRESET),$(COVERAGE_DIR))
	$(call log,coverage,Running coverage tests)
	@toolkeeper coverage --clean --profiles "$(COVERAGE_DIR)/profiles" >/dev/null
	@ctest --preset $(COVERAGE_PRESET) -L Coverage -j1 || true
	$(call log,coverage,Generating reports)
	@cmake --build "$(COVERAGE_DIR)" --target coverage-report

# Same as `coverage` but fails if aggregate region/line % drops below floor.
coverage-check: coverage
	@toolkeeper coverage --input "$(COVERAGE_DIR)/coverage/summary.json" \
	  --floor regions=$(COVERAGE_MIN_REGION) --floor lines=$(COVERAGE_MIN_LINE)

# Runs on a host without toolkeeper too: `make clean` calls it.
coverage-clean:
	$(call log,coverage,Cleaning coverage artifacts)
	@rm -rf "$(COVERAGE_DIR)/coverage" "$(COVERAGE_DIR)/profiles"

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: coverage coverage-check coverage-clean

endif  # COVERAGE_MK_GUARD
