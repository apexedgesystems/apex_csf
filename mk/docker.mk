# ==============================================================================
# mk/docker.mk - Container builds and management
#
# Wrapper around docker compose for building development shells, builder images,
# and extracting release artifacts.
#
# Consolidated layout:
#   base.Dockerfile        - Shared tools, compilers, user setup
#   dev/<target>.Dockerfile - Dev shell (includes toolchain directly)
#   builder.Dockerfile     - Unified parameterized builder
#   final.Dockerfile       - Artifact packager
# ==============================================================================

ifndef DOCKER_MK_GUARD
DOCKER_MK_GUARD := 1

# ------------------------------------------------------------------------------
# Configuration
# ------------------------------------------------------------------------------

# Enable BuildKit for cache mounts and improved layer caching
export DOCKER_BUILDKIT := 1
export COMPOSE_DOCKER_CLI_BUILD := 1

# Export host identity for docker compose.
# UID/GID are bash readonly builtins, so we use HOST_UID/HOST_GID to avoid collision.
# The lint image has no account for the caller's user ID: id prints the
# number there, and its message about the missing name is dropped.
export USER     := $(shell id -un 2>/dev/null)
export HOST_UID := $(shell id -u)
export HOST_GID := $(shell id -g)
# Host's running kernel -- the dev image installs the matching linux-tools so
# `perf` works (perf must match the running kernel; linux-tools-generic drifts).
export HOST_KERNEL := $(shell uname -r)

# Artifact output directory
DOCKER_OUT_DIR := output

# ------------------------------------------------------------------------------
# Platform-consumer generation (mk/platforms.mk -> compose/ci-cache/image graph)
# ------------------------------------------------------------------------------
# The registry is the single source of truth; the mechanical per-platform
# sections of docker-compose.yml, docker-compose.ci-cache.yml, and the
# docker-images GRAPH are generated between markers. regen after editing the
# registry; check-platforms (CI lint) fails on drift.

regen-platforms:
	@python3 tools/build/py/bin/gen-platform-consumers.py

check-platforms:
	@python3 tools/build/py/bin/gen-platform-consumers.py --check

.PHONY: regen-platforms check-platforms

# Project version (extracted from CMakeLists.txt for tarball naming).
# Override at the command line: make artifacts VERSION=1.2.3
VERSION ?= $(shell sed -n 's/.*VERSION \([0-9]*\.[0-9]*\.[0-9]*\).*/\1/p' CMakeLists.txt | head -1)

# Registry for dev image caching (ghcr.io/<owner>/<repo>).
# Set in CI via environment; not required for local builds.
REGISTRY ?=

# ------------------------------------------------------------------------------
# Dev Image Registry (single source of truth)
# ------------------------------------------------------------------------------
# Every dev shell service. The image name is apex.dev.<suffix> (suffix is 'cpu'
# for the base 'dev' service, else the text after 'dev-'). The base image each
# one builds FROM differs:
#   dev, dev-cuda  -> base
#   dev-jetson     -> dev-cuda  (aarch64 + CUDA cross)
#   all others     -> dev       (CPU)
#
# Platform-derived lists -- all sourced from mk/platforms.mk (single source of
# truth). DEV_SERVICES drives docker-devs + per-service build/shell + push/pull;
# BUILDER_TARGETS drives docker-builders, the per-target build rules, the
# release.yml matrix (print-builder-targets), artifact-<t>, and
# check-release-paths. ARTIFACT_NAME/_DIR feed apex-csf-<VERSION>-<name>.tar.gz
# and the docker cp source dir (= the preset binaryDir). Add a platform in
# mk/platforms.mk, not here.
DEV_SERVICES    := $(foreach p,$(PLATFORMS),$(P_$(p)_SERVICE))
BUILDER_TARGETS := $(PLAT_BUILDERS)
$(foreach t,$(BUILDER_TARGETS),$(eval ARTIFACT_NAME_$(t) := $(P_$(t)_ARTIFACT)))
$(foreach t,$(BUILDER_TARGETS),$(eval ARTIFACT_DIR_$(t)  := $(P_$(t)_PRESET)))

# Base-image hierarchy from mk/platforms.mk (P_<p>_BASE): build a service ->
# base-keyword (base|cpu|cuda) lookup, then map the keyword to its docker target.
$(foreach p,$(PLATFORMS),$(eval _DEVBASE_$(P_$(p)_SERVICE) := $(P_$(p)_BASE)))
# _dev_base: the docker target for a dev service's base image.
_dev_base = $(patsubst base,docker-base,$(patsubst cuda,docker-dev-cuda,$(patsubst cpu,docker-dev,$(_DEVBASE_$(1)))))

