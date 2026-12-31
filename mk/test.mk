# ==============================================================================
# mk/test.mk - Test execution
#
# CTest wrappers for unit tests and timing-sensitive tests.
# Supports both serial and parallel execution modes with TTY output and logging.
#
# Note: Performance tests (ptst/) are not in CTest. Run directly:
#   ./build/hosted-x86_64-debug/bin/ptests/LibraryName_PTEST
# ==============================================================================

ifndef TEST_MK_GUARD
TEST_MK_GUARD := 1

# ------------------------------------------------------------------------------
# Configuration
# ------------------------------------------------------------------------------
# Note: Tests run on native host builds only. Cross-compiled targets (Jetson,
# RPi) and bare-metal targets (STM32) require on-device execution.

# Uses BUILD_DIR and NUM_JOBS from common.mk

# Test labels (must match CMake test properties)
COVERAGE_LABEL ?= Coverage
TIMING_LABEL   ?= Timing
CUDA_LABEL     ?= cuda

# Log files
TEST_LOG ?= ctest.log

# Python tools directory
PY_TOOLS_DIR := tools

# ------------------------------------------------------------------------------
# CTest Command Presets
# ------------------------------------------------------------------------------
# Test-execution config (LD_LIBRARY_PATH, output-on-failure, no-tests-ignore)
# lives in the CMake testPresets; Make selects only the label subset and the
# serial/parallel strategy. TEST_PRESET is the testPreset name (== build-dir
# basename, which equals the preset name by convention).

TEST_PRESET ?= $(notdir $(BUILD_DIR))
LOG_FILE    := $(BUILD_DIR)/$(TEST_LOG)

# CUDA-labeled tests link the NVIDIA driver and only load where a GPU is
# present, so the default run drops them on a driverless host (an explicit
# testp-cuda still selects them). HAVE_GPU is non-empty when a device is
# visible; override it (make testp HAVE_GPU=) to force the CPU-only set.
HAVE_GPU := $(shell nvidia-smi -L >/dev/null 2>&1 && echo 1)
CUDA_LE  := $(if $(HAVE_GPU),,|$(CUDA_LABEL))

# All tests except Coverage (and CUDA where no GPU), serial execution
# Note: Perf tests are not in CTest (use bin/ptests/* directly)
CTEST_ALL_SERIAL := ctest --preset $(TEST_PRESET) -LE "$(COVERAGE_LABEL)$(CUDA_LE)" -j1

# All tests except Coverage and Timing (and CUDA where no GPU), parallel
CTEST_ALL_PARALLEL := ctest --preset $(TEST_PRESET) -LE "$(COVERAGE_LABEL)|$(TIMING_LABEL)$(CUDA_LE)" -j$(NUM_JOBS)

# Timing tests only, serial execution
CTEST_TIMING_SERIAL := ctest --preset $(TEST_PRESET) -L "$(TIMING_LABEL)" -j1

# CUDA-labeled tests only, parallel execution (needs a GPU at runtime)
CTEST_CUDA_PARALLEL := ctest --preset $(TEST_PRESET) -L "$(CUDA_LABEL)" -LE "$(COVERAGE_LABEL)" -j$(NUM_JOBS)

# ------------------------------------------------------------------------------
# Internal Helpers
# ------------------------------------------------------------------------------

# Log section header (outputs to stdout, caller handles tee)
# Usage: $(call _test_header,title)
define _test_header
printf '%s\nctest: %s\ndir: %s\n%s\n' "============================================================" "$(1)" "$(BUILD_DIR)" "------------------------------------------------------------"
endef

# Log section footer (outputs to stdout, caller handles tee)
# Usage: $(call _test_footer,summary,logfile)
define _test_footer
printf '%s\ndone: %s\nlog: %s\n%s\n' "------------------------------------------------------------" "$(1)" "$(2)" "============================================================"
endef

# ------------------------------------------------------------------------------
# Targets
# ------------------------------------------------------------------------------

# All tests (serial) - excludes Coverage and Perf labels
test: debug
	$(call log,test,Running all tests (serial))
	@: > "$(LOG_FILE)"
	@$(call _test_header,ALL (serial) - excluding: $(COVERAGE_LABEL)) | tee -a "$(LOG_FILE)"
	@bash -o pipefail -c '$(CTEST_ALL_SERIAL) 2>&1 | tee -a "$(LOG_FILE)"'
	@$(call _test_footer,all (serial),$(LOG_FILE)) | tee -a "$(LOG_FILE)"

