# ==============================================================================
# mk/toolkeeper.mk - check targets from toolkeeper.toml
#
# toolkeeper writes a make fragment with a target per tool and per tier in
# the manifest: check-<tool>, check-<tier>, check-all, check-fix and
# check-doctor. It is written to the build directory and made again when the
# manifest changes; a manifest toolkeeper refuses leaves no fragment behind. Without toolkeeper there is no fragment and no check-
# target; nothing else is affected.
#
#   make check-format
#   make check-clang-format ARGS="--verbose"
#   make check-doctor
# ==============================================================================

ifndef TOOLKEEPER_MK_GUARD
TOOLKEEPER_MK_GUARD := 1

# The executable (override: make check-format TOOLKEEPER=<path>)
TOOLKEEPER ?= toolkeeper

TOOLKEEPER_FRAGMENT := build/toolkeeper.mk

ifneq ($(shell command -v $(TOOLKEEPER) 2>/dev/null),)
$(TOOLKEEPER_FRAGMENT): toolkeeper.toml
	@mkdir -p $(dir $@)
	@$(TOOLKEEPER) make --manifest toolkeeper.toml > $@.tmp
	@mv $@.tmp $@

include $(TOOLKEEPER_FRAGMENT)
endif

endif  # TOOLKEEPER_MK_GUARD
