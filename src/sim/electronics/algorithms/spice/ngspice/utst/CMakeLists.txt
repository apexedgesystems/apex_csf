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

apex_add_gtest(
  TARGET
  sim_electronics_algorithms_spice_ngspice_uTest
  SOURCES
  ${UNIT_TEST_SOURCES}
  LINK
  sim_electronics_algorithms_spice_ngspice
  fmt::fmt
  LABELS
  sim
  electronics
  spice
)

# ------------------------------------------------------------------------------
# Linked Library Version
# ------------------------------------------------------------------------------

# The version in libngspice's package file, where the library has one beside it,
# for the test of getVersion() to compare with what the library itself reports.
if (NGSPICE_LIB AND TARGET sim_electronics_algorithms_spice_ngspice_uTest)
  get_filename_component(NGSPICE_LIB_DIR "${NGSPICE_LIB}" DIRECTORY)
  set(NGSPICE_PACKAGE_FILE "${NGSPICE_LIB_DIR}/pkgconfig/ngspice.pc")
  if (EXISTS "${NGSPICE_PACKAGE_FILE}")
    file(STRINGS "${NGSPICE_PACKAGE_FILE}" NGSPICE_VERSION_LINE REGEX "^Version:")
    string(REGEX REPLACE "^Version:[ \t]*" "" NGSPICE_PACKAGE_VERSION "${NGSPICE_VERSION_LINE}")
    target_compile_definitions(
      sim_electronics_algorithms_spice_ngspice_uTest
      PRIVATE APEX_NGSPICE_PACKAGE_VERSION="${NGSPICE_PACKAGE_VERSION}"
    )
    message(STATUS "libngspice package version: ${NGSPICE_PACKAGE_VERSION}")
  endif ()
endif ()