# Parallel tests - runs non-timing parallel, then timing serial
testp: debug
	$(call log,test,Running tests (parallel + timing serial))
	@: > "$(LOG_FILE)"
	@$(call _test_header,NON-TIMING (parallel -j$(NUM_JOBS))) | tee -a "$(LOG_FILE)"
	@bash -o pipefail -c '$(CTEST_ALL_PARALLEL) 2>&1 | tee -a "$(LOG_FILE)"'
	@printf '\n' | tee -a "$(LOG_FILE)"
	@$(call _test_header,TIMING (serial)) | tee -a "$(LOG_FILE)"
	@bash -o pipefail -c '$(CTEST_TIMING_SERIAL) 2>&1 | tee -a "$(LOG_FILE)"'
	@$(call _test_footer,parallel + timing,$(LOG_FILE)) | tee -a "$(LOG_FILE)"

# CPU tests only - force-excludes the cuda set regardless of GPU presence
testp-cpu:
	@$(MAKE) --no-print-directory testp HAVE_GPU=

# CUDA tests only - selects the cuda-labeled set (needs a GPU at runtime)
testp-cuda: debug
	$(call log,test,Running CUDA tests (parallel))
	@: > "$(LOG_FILE)"
	@$(call _test_header,CUDA (parallel -j$(NUM_JOBS))) | tee -a "$(LOG_FILE)"
	@bash -o pipefail -c '$(CTEST_CUDA_PARALLEL) 2>&1 | tee -a "$(LOG_FILE)"'
	@$(call _test_footer,cuda (parallel),$(LOG_FILE)) | tee -a "$(LOG_FILE)"

