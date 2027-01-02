# ==============================================================================
# mk/tools.mk - Developer utilities and tool builds
#
# Static analysis, profiling, and CLI tool build targets.
# ==============================================================================

ifndef TOOLS_MK_GUARD
TOOLS_MK_GUARD := 1

# ------------------------------------------------------------------------------
# Configuration
# ------------------------------------------------------------------------------
# Note: Static analysis runs on native host builds. Cross-compiled and
# bare-metal targets are typically analyzed using the native toolchain.

# Uses BUILD_DIR and NUM_JOBS from common.mk

# The Python workspace root (uv) and the ops package the make targets run as files
PY_TOOLS_DIR := tools
OPS_PY := tools/ops/py/apex_ops/src/apex_ops

# ------------------------------------------------------------------------------
# Tool Build Targets
# ------------------------------------------------------------------------------

# _tool_build: Generate a tools-<role> target that builds via ninja
# $(1) = role (build/ops/analysis), $(2) = display name
# `ninja build.ninja` re-runs the CMake generate step when a CMakeLists
# changed, so the target query that follows sees targets added or renamed
# since the tree was last built instead of answering from a stale graph.
define _tool_build
.PHONY: tools-$(1)
tools-$(1): prep
	@test -f "$$(BUILD_DIR)/CMakeCache.txt" || cmake --preset $$(HOST_DEBUG_PRESET) $$(CMAKE_VERBOSE_FLAG)
	@cd "$$(BUILD_DIR)" && ninja build.ninja && \
	  if ninja -t query apex_csf_$(1)_tools >/dev/null 2>&1; then \
	  printf '[tools] Building $(2) tools\n'; ninja apex_csf_$(1)_tools; \
	else printf '[tools] No $(2) tools to build\n'; fi
endef

