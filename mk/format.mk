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
# with no fix mode run in the second pass only.
format:
	$(call log,format,Running formatters with auto-fix)
	@toolkeeper run --tier format --fix; toolkeeper run --tier format

# Check-only mode (no fixes), show diffs on failure
format-check:
	$(call log,format,Checking formatting (no fixes))
	@toolkeeper run --tier format

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: format format-check

endif  # FORMAT_MK_GUARD
