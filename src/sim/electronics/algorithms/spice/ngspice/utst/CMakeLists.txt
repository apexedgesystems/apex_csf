# ==============================================================================
# Unit Tests: sim_electronics_algorithms_spice_ngspice
# ==============================================================================

include(apex/All)

# ------------------------------------------------------------------------------
# Test Sources
# ------------------------------------------------------------------------------

set(UNIT_TEST_SOURCES NgspiceWrapper_uTest.cpp)

# ------------------------------------------------------------------------------
# Test Target
# ------------------------------------------------------------------------------

# The test of getVersion() is given libngspice's package version where the
# library's build file found one, and holds the version's form where it did not.
set(NGSPICE_VERSION_DEFS "")
if (NOT "${NGSPICE_VERSION}" STREQUAL "")
  set(NGSPICE_VERSION_DEFS DEFS "APEX_NGSPICE_PACKAGE_VERSION=\"${NGSPICE_VERSION}\"")
endif ()

apex_add_gtest(
  TARGET
  sim_electronics_algorithms_spice_ngspice_uTest
  SOURCES
  ${UNIT_TEST_SOURCES}
  LINK
  sim_electronics_algorithms_spice_ngspice
  fmt::fmt
  ${NGSPICE_VERSION_DEFS}
  LABELS
  sim
  electronics
  spice
)