# Python tools unit tests. uv keeps the env in-tree (.venv) and resolves
# offline in the build images from the baked uv cache (UV_OFFLINE=1).
# `uv lock --check` first: the build, the release and the image bake read the
# workspace's members and dependencies from the lock with --frozen, so the
# lock must agree with the manifests (the check resolves offline from the
# cache).
# --no-editable: test the project installed the way the wheel ships, and skip
# the editable-install machinery (its `editables` backend never enters the
# lock, so an editable sync could not resolve offline anyway).
# A demo's checkout scripts keep their tests beside them, in the demo's
# test/ directory; the gate collects those directories with the members'
# own (`*/py/*/tests`, named explicitly because positional paths replace
# the root manifest's testpaths).
PY_DEMO_TEST_DIRS := demos/apex_action_demo/test demos/apex_horizon_demo/rover_mcu/test
test-py:
	$(call log,test,Running Python tools tests)
	@cd "$(PY_TOOLS_DIR)" && uv lock --check && uv sync --frozen --no-editable --all-packages && \
	  (uv run --no-sync pytest -v */py/*/tests $(addprefix $(CURDIR)/,$(PY_DEMO_TEST_DIRS)) || test $$? -eq 5)

# Rust tools unit tests, by role. ROLES names the roles whose crates are tested
# (default: every role, which is the whole workspace). A crate is a member
# manifest under tools/<role>/rust/, so a new crate needs no entry here.
# check-ci-crates first: CI runs one role's tests for a change in that role,
# which is only sound while no crate of another role links it unannounced.
test-rust: check-ci-crates
	$(call log,test,Running Rust tools tests ($(ROLES)))
	@cd tools && for role in $(ROLES); do \
	  for manifest in "$$role"/rust/*/Cargo.toml; do \
	    cargo test --locked --manifest-path "$$manifest" || exit 1; \
	  done; \
	done

# Shell tools smoke: exercises ops_sdk_package.sh end to end against a
# synthetic build tree (a stub struct dictionary) and asserts the SDK
# tarball's shape; then package-tools.sh against a stub tools tree and
# wheel dir: every wheel ships under its name, and a wheel that cannot be
# copied (its destination name is taken by a directory, which no user can
# overwrite with a file) fails the packager and leaves that destination as
# it was; a wheels dir that does not exist fails with the no-wheel message;
# a wheels dir that holds a wheel it cannot reach fails before anything is
# written, where a partial list would have shipped one wheel of two.
# Host-runnable in seconds -- bash and tar only -- so the shell
# tools have an executed check, not just shellcheck's static one.
test-sh:
	$(call log,test,Running shell tools smoke)
	@tmp=$$(mktemp -d) && trap 'rm -rf "$$tmp"' EXIT && \
	  mkdir -p "$$tmp/build/apex_data_db" "$$tmp/build/tprm_templates" && \
	  printf '{"structs":{"SmokeParams":{"category":"TUNABLE_PARAM","fields":[]}}}\n' \
	    > "$$tmp/build/apex_data_db/SmokeComponent.json" && \
	  printf '[SmokeParams]\n' > "$$tmp/build/tprm_templates/SmokeComponent_SmokeParams.toml" && \
	  bash tools/ops/sh/bin/ops_sdk_package.sh --app SmokeApp --build-dir "$$tmp/build" && \
	  tarball="$$tmp/build/ops_sdk/SmokeApp-ops-sdk.tar.gz" && \
	  test -f "$$tarball" && \
	  tar -tzf "$$tarball" | grep -q "SmokeApp/structs/SmokeComponent.json" && \
	  tar -tzf "$$tarball" | grep -q "SmokeApp/templates/SmokeComponent_SmokeParams.toml" && \
	  tar -tzf "$$tarball" | grep -q "SmokeApp/README.md"
	@tmp=$$(mktemp -d) && trap 'rm -rf "$$tmp"' EXIT && \
	  mkdir -p "$$tmp/bin/tools/ops" "$$tmp/wheels/ops" "$$tmp/wheels/analysis" "$$tmp/taken" && \
	  printf '#!/bin/sh\n' > "$$tmp/bin/tools/ops/smoke-tool" && \
	  printf 'ops' > "$$tmp/wheels/ops/smoke_ops-0.0.0-py3-none-any.whl" && \
	  printf 'analysis' > "$$tmp/wheels/analysis/smoke_analysis-0.0.0-py3-none-any.whl" && \
	  bash tools/build/sh/package-tools.sh "$$tmp/bin/tools" "$$tmp/wheels" "$$tmp/out" 0.0.0 > /dev/null && \
	  test -f "$$tmp/out/apex-tools-0.0.0-x86_64-linux.tar.gz" && \
	  test "$$(cat "$$tmp/out/smoke_ops-0.0.0-py3-none-any.whl")" = ops && \
	  test "$$(cat "$$tmp/out/smoke_analysis-0.0.0-py3-none-any.whl")" = analysis && \
	  mkdir "$$tmp/taken/smoke_ops-0.0.0-py3-none-any.whl" && \
	  if bash tools/build/sh/package-tools.sh "$$tmp/bin/tools" "$$tmp/wheels" "$$tmp/taken" 0.0.0 > /dev/null 2>&1; then \
	    printf '[test] package-tools.sh reported success over a failed wheel copy\n' >&2; exit 1; fi && \
	  test -d "$$tmp/taken/smoke_ops-0.0.0-py3-none-any.whl" && \
	  if bash tools/build/sh/package-tools.sh "$$tmp/bin/tools" "$$tmp/absent" "$$tmp/none" 0.0.0 > /dev/null 2> "$$tmp/err"; then \
	    printf '[test] package-tools.sh reported success without a wheels dir\n' >&2; exit 1; fi && \
	  grep -q 'no wheel under' "$$tmp/err" && \
	  chmod 000 "$$tmp/wheels/analysis" && \
	  if [ -r "$$tmp/wheels/analysis" ]; then \
	    chmod 755 "$$tmp/wheels/analysis"; \
	    printf '[test] unreadable-wheels control skipped: this user reads a mode-000 directory\n'; \
	  else \
	    rc=0; bash tools/build/sh/package-tools.sh "$$tmp/bin/tools" "$$tmp/wheels" "$$tmp/partial" 0.0.0 > /dev/null 2> "$$tmp/err" || rc=$$?; \
	    chmod 755 "$$tmp/wheels/analysis"; \
	    [ "$$rc" -ne 0 ] || { printf '[test] package-tools.sh reported success over a wheels dir it could not read\n' >&2; exit 1; }; \
	    grep -q 'cannot read every directory' "$$tmp/err" && test ! -e "$$tmp/partial"; \
	  fi
	$(call log_ok,test,shell smoke: SDK tarball shape verified; package-tools.sh ships every wheel; fails on a failed copy; names a missing wheels dir; refuses a wheels dir it cannot read)

# ------------------------------------------------------------------------------
# Conformance contracts (compat/)
# ------------------------------------------------------------------------------
# One command per contract, running every in-repo suite that pins it; the
# gate runs the same suites via the ci classifier when a contract or one of
# its sides changes. Requires a debug build for the C++ side.

COMPAT_CONTRACTS := tprm

compat: $(addprefix compat-,$(COMPAT_CONTRACTS))

compat-tprm:
	$(call log,compat,Verifying the TPRM contract (rust + C++))
	@cd tools && cargo test --locked -p apex-tprm --test golden_vectors
	@GTEST_FILTER='GoldenVectors.*' \
	  "$(BUILD_DIR)/bin/utests/TestSystemCoreSystemComponent"
	$(call log_ok,compat,TPRM contract green on both sides)

.PHONY: compat compat-tprm

# ------------------------------------------------------------------------------
# cdef: spec-generated .auto headers (regen + drift gate)
# ------------------------------------------------------------------------------
# Every apex_data.toml with a [[fields.<Struct>]] spec owns committed
# .auto headers generated from it. `make cdef` regenerates in place;
# `make check-cdef` regenerates to a scratch tree and diffs, so a
# hand-edited generated file (or a stale one after a spec change)
# cannot merge. Requires the rust tools (cdef_gen).

# Spec-defined layouts come from inline [[fields]] arrays or a
# referenced proto_spec file; either marks the manifest as owning
# committed .auto artifacts.
CDEF_MANIFESTS := $(shell grep -rlE "^(\[\[fields\.|proto_spec)" --include="*_data.toml" --include="apex_data.toml" demos src apps 2>/dev/null)

cdef: tools-build
	$(call log,cdef,Regenerating .auto headers from component specs)
	@for m in $(CDEF_MANIFESTS); do \
	  "$(BUILD_DIR)/bin/tools/build/cdef_gen" --manifest "$$m" || exit 1; \
	done
	$(call log_ok,cdef,.auto headers regenerated)

# A directory may hold several manifests emitting into one .auto tree
# (e.g. hil model: plant + vfc), so regeneration and diffing group by
# directory -- every manifest of a directory regenerates into the same
# scratch before the whole tree is compared.
check-cdef: tools-build
	$(call log,check-cdef,Diffing committed .auto headers against their specs)
	@fail=0; for dir in $$(for m in $(CDEF_MANIFESTS); do dirname "$$m"; done | sort -u); do \
	  scratch=$$(mktemp -d); \
	  for m in $(CDEF_MANIFESTS); do \
	    [ "$$(dirname "$$m")" = "$$dir" ] || continue; \
	    "$(BUILD_DIR)/bin/tools/build/cdef_gen" --manifest "$$m" --output "$$scratch" > /dev/null || exit 1; \
	  done; \
	  if ! diff -ru "$$dir/.auto" "$$scratch" > /dev/null 2>&1; then \
	    printf '[check-cdef] DRIFT: %s/.auto does not match its specs\n' "$$dir"; \
	    diff -ru "$$dir/.auto" "$$scratch" | head -20; \
	    fail=1; \
	  fi; \
	  rm -rf "$$scratch"; \
	done; \
	[ $$fail -eq 0 ] || exit 1
	$(call log_ok,check-cdef,.auto headers match their specs)

# Every registered data manifest must produce its dictionary with no
# entry left behind a `_warning` key, because ground tooling regenerates
# its target directories from these. The inventory is the one CMake
# writes at configure from the apex_add_data_manifest registrations (the
# same list apex-data-db consumes); the tools-build prerequisite
# configures the tree, so the list is present. Generation goes to a
# scratch tree so the gate is read-only; the first failing manifest
# fails it.
check-data-db: tools-build
	$(call log,check-data-db,Generating every registered dictionary to a scratch tree)
	@list="$(BUILD_DIR)/apex_data_manifests.txt"; \
	[ -s "$$list" ] || { printf '[check-data-db] no registered manifests in %s\n' "$$list"; exit 1; }; \
	scratch=$$(mktemp -d) || exit 1; fail=0; count=0; \
	while IFS= read -r m; do \
	  [ -z "$$m" ] && continue; \
	  count=$$((count + 1)); \
	  "$(BUILD_DIR)/bin/tools/build/apex_data_gen" --manifest "$$m" --output "$$scratch" > /dev/null || { fail=1; break; }; \
	done < "$$list"; \
	if [ $$fail -eq 0 ] && grep -l '"_warning"' "$$scratch"/*.json; then \
	  printf '[check-data-db] a dictionary above carries a _warning entry\n'; fail=1; \
	fi; \
	rm -rf "$$scratch"; \
	[ $$fail -eq 0 ] || exit 1; \
	printf '[check-data-db] %s registered dictionaries generate clean\n' "$$count"

# Contract checks for the pieces check-data-db stands on, so that removing
# the helper's explicit-path error or the gate's failure propagation cannot
# pass CI on valid inputs alone.
#
# check-data-manifest-helper configures cmake/apex/test/data_manifest once
# per case and asserts status, the registered list and the diagnostic.
# check-data-db-contract hands the real check-data-db recipe a scratch
# BUILD_DIR holding the built generator and a one-entry registered list per
# fixture under tools/build/fixtures/check-data-db, asserting the gate's verdict.
HELPER_FIXTURE := cmake/apex/test/data_manifest
GATE_FIXTURES := tools/build/fixtures/check-data-db

# apex/BuildInfo generator contract: the tree state follows tracked content
# (diff settings cannot move it, a textconv driver cannot hide an edit) and the
# description takes its documented forms. The fixture builds its own
# repositories under a scratch directory and runs the real generator on them.
BUILD_INFO_FIXTURE := cmake/apex/test/build_info/fixture.cmake

# apex/Manifest `headers` contract: every declared header keeps its own
# generated translation unit. The fixture configures and builds one library
# directory per case with the real helper: two same-named headers both
# compile, a broken first one fails the build rather than being replaced by
# the second, and two paths that map to one TU name fail the configure.
MANIFEST_HEADERS_FIXTURE := cmake/apex/test/manifest_headers

# apex/Packaging bundle contract: a bundle packages from a tree where nothing
# is built, carries one tool of each kind so that each runs from a copy of the
# package elsewhere, and refuses what cannot work on the target (an unknown
# tool, a tool of another architecture, tools in a bare-metal build). The
# cases and their assertions live in the script beside the fixture.
BUNDLE_PACKAGING_CHECK := cmake/apex/test/bundle_packaging/check.sh

check-bundle-packaging:
	$(call log,check-bundle-packaging,Packaging the bundle fixture per case)
	@bash "$(BUNDLE_PACKAGING_CHECK)"

check-manifest-headers:
	$(call log,check-manifest-headers,Configuring and building the lib.manifest headers fixture per case)
	@scratch=$$(mktemp -d) || exit 1; fail=0; \
	cfg() { cmake -S "$(MANIFEST_HEADERS_FIXTURE)" -B "$$scratch/$$1" -G Ninja -DCASE="$$1" > "$$scratch/$$1.cfg.log" 2>&1; echo $$?; }; \
	bld() { cmake --build "$$scratch/$$1" > "$$scratch/$$1.build.log" 2>&1; echo $$?; }; \
	expect() { grep -q -- "$$2" "$$scratch/$$1" || { printf '[check-manifest-headers] %s: missing "%s"\n' "$$1" "$$2"; fail=1; }; }; \
	tus="$$scratch/same_name/same_name/manifest_headers"; \
	[ "$$(cfg same_name)" -eq 0 ] && [ -f "$$tus/inc_Widget_hpp_first.cpp" ] && [ -f "$$tus/inc_detail_Widget_hpp_first.cpp" ] \
	  || { printf '[check-manifest-headers] same_name: expected a configure with one TU per declared header\n'; fail=1; }; \
	[ "$$(bld same_name)" -eq 0 ] && [ "$$(find "$$scratch/same_name" -name '*_first.cpp.o' | wc -l)" -eq 2 ] \
	  || { printf '[check-manifest-headers] same_name: expected both header TUs to compile\n'; fail=1; }; \
	[ "$$(cfg first_broken)" -eq 0 ] || { printf '[check-manifest-headers] first_broken: expected the configure to pass\n'; fail=1; }; \
	[ "$$(bld first_broken)" -ne 0 ] || { printf '[check-manifest-headers] first_broken: expected the build to fail on the first header\n'; fail=1; }; \
	expect first_broken.build.log 'FIRST_DECLARED_HEADER_WAS_COMPILED'; \
	[ "$$(cfg collision)" -ne 0 ] || { printf '[check-manifest-headers] collision: expected a configure error\n'; fail=1; }; \
	expect collision.cfg.log 'two declared headers share one generated translation unit'; \
	expect collision.cfg.log 'inc/wide-gap.hpp'; expect collision.cfg.log 'inc/wide_gap.hpp'; \
	rm -rf "$$scratch"; \
	[ $$fail -eq 0 ] || exit 1
	$(call log_ok,check-manifest-headers,same-named headers each compile; a broken first header fails the build; a shared TU name fails configure)

check-build-info:
	$(call log,check-build-info,Running the apex/BuildInfo generator fixture)
	@scratch=$$(mktemp -d) || exit 1; \
	  cmake -DMODULE="$(CURDIR)/cmake/apex/BuildInfo.cmake" \
	        -DTEMPLATE="$(CURDIR)/src/utilities/build_info/src/BuildInfo.cpp.in" \
	        -DGIT_EXECUTABLE="$$(command -v git)" -DWORK="$$scratch" \
	        -P "$(CURDIR)/$(BUILD_INFO_FIXTURE)"; status=$$?; rm -rf "$$scratch"; exit $$status

check-data-manifest-helper:
	$(call log,check-data-manifest-helper,Configuring the apex_add_data_manifest fixture per case)
	@scratch=$$(mktemp -d) || exit 1; fail=0; \
	run() { cmake -S "$(HELPER_FIXTURE)" -B "$$scratch/$$1" -DCASE="$$1" > "$$scratch/$$1.log" 2>&1; echo $$?; }; \
	expect() { grep -q -- "$$2" "$$scratch/$$1.log" || { printf '[check-data-manifest-helper] %s: missing diagnostic "%s"\n' "$$1" "$$2"; fail=1; }; }; \
	[ "$$(run default-absent)" -eq 0 ] && [ ! -s "$$scratch/default-absent/apex_data_manifests.txt" ] \
	  || { printf '[check-data-manifest-helper] default-absent: expected success with an empty list\n'; fail=1; }; \
	[ "$$(run valid)" -eq 0 ] && grep -q 'present_data.toml$$' "$$scratch/valid/apex_data_manifests.txt" \
	  || { printf '[check-data-manifest-helper] valid: expected success listing present_data.toml\n'; fail=1; }; \
	[ "$$(run explicit-missing)" -ne 0 ] || { printf '[check-data-manifest-helper] explicit-missing: expected a configure error\n'; fail=1; }; \
	expect explicit-missing 'MANIFEST path does not exist'; expect explicit-missing 'missing_data.toml'; \
	[ "$$(run notfound)" -ne 0 ] || { printf '[check-data-manifest-helper] notfound: expected a configure error\n'; fail=1; }; \
	expect notfound 'MANIFEST path does not exist'; expect notfound 'NOTFOUND'; \
	[ "$$(run keyword-without-value)" -ne 0 ] || { printf '[check-data-manifest-helper] keyword-without-value: expected a configure error\n'; fail=1; }; \
	expect keyword-without-value 'use no arguments or MANIFEST <path>'; \
	[ "$$(run stray-argument)" -ne 0 ] || { printf '[check-data-manifest-helper] stray-argument: expected a configure error\n'; fail=1; }; \
	expect stray-argument 'use no arguments or MANIFEST <path>'; expect stray-argument 'OFF'; \
	rm -rf "$$scratch"; \
	[ $$fail -eq 0 ] || exit 1
	$(call log_ok,check-data-manifest-helper,default no-op; valid listed; missing and -NOTFOUND paths and bare or stray arguments fail configure)

check-data-db-contract: tools-build
	$(call log,check-data-db-contract,Driving check-data-db with one fixture per verdict)
	@scratch=$$(mktemp -d) || exit 1; fail=0; \
	mkdir -p "$$scratch/bin/tools/build" && ln -s "$(abspath $(BUILD_DIR))/bin/tools/build/apex_data_gen" "$$scratch/bin/tools/build/apex_data_gen"; \
	run() { printf '%s\n' "$(abspath $(GATE_FIXTURES))/$$1/apex_data.toml" > "$$scratch/apex_data_manifests.txt"; \
	        $(MAKE) --no-print-directory -o tools-build check-data-db BUILD_DIR="$$scratch" > "$$scratch/$$1.log" 2>&1; echo $$?; }; \
	expect() { grep -q -- "$$2" "$$scratch/$$1.log" || { printf '[check-data-db-contract] %s: missing "%s"\n' "$$1" "$$2"; fail=1; }; }; \
	[ "$$(run valid)" -eq 0 ] || { printf '[check-data-db-contract] valid: expected the gate to pass\n'; fail=1; }; \
	expect valid '1 registered dictionaries generate clean'; \
	[ "$$(run broken-header)" -ne 0 ] || { printf '[check-data-db-contract] broken-header: expected the gate to fail\n'; fail=1; }; \
	expect broken-header 'declares header'; \
	[ "$$(run warning)" -ne 0 ] || { printf '[check-data-db-contract] warning: expected the gate to fail\n'; fail=1; }; \
	expect warning 'carries a _warning entry'; \
	rm -rf "$$scratch"; \
	[ $$fail -eq 0 ] || exit 1
	$(call log_ok,check-data-db-contract,valid passes; a declared-header error and a _warning entry fail the gate)

.PHONY: cdef check-cdef check-data-db check-data-manifest-helper check-data-db-contract check-build-info check-manifest-headers
.PHONY: check-bundle-packaging

# The change classifier's contract: for a set of changed paths, which CI jobs
# run and whether the gate images are rebuilt. The rules live in the script the
# workflow calls; the cases beside the fixture name hold them to it, and a
# recorded crate graph with two links the rules miss holds the crate check to
# its refusal. A table in which every case is wrong holds the check to failing
# each. An image input written in a form the script does not read has to stop
# every way it is run, so each is run in a scratch tree whose base Dockerfile
# is the fixture of such inputs. The cases also hold whole Dockerfiles, byte
# for byte, to the way docker puts lines together; one of them (a COPY after a
# line that ends in two backslashes) is run in that tree too, where the command
# and --dockerfiles have to select it. What the workflow acts on is the
# command's printed lines, so printed.txt records them: each `#` line names
# changed paths (none for a bare `#`) and the lines after it are what the
# command prints for them. Running the command for every `#` line has to
# reproduce the file exactly, and every output the workflow maps or a job reads
# has to be one of those lines. Runs on a bare host (stock Python).
CI_WORKFLOW := .github/workflows/ci.yml
CI_CLASSIFY := tools/build/py/bin/ci-classify.py
CI_CLASSIFY_FIXTURES := tools/build/fixtures/ci-classify
CI_CLASSIFY_CASES := $(CI_CLASSIFY_FIXTURES)/cases.txt
CI_CLASSIFY_MISSED := $(CI_CLASSIFY_FIXTURES)/crates_missed.json

check-ci-classify:
	@python3 "$(CI_CLASSIFY)" --check "$(CI_CLASSIFY_CASES)"
	@out=$$(python3 "$(CI_CLASSIFY)" --check "$(CI_CLASSIFY_FIXTURES)/failing_cases.txt" 2>&1); rc=$$?; \
	  if [ $$rc -ne 1 ] || ! printf '%s\n' "$$out" | grep -qxF '[check-ci-classify] 4 cases, 4 failed'; then \
	    printf '%s\n' "$$out"; \
	    echo "[check-ci-classify] the check passed a case of the table in which every case is wrong (exit $$rc)"; \
	    exit 1; \
	  fi
	@scratch=$$(mktemp -d) && mkdir -p "$$scratch/docker/dev" && \
	  cp "$(CI_CLASSIFY_FIXTURES)/whole_tree.Dockerfile" "$$scratch/docker/dev/cuda.Dockerfile" || exit 1; \
	  fail=0; \
	  for refused in "refused.Dockerfile=6: COPY source " "escape_directive.Dockerfile.txt=1: the escape directive "; do \
	    cp "$(CI_CLASSIFY_FIXTURES)/$${refused%%=*}" "$$scratch/docker/base.Dockerfile" || exit 1; \
	    for mode in "" "--dockerfiles" "--check /dev/null"; do \
	      out=$$(cd "$$scratch" && echo README.md | python3 "$(abspath $(CI_CLASSIFY))" $$mode 2>&1); rc=$$?; \
	      if [ $$rc -eq 0 ] || [ "$$out" != "$$(printf '%s\n' "$$out" | grep "^docker/base.Dockerfile:$${refused#*=}")" ]; then \
	        printf '%s\n' "$$out"; \
	        echo "[check-ci-classify] ci-classify.py $$mode read $${refused%%=*}, which it has to refuse (exit $$rc)"; \
	        fail=1; \
	      fi; \
	    done; \
	  done; \
	  printf 'FROM scratch AS bakes\nRUN true \\\\\nCOPY tools/uv.lock /tmp/\n' > "$$scratch/docker/base.Dockerfile"; \
	  bake=$$(cd "$$scratch" && echo tools/uv.lock | python3 "$(abspath $(CI_CLASSIFY))" 2>&1 | grep -x 'bakes_py=true'); \
	  named=$$(cd "$$scratch" && echo tools/uv.lock | python3 "$(abspath $(CI_CLASSIFY))" --dockerfiles 2>&1); \
	  if [ "$$bake" != "bakes_py=true" ] || [ "$$named" != "docker/base.Dockerfile" ]; then \
	    echo "[check-ci-classify] a COPY after a line that ends in two backslashes is not read (bake: [$$bake], rebuilt: [$$named])"; \
	    fail=1; \
	  fi; \
	  rm -rf "$$scratch"; \
	  [ $$fail -eq 0 ] || exit 1
	@named=$$(echo docker/toolkeeper.Dockerfile | python3 "$(CI_CLASSIFY)" --dockerfiles 2>&1); \
	  if ! printf '%s\n' "$$named" | grep -qxF 'docker/base.Dockerfile'; then \
	    echo "[check-ci-classify] a change to the tools image does not rebuild the base file's images (rebuilt: [$$named])"; \
	    exit 1; \
	  fi
	@out=$$(python3 "$(CI_CLASSIFY)" --check-crates < "$(CI_CLASSIFY_MISSED)" 2>&1); rc=$$?; \
	  if [ $$rc -ne 1 ] || ! printf '%s\n' "$$out" | grep -qxF '[check-ci-crates] 4 crates, 2 missed'; then \
	    printf '%s\n' "$$out"; \
	    echo "[check-ci-classify] the crate check passed a graph with two missed links (exit $$rc)"; \
	    exit 1; \
	  fi
	@want="$(CI_CLASSIFY_FIXTURES)/printed.txt"; \
	got=$$(grep '^#' "$$want" | while read -r _ paths; do \
	    printf '# %s\n' "$$paths" | sed 's/ *$$//'; \
	    printf '%s\n' $$paths | python3 "$(CI_CLASSIFY)" || echo "exit $$?"; \
	  done); \
	if [ "$$got" != "$$(cat "$$want")" ]; then \
	  printf '%s\n' "$$got" | diff "$$want" -; \
	  echo "[check-ci-classify] the command does not print what $$want records"; \
	  exit 1; \
	fi; \
	n=$$(grep -c '^#' "$$want"); \
	printed=$$(sed -n 's/=.*//p' "$$want" | sort -u); \
	mapped=$$(grep -oE 'steps\.f\.outputs\.[a-z_]+' "$(CI_WORKFLOW)" | sed 's/.*\.//' | sort -u); \
	for name in $$mapped; do \
	  printf '%s\n' "$$printed" | grep -qxF "$$name" || \
	    { echo "[check-ci-classify] $(CI_WORKFLOW) maps the output $$name, which the command does not print"; exit 1; }; \
	done; \
	for name in $$(grep -oE 'needs\.changes\.outputs\.[a-z_]+' "$(CI_WORKFLOW)" | sed 's/.*\.//' | sort -u); do \
	  printf '%s\n' "$$mapped" | grep -qxF "$$name" || \
	    { echo "[check-ci-classify] a job in $(CI_WORKFLOW) reads the output $$name, which the changes job does not map"; exit 1; }; \
	done; \
	echo "[check-ci-classify] $$n printed outputs match; $(CI_WORKFLOW) reads only what is printed"

# The role rules against the crate graph cargo reports: a crate that a crate
# of another role links must select that role's tests too. Needs cargo, so it
# runs where the Rust tests do.
check-ci-crates:
	@(cd tools && cargo metadata --format-version 1 --locked --no-deps) | \
	  python3 "$(CI_CLASSIFY)" --check-crates

.PHONY: check-ci-classify check-ci-crates

# Tooling coverage (nightly). Each runs its tool test suite under coverage
# instrumentation and emits a human-readable summary plus a machine report,
# so the nightly leg both gates (tests still fail the job) and measures. The
# PR gate keeps the lighter test-py/test-rust. exit 5 = pytest "no tests".
#
# Floors gate only when SCAN_GATE=1 (the nightly's policy switch, same as the
# security scanners); local runs measure without failing. Set from observed
# actuals (rust 56.4 / py 33.4, nightly 2026-07-03) with churn margin --
# ratchet up, never down.
COVERAGE_RUST_MIN_LINE ?= 50
COVERAGE_PY_MIN_LINE   ?= 30

coverage-py:
	$(call log,coverage,Measuring Python tools coverage)
	@cd "$(PY_TOOLS_DIR)" && uv sync --frozen --no-editable --all-packages && \
	  (uv run --no-sync pytest --cov=apex_ops --cov=apex_analysis --cov-report=term-missing \
	    --cov-report=xml:coverage-py.xml \
	    $(if $(filter 1,$(SCAN_GATE)),--cov-fail-under=$(COVERAGE_PY_MIN_LINE),) \
	    || test $$? -eq 5)

coverage-rust:
	$(call log,coverage,Measuring Rust tools coverage)
	@cd tools && cargo llvm-cov --workspace --no-report && \
	  cargo llvm-cov report --lcov --output-path coverage-rust.lcov && \
	  cargo llvm-cov report \
	    $(if $(filter 1,$(SCAN_GATE)),--fail-under-lines $(COVERAGE_RUST_MIN_LINE),)

# ------------------------------------------------------------------------------
# Demo smoke tests
# ------------------------------------------------------------------------------
# Run app smoke scripts (<root>/<app>/scripts/smoke.sh, demos/ or apps/) against the built
# binaries. The build system stays generic: it knows only the convention and
# passes APEX_BIN_DIR; each script owns its app-specific run and verification.
#
# CI passes APP=<name> so the gate runs ONLY the smoke it intends -- never
# "every app that happens to ship a script" (a GPU/hardware demo's smoke must
# not be pulled into the CPU gate). With no APP, runs all discovered scripts as
# a local convenience only. Reuses the debug build (no separate build).

APP_SMOKE_SCRIPTS := $(if $(APP),$(or $(firstword $(wildcard demos/$(APP)/scripts/smoke.sh apps/$(APP)/scripts/smoke.sh)),demos/$(APP)/scripts/smoke.sh),$(wildcard demos/*/scripts/smoke.sh apps/*/scripts/smoke.sh))

smoke: debug
	@for s in $(APP_SMOKE_SCRIPTS); do \
	  test -f "$$s" || { echo "smoke: no such script: $$s"; exit 1; }; \
	  $(call log,smoke,$$s); \
	  APEX_BIN_DIR="$(HOST_DEBUG_DIR)/bin" bash "$$s" || exit 1; \
	done

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: test testp testp-cpu testp-cuda test-py test-rust test-sh coverage-py coverage-rust smoke

endif  # TEST_MK_GUARD