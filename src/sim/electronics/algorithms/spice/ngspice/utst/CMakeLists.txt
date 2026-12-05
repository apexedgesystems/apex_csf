# ==============================================================================
# Unit Tests: sim_electronics_algorithms_spice_ngspice
# ==============================================================================

include(apex/All)

# ------------------------------------------------------------------------------
# Test Sources
# ------------------------------------------------------------------------------

set(UNIT_TEST_SOURCES NgspiceWrapper_uTest.cpp)

# ------------------------------------------------------------------------------
# Linked Library Version
# ------------------------------------------------------------------------------

# The version in the package file beside the selected libngspice, for the test
# of getVersion() to compare with what the library itself reports. CMake reads
# the file with its own pkg-config reader, which resolves the file's variables
# and needs no pkg-config program. Where the file or that reader is missing the
# test holds the form of the version only, and the configure log says so.
set(NGSPICE_TEST_DEFINITIONS "")
set(NGSPICE_PACKAGE_VERSION "")
if (NGSPICE_LIB AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.31)
  get_filename_component(NGSPICE_LIB_DIR "${NGSPICE_LIB}" DIRECTORY)
  set(NGSPICE_PACKAGE_FILE "${NGSPICE_LIB_DIR}/pkgconfig/ngspice.pc")
  if (EXISTS "${NGSPICE_PACKAGE_FILE}")
    cmake_pkg_config(EXTRACT "${NGSPICE_PACKAGE_FILE}" QUIET)
    set(NGSPICE_PACKAGE_VERSION "${CMAKE_PKG_CONFIG_VERSION}")
  endif ()
endif ()
if (NGSPICE_PACKAGE_VERSION)
  list(APPEND NGSPICE_TEST_DEFINITIONS
       "APEX_NGSPICE_PACKAGE_VERSION=\"${NGSPICE_PACKAGE_VERSION}\""
  )
  message(STATUS "libngspice package version: ${NGSPICE_PACKAGE_VERSION}")
elseif (NGSPICE_LIB)
  message(STATUS "libngspice package version: not available, getVersion() is compared with nothing")
endif ()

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
  DEFINITIONS
  ${NGSPICE_TEST_DEFINITIONS}
  LABELS
  sim
  electronics
  spice
)