# _dev_image: image name for a dev service (apex.dev.cpu for 'dev', else apex.dev.<x>)
_dev_image = apex.dev.$(if $(filter dev,$(1)),cpu,$(patsubst dev-%,%,$(1)))

# ------------------------------------------------------------------------------
# Internal Helpers
# ------------------------------------------------------------------------------

# _docker_build: Build a docker compose service
# Usage: $(call _docker_build,service)
define _docker_build
	$(call log,docker,Building $(1))
	@docker compose build $(1)
endef

# _docker_shell: Run an interactive shell in a docker compose service
# Usage: $(call _docker_shell,service)
define _docker_shell
	@docker compose run --rm $(1)
endef

# ------------------------------------------------------------------------------
# Target Templates
# ------------------------------------------------------------------------------

# _dev_target: Generate docker-<service> build target
# $(1) = compose service name, $(2) = prerequisite target
define _dev_target
.PHONY: docker-$(1)
docker-$(1): $(2)
	$$(call _docker_build,$(1))
endef

# _shell_target: Generate shell-<service> interactive target
# $(1) = compose service name
define _shell_target
.PHONY: shell-$(1)
shell-$(1): docker-$(1)
	$$(call _docker_shell,$(1))
endef

# _builder_target: Generate docker-builder-<name> build target.
# $(1) = builder suffix
#
# Builders compile the apex source against a dev image (e.g. apex.builder.cpu
# uses apex.dev.cpu as its FROM). The dev image is treated as an external
# input: builder targets do NOT carry docker-<dev> as a prerequisite. Callers
# must ensure the required dev image is in the local docker daemon, either by:
#
#   - running `make docker-devs` first, or
#   - pulling from the registry before invoking make (CI flow).
#
# This avoids the wasteful dev-image rebuild that would otherwise happen on
# every `make artifacts` invocation in CI, where the dev images are already
# pulled from ghcr.io. A first-time local build should use `make docker-all`,
# which orders the dev/builder builds correctly.
define _builder_target
.PHONY: docker-builder-$(1)
docker-builder-$(1):
	$$(call _docker_build,builder-$(1))
endef

# ------------------------------------------------------------------------------
# Aggregate Targets
# ------------------------------------------------------------------------------

# Top-down build for local developers starting from scratch. Each phase is
# invoked recursively so the stages serialize even under parallel make:
# builders do not carry transitive dev-image prerequisites (see
# _builder_target), so the explicit ordering belongs here.
docker-all:
	@$(MAKE) docker-base
	@$(MAKE) docker-devs
	@$(MAKE) docker-builders
	@$(MAKE) docker-final
	$(call log,docker,All images built)

docker-devs: $(foreach s,$(DEV_SERVICES),docker-$(s))
	$(call log,docker,All dev images built)

docker-builders: $(patsubst %,docker-builder-%,$(BUILDER_TARGETS))
	$(call log,docker,All builder images built)

# ------------------------------------------------------------------------------
# Base Image
# ------------------------------------------------------------------------------

docker-base:
	$(call _docker_build,base)

# ------------------------------------------------------------------------------
# Development Shell Images (generated from templates)
# ------------------------------------------------------------------------------
# Dependency structure (see _dev_base):
#   base -> dev, dev-cuda
#   dev-cuda -> dev-jetson
#   dev (CPU) -> all other dev images

$(foreach s,$(DEV_SERVICES),\
  $(eval $(call _dev_target,$(s),$(call _dev_base,$(s)))))

# ------------------------------------------------------------------------------
# Builder Images (generated from templates)
# ------------------------------------------------------------------------------

$(foreach b,$(BUILDER_TARGETS),\
  $(eval $(call _builder_target,$(b))))

# ------------------------------------------------------------------------------
# Interactive Shells (generated from templates)
# ------------------------------------------------------------------------------

$(foreach s,$(DEV_SERVICES),$(eval $(call _shell_target,$(s))))

# ------------------------------------------------------------------------------
# Final Packager
# ------------------------------------------------------------------------------

# final COPYs from all 10 builder images. Like the builders treat their dev
# image as an external input, final treats the builder images as external (no
# docker-builders prerequisite), so CI can build the builders on separate
# runners (release.yml) and have a downstream job assemble final from the pulled
# images without rebuilding them. Local first-time builds use `make docker-all`
# (or run `make docker-builders` first), which orders the stages explicitly.
docker-final:
	$(call log,docker,Building final image (VERSION=$(VERSION)))
	@docker compose build --build-arg VERSION=$(VERSION) final