# The roles every tool is built and installed by (mirrors _APEX_TOOL_ROLES in
# tools/CMakeLists.txt). Executables land in bin/tools/<role>; the apex build
# itself depends on tools-build alone.
TOOL_ROLES := build ops analysis
# The roles a by-role target covers (test-rust, clippy): every role unless
# the caller narrows it, as in `make test-rust ROLES=ops`.
ROLES ?= $(TOOL_ROLES)
# Their crates, as cargo's -p arguments: a member is the directory under
# tools/<role>/rust/ of the crate's own name, so a new crate needs no entry.
ROLE_CRATES = $(foreach r,$(ROLES),$(patsubst tools/$(r)/rust/%/Cargo.toml,-p %,$(wildcard tools/$(r)/rust/*/Cargo.toml)))

$(foreach r,$(TOOL_ROLES),$(eval $(call _tool_build,$(r),$(r))))

# Build every tool (all roles)
tools: $(addprefix tools-,$(TOOL_ROLES))
	$(call log,tools,All tools built)

# ------------------------------------------------------------------------------
# Apex Data Database (Ops artifacts)
# ------------------------------------------------------------------------------

# Generate struct dictionaries from registered apex_data.toml manifests
# Requires: make tools-build (for apex_data_gen), cmake configure (for manifest list)
# Output: build/*/apex_data_db/*.json - struct dictionaries for operations systems
apex-data-db: tools-build
	$(call log,apex-data-db,Generating struct dictionaries)
	@mkdir -p "$(BUILD_DIR)/apex_data_db"
	@if [ ! -f "$(BUILD_DIR)/apex_data_manifests.txt" ]; then \
	  printf '[apex-data-db] No manifest list found - run cmake first\n'; \
	  exit 1; \
	fi
	@if [ ! -s "$(BUILD_DIR)/apex_data_manifests.txt" ]; then \
	  printf '[apex-data-db] No manifests registered\n'; \
	  exit 0; \
	fi
	@while IFS= read -r manifest; do \
	  [ -z "$$manifest" ] && continue; \
	  printf '[apex-data-db] Processing: %s\n' "$$manifest"; \
	  "$(BUILD_DIR)/bin/tools/build/apex_data_gen" \
	    --manifest "$$manifest" \
	    --output "$(BUILD_DIR)/apex_data_db/" \
	    --pretty || exit 1; \
	done < "$(BUILD_DIR)/apex_data_manifests.txt"
	$(call log,apex-data-db,Struct dictionaries generated to $(BUILD_DIR)/apex_data_db/)

# ------------------------------------------------------------------------------
# TPRM Templates (Ops artifacts)
# ------------------------------------------------------------------------------

# Generate TOML templates from struct dictionaries for TPRM authoring
# Requires: make apex-data-db (for JSON struct dictionaries) and the ops tools
# Output: build/*/tprm_templates/*.toml - editable templates for TPRM configuration
# Note: Uses Python for JSON parsing (available in container, jq is not)
tprm-templates: apex-data-db tools-ops
	$(call log,tprm-templates,Generating TOML templates from struct dictionaries)
	@mkdir -p "$(BUILD_DIR)/tprm_templates"
	@for json in "$(BUILD_DIR)/apex_data_db"/*.json; do \
	  [ -f "$$json" ] || continue; \
	  component=$$(basename "$$json" .json); \
	  structs=$$(python3 -c "import json,sys; d=json.load(open('$$json')); print(' '.join(k for k,v in d.get('structs',{}).items() if v.get('category')=='TUNABLE_PARAM'))"); \
	  for struct in $$structs; do \
	    [ -z "$$struct" ] && continue; \
	    outfile="$(BUILD_DIR)/tprm_templates/$${component}_$${struct}.toml"; \
	    printf '[tprm-templates] %s -> %s\n' "$$struct" "$$outfile"; \
	    "$(BUILD_DIR)/bin/tools/ops/tprm_template" \
	      --json "$$json" \
	      --struct "$$struct" \
	      --output "$$outfile"; \
	  done; \
	done
	$(call log,tprm-templates,TOML templates generated to $(BUILD_DIR)/tprm_templates/)

# ------------------------------------------------------------------------------
# Ops Command/Telemetry Deck
# ------------------------------------------------------------------------------

# Generate a consolidated cmd/tlm deck from struct dictionaries.
# Produces a single markdown document describing all commands, telemetry,
# tunable parameters, and state data across all registered components.
#
# Requires: make apex-data-db (for JSON struct dictionaries) and the ops tools
# Output: build/*/ops_deck.md
ops-deck: apex-data-db
	$(call log,ops-deck,Generating command/telemetry deck)
	@python3 $(OPS_PY)/deck_gen.py \
	  --db "$(BUILD_DIR)/apex_data_db" \
	  --output "$(BUILD_DIR)/ops_deck.md"

# ------------------------------------------------------------------------------
# Ops Artifacts (umbrella)
# ------------------------------------------------------------------------------

# Generate all Operations integration artifacts in a single command.
# Produces struct dictionaries, TPRM templates, and the cmd/tlm deck.
#
# Output:
#   build/*/apex_data_db/*.json       Struct dictionaries (field layouts)
#   build/*/tprm_templates/*.toml     Editable TPRM configuration templates
#   build/*/ops_deck.md                Consolidated command/telemetry deck
ops-artifacts: apex-data-db tprm-templates ops-deck
	$(call log,ops-artifacts,All Ops artifacts generated to $(BUILD_DIR)/)

# ------------------------------------------------------------------------------
# Ops SDK Package
# ------------------------------------------------------------------------------

# Bundles struct dictionaries, runtime metadata exports, and a quick-start
# README into a self-contained package for operations integrators.
#
# Usage:
#   make ops-sdk APP=ApexHilDemo
#
# Requires:
#   - make apex-data-db (struct dictionaries)
#   - A prior test run (for .apex_fs/db/ exports -- optional but recommended)
#
# Output:
#   build/*/ops_sdk/<APP>-ops-sdk.tar.gz
#     <APP>/structs/*.json          Struct dictionaries (type layouts)
#     <APP>/runtime/registry.rdat   Component/task/data metadata (if available)
#     <APP>/runtime/scheduler.sdat  Task schedule metadata (if available)
#     <APP>/README.md               Quick-start guide for operations integrators

ops-sdk: apex-data-db tprm-templates
	@test -n "$(APP)" || { printf '$(TERM_RED)[ops-sdk]$(TERM_RESET) APP not set. Usage: make ops-sdk APP=<name>\n'; exit 1; }
	$(call log,ops-sdk,Packaging Ops SDK for $(APP))
	@bash tools/ops/sh/bin/ops_sdk_package.sh \
	  --app "$(APP)" \
	  --build-dir "$(BUILD_DIR)"

# ------------------------------------------------------------------------------
# Zenith Target Config Generation
# ------------------------------------------------------------------------------

# Generate Zenith target configs from app_data.toml + struct dictionaries.
# Reads the per-app app_data.toml manifest and combines it with the JSON
# struct dictionaries to produce a ready-to-use target directory.
#
# Usage:
#   make zenith-target APP=ApexOpsDemo
#
# Requires:
#   - make apex-data-db (for JSON struct dictionaries)
#   - demos/<app>/app_data.toml or apps/<app>/app_data.toml (component manifest)
#
# Output:
#   build/*/zenith_targets/<APP>/
#     app_manifest.json   Component list + protocol config
#     commands.json       Opcode table for command panel
#     telemetry.json      Default telemetry plot layouts
#     structs/*.json      Struct dictionaries (copied)

zenith-target: apex-data-db
	@test -n "$(APP)" || { printf '$(TERM_RED)[zenith-target]$(TERM_RESET) APP not set. Usage: make zenith-target APP=<name>\n'; exit 1; }
	$(call log,zenith-target,Generating Zenith target configs for $(APP))
	@python3 $(OPS_PY)/target_gen.py \
	  --app "$(APP)" \
	  --apps-dir "demos:apps" \
	  --db "$(BUILD_DIR)/apex_data_db" \
	  --output "$(BUILD_DIR)/zenith_targets/$(APP)"

# Validate generated target config against a live Apex target.
# Connects via APROTO, queries GET_REGISTRY + GET_DATA_CATALOG, and
# diffs against the generated config. Warns on mismatches.
#
# Usage:
#   make zenith-validate APP=ApexOpsDemo HOST=192.168.1.119
#   make zenith-validate APP=ApexOpsDemo HOST=localhost PORT=9000

zenith-validate: zenith-target
	@test -n "$(HOST)" || { printf '$(TERM_RED)[zenith-validate]$(TERM_RESET) HOST not set. Usage: make zenith-validate APP=<name> HOST=<ip> [PORT=<port>]\n'; exit 1; }
	$(call log,zenith-validate,Validating $(APP) against $(HOST):$(or $(PORT),9000))
	@python3 $(OPS_PY)/target_validate.py \
	  --generated "$(BUILD_DIR)/zenith_targets/$(APP)" \
	  --host "$(HOST)" \
	  --port "$(or $(PORT),9000)"

# ------------------------------------------------------------------------------
# Static Analysis
# ------------------------------------------------------------------------------

STATIC_PRESET ?= hosted-x86_64-static
STATIC_DIR    := build/$(STATIC_PRESET)

# Static analysis with clang-tidy. The static preset disables precompiled
# headers, so the analyzer runs straight off compile_commands.json with no
# build step. .clang-tidy picks the checks and gates the clean set via
# WarningsAsErrors; modernize-avoid-c-arrays stays advisory, and --verbose
# keeps what the advisory checks print in the log of a run that passes.
# toolkeeper.toml names the files: first-party sources under src/ -- fetched
# dependencies are excluded. One stream, so the result ends the log. A compile
# database that holds none of those files fails the target (--no-skip): the
# gate has then analyzed nothing.
static: prep
	$(call _configure,$(STATIC_PRESET),$(STATIC_DIR))
	@command -v nvcc >/dev/null 2>&1 || printf '%s\n' \
	  '[static] note: no CUDA toolkit in this shell -- CUDA-gated TUs are absent' \
	  '[static] from the compile database. CI runs this lens in dev-cuda; use' \
	  '[static] `make compose-dev-cuda` + `make static` there for full coverage.'
	$(call log,static,Running clang-tidy)
	@toolkeeper run --tool clang-tidy --build-dir "$(STATIC_DIR)" --verbose --no-skip 2>&1

# include-what-you-use, invoked manually. It reads the compile database
# `make static` does: the tool cannot load a precompiled header. Advice: what
# it would change is printed, and the target passes.
lint-iwyu: prep
	$(call _configure,$(STATIC_PRESET),$(STATIC_DIR))
	$(call log,static,Running include-what-you-use)
	@toolkeeper run --tool include-what-you-use --build-dir "$(STATIC_DIR)" --no-skip 2>&1

# clippy: rust static analysis over the tools workspace, deny-all-warnings --
# the rust counterpart of clang-tidy's WarningsAsErrors gate. Deterministic:
# the clippy version is the toolchain's (tools/rust-toolchain.toml), so a
# finding is a code change, never rule drift. Runs on the PR rust job and
# nightly. ROLES narrows it to the crates of those roles (default: every role).
clippy:
	$(call log,clippy,Running clippy -- deny warnings ($(ROLES)))
	@toolkeeper run --tool clippy -- $(ROLE_CRATES)

# cppcheck: an independent static-analysis engine that catches different defects
# than clang-tidy (warning/style/performance/portability). Advisory for now --
# it reports but does not fail the build; take `on_finding = "report"` off its
# entry in toolkeeper.toml to gate. Real MISRA C++ conformance needs a
# dedicated tool and is tracked separately.
cppcheck: prep
	$(call log,cppcheck,Running cppcheck static analysis)
	@toolkeeper run --tool cppcheck --no-skip 2>&1

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: static lint-iwyu cppcheck clippy tools apex-data-db tprm-templates ops-deck ops-artifacts ops-sdk zenith-target zenith-validate

endif  # TOOLS_MK_GUARD
