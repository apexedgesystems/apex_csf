# ==============================================================================
# Module: sim_electronics_algorithms_switchlevel
#
# Event-driven evaluation of a network of on/off transistors: every node is
# high or low, there is no matrix and no time step.
#
# Libraries:
#   sim_electronics_algorithms_switchlevel - header-only
# ==============================================================================

include(apex/All)
apex_module(sim_electronics_algorithms_switchlevel)

# ------------------------------------------------------------------------------
# Interface Library
# ------------------------------------------------------------------------------

apex_add_interface_library(NAME ${LIB_NAME} INC "${INC_DIR}")

# ------------------------------------------------------------------------------
# Opt-ins (coverage, doxygen, UPX)
# ------------------------------------------------------------------------------

apex_standard_optins(${LIB_NAME})

# ------------------------------------------------------------------------------
# Subdirectories
# ------------------------------------------------------------------------------

apex_add_test_subdirs()