# ------------------------------------------------------------------------------
# Artifact Extraction
# ------------------------------------------------------------------------------

# ------------------------------------------------------------------------------
# Per-target artifact extraction (no final image required)
# ------------------------------------------------------------------------------
# artifact-<t> pulls one platform's tarball straight out of apex.builder.<t>,
# producing the same name and layout as the final-image path below. CI release
# builders use this so every tree is tarred on the runner that built it,
# keeping the fan-in from collecting all ten build trees on one disk -- a full
# per-platform tree is large enough that ten at once exhausts a runner.
# `make artifacts` (final image + extraction) remains the local all-at-once
# path.

define _artifact_target
.PHONY: artifact-$(1)
artifact-$(1):
	$$(call log,docker,Extracting $(1) artifact (VERSION=$$(VERSION)))
	@mkdir -p $$(DOCKER_OUT_DIR)/.stage-$(1)
	@CID=$$$$(docker create apex.builder.$(1) noop) && \
	  docker cp "$$$$CID:/home/$$(USER)/workspace/build/$$(ARTIFACT_DIR_$(1))" \
	    "$$(DOCKER_OUT_DIR)/.stage-$(1)/$(1)" && \
	  docker rm "$$$$CID" >/dev/null
	@find "$$(DOCKER_OUT_DIR)/.stage-$(1)/$(1)" -type f \( -path '*/bin/*' -o -path '*/firmware/*' \) -print -quit | grep -q . \
	  || { printf '$$(TERM_RED)[artifact-$(1)]$$(TERM_RESET) no runnable files under bin/ or firmware/ in build/$$(ARTIFACT_DIR_$(1)) (trim whitelist or build output broken)\n' >&2; \
	       rm -rf "$$(DOCKER_OUT_DIR)/.stage-$(1)"; exit 1; }
	@tar -czf "$$(DOCKER_OUT_DIR)/apex-csf-$$(VERSION)-$$(ARTIFACT_NAME_$(1)).tar.gz" \
	    -C "$$(DOCKER_OUT_DIR)/.stage-$(1)" "./$(1)"
	@rm -rf "$$(DOCKER_OUT_DIR)/.stage-$(1)"
	$$(call log_ok,docker,apex-csf-$$(VERSION)-$$(ARTIFACT_NAME_$(1)).tar.gz)
endef

$(foreach t,$(BUILDER_TARGETS),$(eval $(call _artifact_target,$(t))))

# CLI tools + the Python wheels ride the cpu builder. This is the ONLY tools
# packaging path (the final image carries platform tarballs only); staging is
# a docker cp, and validation + tar + rename live in the shared script so no
# second implementation can drift.
.PHONY: artifact-tools
artifact-tools:
	$(call log,docker,Extracting tools artifact (VERSION=$(VERSION)))
	@mkdir -p $(DOCKER_OUT_DIR)/.stage-tools
	@CID=$$(docker create apex.builder.cpu noop) && \
	  docker cp "$$CID:/home/$(USER)/workspace/build/$(ARTIFACT_DIR_cpu)/bin/tools" \
	    "$(DOCKER_OUT_DIR)/.stage-tools/tools-bin" && \
	  docker cp "$$CID:/home/$(USER)/workspace/build/$(ARTIFACT_DIR_cpu)/tools-wheels" \
	    "$(DOCKER_OUT_DIR)/.stage-tools/tools-wheels" && \
	  docker rm "$$CID" >/dev/null
	@bash tools/build/sh/package-tools.sh \
	  "$(DOCKER_OUT_DIR)/.stage-tools/tools-bin" \
	  "$(DOCKER_OUT_DIR)/.stage-tools/tools-wheels" \
	  "$(DOCKER_OUT_DIR)" "$(VERSION)"
	@rm -rf "$(DOCKER_OUT_DIR)/.stage-tools"
	$(call log_ok,docker,apex-tools-$(VERSION)-x86_64-linux.tar.gz + wheels)

# Tools ride artifact-tools (the single packaging path), not the final image.
artifacts: docker-final artifact-tools
	$(call log,docker,Extracting artifacts to $(DOCKER_OUT_DIR)/ (VERSION=$(VERSION)))
	@mkdir -p $(DOCKER_OUT_DIR)
	@CID=$$(docker create apex.final) && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-x86_64-linux.tar.gz      $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-x86_64-linux-cuda.tar.gz $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-aarch64-jetson.tar.gz    $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-aarch64-rpi.tar.gz       $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-riscv64-linux.tar.gz     $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-stm32.tar.gz             $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-arduino.tar.gz           $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-pico.tar.gz              $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-esp32.tar.gz             $(DOCKER_OUT_DIR)/ && \
	  docker cp $$CID:/output/apex-csf-$(VERSION)-c2000.tar.gz             $(DOCKER_OUT_DIR)/ && \
	  docker rm $$CID
	$(call log,docker,Artifacts ready: $(DOCKER_OUT_DIR)/)

