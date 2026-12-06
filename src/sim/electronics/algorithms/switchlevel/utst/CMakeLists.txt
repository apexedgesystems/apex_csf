# ==============================================================================
# Unit Tests: sim_electronics_algorithms_switchlevel
#
# The switch network on small circuits whose levels follow from how ratioed
# logic works.
# ==============================================================================

include(apex/All)

# ------------------------------------------------------------------------------
# Sources
# ------------------------------------------------------------------------------

set(UNIT_TEST_SOURCES SwitchNetwork_uTest.cpp)

# ------------------------------------------------------------------------------
# Unit Tests
# ------------------------------------------------------------------------------

apex_add_gtest(
  TARGET
  TestSimElectronicsAlgorithmsSwitchlevel
  SOURCES
  ${UNIT_TEST_SOURCES}
  LINK
  sim_electronics_algorithms_switchlevel
  LABELS
  sim
  electronics
  algorithms
  switchlevel
)

# ------------------------------------------------------------------------------
# Allocation Tests
#
# A binary of its own: it replaces the global allocation functions to count.
# ------------------------------------------------------------------------------

apex_add_gtest(
  TARGET
  TestSimElectronicsAlgorithmsSwitchlevelAllocation
  SOURCES
  SwitchNetworkAllocation_uTest.cpp
  LINK
  sim_electronics_algorithms_switchlevel
  LABELS
  sim
  electronics
  algorithms
  switchlevel
)
