# ==============================================================================
# Performance Tests: sim_electronics_algorithms_switchlevel
#
# What an event costs: a change carried down a chain of gates, and a bus
# joined to storage nodes.
# ==============================================================================

include(apex/All)

# ------------------------------------------------------------------------------
# Sources (1 file)
# ------------------------------------------------------------------------------

set(PERF_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/SwitchNetwork_pTest.cpp")

# ------------------------------------------------------------------------------
# Performance Tests
# ------------------------------------------------------------------------------

apex_add_ptest(
  TARGET SwitchNetwork_PTEST SOURCES ${PERF_TEST_SOURCES} LINK
  sim_electronics_algorithms_switchlevel
)