# ------------------------------------------------------------------------------
# Registry Push / Pull (dev images only -- builders are never cached)
# ------------------------------------------------------------------------------

_DEV_IMAGES := apex.base $(foreach s,$(DEV_SERVICES),$(call _dev_image,$(s)))

# Lean tiers published to ghcr alongside the dev images: the build tiers (the
# CI gate and the builders compile in them) and the lint tier (the CI lint job
# runs in it). Tracked so ghcr-gc collects their untagged digests the same way
# it does the dev images'.
_LEAN_TIER_IMAGES := apex.build-base apex.cuda-build apex.build.jetson apex.lint

docker-push-devs: docker-devs
	@test -n "$(REGISTRY)" || \
	  { printf '$(TERM_RED)[docker]$(TERM_RESET) REGISTRY is not set. Use: make docker-push-devs REGISTRY=ghcr.io/owner/repo\n'; exit 1; }
	$(call log,docker,Pushing dev images to $(REGISTRY))
	@for img in $(_DEV_IMAGES); do \
	  docker tag $$img $(REGISTRY)/$$img:latest && \
	  docker push $(REGISTRY)/$$img:latest || exit 1; \
	done
	$(call log_ok,docker,Dev images pushed to $(REGISTRY))

docker-pull-devs:
	@test -n "$(REGISTRY)" || \
	  { printf '$(TERM_RED)[docker]$(TERM_RESET) REGISTRY is not set. Use: make docker-pull-devs REGISTRY=ghcr.io/owner/repo\n'; exit 1; }
	$(call log,docker,Pulling dev images from $(REGISTRY))
	@for img in $(_DEV_IMAGES); do \
	  docker pull $(REGISTRY)/$$img:latest && \
	    docker tag $(REGISTRY)/$$img:latest $$img:latest || true; \
	done
	$(call log_ok,docker,Dev images pulled from $(REGISTRY))

# ------------------------------------------------------------------------------
# Cleanup
# ------------------------------------------------------------------------------

docker-clean:
	$(call log,docker,Cleaning dangling images and stopped containers)
	@docker image prune -f
	@docker container prune -f
	@docker network prune -f

docker-clean-deep:
	$(call log,docker,Deep cleanup including unused images and volumes)
	@docker system prune -af --volumes

docker-prune:
	$(call log,docker,Removing apex project images)
	@docker images --format '{{.Repository}}:{{.Tag}}' | grep '^apex\.' | xargs -r docker rmi -f 2>/dev/null || true
	@docker image prune -f

docker-disk-usage:
	@echo "Docker System Disk Usage:"
	@docker system df
	@echo ""
	@echo "Apex Image Sizes:"
	@docker images --format "  {{.Repository}}:{{.Tag}} => {{.Size}}" | grep apex | sort

# ------------------------------------------------------------------------------
# Validation
# ------------------------------------------------------------------------------

docker-lint:
	$(call log,docker,Running hadolint on all Dockerfiles)
	@toolkeeper run --tool hadolint --no-skip

docker-validate: docker-lint
	$(call log,docker,Validating docker compose configuration)
	@docker compose config --quiet

