# ==============================================================================
# mk/format.mk - Code formatting and linting
#
# Runs the format tier of toolkeeper.toml: that file says which tools run, at
# which version and on which files. toolkeeper gives them the project's files
# as git lists them (tracked, and untracked ones git does not ignore), so
# build and cache directories are left out without a list here.
# ==============================================================================

ifndef FORMAT_MK_GUARD
FORMAT_MK_GUARD := 1

# ------------------------------------------------------------------------------
# Targets
# ------------------------------------------------------------------------------

# Auto-fix formatting issues, then report what a fix cannot repair: the tools
# with no fix mode run in the second pass only. Findings in the first pass
# are what it is there to fix, so the second pass says what is left and gives
# the target its status. A first pass that could not run (a tool that is
# missing, a manifest it cannot read, an interrupt) ends the target with its
# own status, and nothing is checked after it.
format:
	$(call log,format,Running formatters with auto-fix)
	@toolkeeper run --tier format --fix; fixed=$$?; \
	  [ "$$fixed" -le 1 ] || exit "$$fixed"; \
	  toolkeeper run --tier format

# Check-only mode (no fixes), show diffs on failure
format-check:
	$(call log,format,Checking formatting (no fixes))
	@toolkeeper run --tier format

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: format format-check

endif  # FORMAT_MK_GUARD
