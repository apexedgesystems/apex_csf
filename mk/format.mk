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
# Configuration
# ------------------------------------------------------------------------------

# Directories to read (override: make format PC_SCOPE="src tools")
PC_SCOPE ?= .

FORMAT_RUN := toolkeeper run --tier format $(addprefix --path ,$(PC_SCOPE))

# ------------------------------------------------------------------------------
# Targets
# ------------------------------------------------------------------------------

# Auto-fix formatting issues; the tools with no fix mode then check, so the
# target fails on what a fix cannot repair.
format:
	$(call log,format,Running formatters with auto-fix)
	@$(FORMAT_RUN) --fix

# Check-only mode (no fixes), show diffs on failure
format-check:
	$(call log,format,Checking formatting (no fixes))
	@$(FORMAT_RUN)

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: format format-check

endif  # FORMAT_MK_GUARD