# ------------------------------------------------------------------------------
# Release path drift guard
# ------------------------------------------------------------------------------
# Each platform's build tree lives at build/<preset-dir>, and two surfaces name
# those dirs: the release pipe extracts via ARTIFACT_DIR_<t> (make artifact-<t>),
# and final.Dockerfile COPYs the same dirs for the local `make artifacts` path.
# Both must track CMakePresets.json, and every BUILDER_TARGETS entry must map to
# a real preset dir and be collected by final.Dockerfile. A preset rename that
# misses any surface broke the release silently -- caught only by running it.
# The tools have a producer and a consumer of their own: the cpu builder runs
# `make release-tools`, which builds into the native release tree
# (HOST_RELEASE_DIR), and `make artifact-tools` packages build/ARTIFACT_DIR_cpu.
# Those two must name one tree, and the builder must run that target. The
# builder's command is read from `docker compose config`, the configuration
# Compose resolves and the build executes, so this check runs on the host.
# This static check fails fast on every one of these drift classes, in the gate,
# not on a release tag.
check-release-paths:
	@preset_dirs=$$(grep -oE 'build/[A-Za-z0-9._-]+' CMakePresets.json | sed 's#build/##' | sort -u); \
	final_dirs=$$(grep -E 'COPY --from' docker/final.Dockerfile | grep -oE 'build/[A-Za-z0-9._-]+' | sed 's#build/##' | sort -u); \
	missing=""; \
	for d in $$final_dirs; do printf '%s\n' "$$preset_dirs" | grep -qx "$$d" || missing="$$missing $$d"; done; \
	if [ -n "$$missing" ]; then \
	  printf '[check-release-paths] final.Dockerfile build dirs with no matching CMakePresets binaryDir:%s\n' "$$missing" >&2; \
	  printf 'Known preset dirs:\n%s\n' "$$preset_dirs" >&2; \
	  exit 1; \
	fi; \
	bad_artifact=""; \
	for pair in $(foreach t,$(BUILDER_TARGETS),$(t)=$(ARTIFACT_DIR_$(t))); do \
	  t=$${pair%%=*}; d=$${pair#*=}; \
	  if [ -z "$$d" ]; then bad_artifact="$$bad_artifact $$t(unset)"; \
	  elif ! printf '%s\n' "$$preset_dirs" | grep -qx "$$d"; then bad_artifact="$$bad_artifact $$t($$d)"; fi; \
	done; \
	if [ -n "$$bad_artifact" ]; then \
	  printf '[check-release-paths] ARTIFACT_DIR_<t> with no matching CMakePresets binaryDir:%s\n' "$$bad_artifact" >&2; \
	  printf 'Known preset dirs:\n%s\n' "$$preset_dirs" >&2; \
	  exit 1; \
	fi; \
	uncollected=""; \
	for t in $(BUILDER_TARGETS); do \
	  grep -q "COPY --from=apex.builder.$$t:" docker/final.Dockerfile || uncollected="$$uncollected $$t"; \
	done; \
	if [ -n "$$uncollected" ]; then \
	  printf '[check-release-paths] BUILDER_TARGETS with no COPY --from in final.Dockerfile:%s\n' "$$uncollected" >&2; \
	  exit 1; \
	fi; \
	if [ "$(HOST_RELEASE_DIR)" != "build/$(ARTIFACT_DIR_cpu)" ]; then \
	  printf '[check-release-paths] release-tools builds into %s but artifact-tools packages build/%s\n' \
	    "$(HOST_RELEASE_DIR)" "$(ARTIFACT_DIR_cpu)" >&2; \
	  exit 1; \
	fi; \
	if ! cpu_cfg=$$(docker compose config --format json builder-cpu 2>/dev/null); then \
	  printf '[check-release-paths] docker compose config builder-cpu failed; run it on the host to see why\n' >&2; \
	  exit 1; \
	fi; \
	cpu_cmd=$$(printf '%s' "$$cpu_cfg" | python3 -c 'import json,sys; print(json.load(sys.stdin)["services"]["builder-cpu"]["build"]["args"].get("BUILD_CMD", ""))'); \
	if ! printf '%s\n' "$$cpu_cmd" | grep -q 'make release-tools'; then \
	  printf '[check-release-paths] builder-cpu does not run make release-tools: %s\n' "$$cpu_cmd" >&2; \
	  exit 1; \
	fi; \
	printf '[check-release-paths] OK -- ARTIFACT_DIR + final.Dockerfile cover all builder targets with preset-valid paths; the tools producer and artifact-tools name one tree\n'

# Emit BUILDER_TARGETS as a JSON array for the release.yml builders matrix
# (same pattern as mk/checks.mk print-nightly-checks for the nightly matrix).
print-builder-targets:
	@printf '%s\n' '$(call _json_array,$(BUILDER_TARGETS))'

# Every ghcr package this repo publishes, one per line -- drives the nightly
# ghcr-gc job, so a new dev service or builder target is collected without a
# workflow edit.
print-ghcr-packages:
	@printf '%s\n' $(_DEV_IMAGES) $(_LEAN_TIER_IMAGES) $(patsubst %,apex.builder.%,$(BUILDER_TARGETS))

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: docker-all docker-devs docker-builders docker-base docker-final artifacts
.PHONY: docker-push-devs docker-pull-devs check-release-paths print-builder-targets
.PHONY: print-ghcr-packages
.PHONY: docker-clean docker-clean-deep docker-prune docker-disk-usage
.PHONY: docker-lint docker-validate

endif  # DOCKER_MK_GUARD
