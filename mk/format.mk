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

# Run include-what-you-use analysis (requires build dir, invoked manually)
lint-iwyu:
	$(call log,format,Running include-what-you-use)
	@command -v iwyu_tool.py >/dev/null 2>&1 || { echo "iwyu_tool.py not found, skipping"; exit 0; }; \
	  iwyu_tool.py -p "$(BUILD_DIR)" --max-threads=0 --quiet

# ------------------------------------------------------------------------------
# Phony Declarations
# ------------------------------------------------------------------------------

.PHONY: format format-check lint-iwyu

endif  # FORMAT_MK_GUARD
