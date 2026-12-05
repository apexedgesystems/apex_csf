# ==============================================================================
# Module: sim_electronics_algorithms_spice_ngspice
#
# Wrapper for libngspice - industry-standard SPICE simulator for verification.
# Used to validate device models against golden reference implementations.
#
# Libraries:
#   sim_electronics_algorithms_spice_ngspice - ngspice wrapper
# ==============================================================================

include(apex/All)
apex_module(sim_electronics_algorithms_spice_ngspice)

# ------------------------------------------------------------------------------
# Sources
# ------------------------------------------------------------------------------

set(CPP_SOURCES "${SRC_DIR}/NgspiceWrapper.cpp")

# ------------------------------------------------------------------------------
# Dependencies
# ------------------------------------------------------------------------------

# libngspice is optional: without it the wrapper builds and reports the library
# as unavailable. Its version is the one in the package file installed beside
# it, which CMake's own pkg-config reader (3.31) resolves without a pkg-config
# program. The version stays empty where the file or that reader is missing.
find_library(NGSPICE_LIB ngspice)
set(NGSPICE_DEPS "")
set(NGSPICE_HAS 0)
set(NGSPICE_VERSION "")
if (NGSPICE_LIB)
  set(NGSPICE_DEPS ${NGSPICE_LIB})
  set(NGSPICE_HAS 1)
  cmake_path(GET NGSPICE_LIB PARENT_PATH NGSPICE_LIB_DIR)
  set(NGSPICE_PACKAGE_FILE "${NGSPICE_LIB_DIR}/pkgconfig/ngspice.pc")
  if (EXISTS "${NGSPICE_PACKAGE_FILE}" AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.31)
    cmake_pkg_config(EXTRACT "${NGSPICE_PACKAGE_FILE}" QUIET)
    set(NGSPICE_VERSION "${CMAKE_PKG_CONFIG_VERSION}")
  endif ()
endif ()
message(STATUS "${LIB_NAME}: libngspice '${NGSPICE_LIB}', version '${NGSPICE_VERSION}'")

# ------------------------------------------------------------------------------
# Library
# ------------------------------------------------------------------------------

apex_add_library(
  NAME
  ${LIB_NAME}
  TYPE
  SHARED
  INC
  "${INC_DIR}"
  SRC
  ${CPP_SOURCES}
  DEPS_PUBLIC
  sim_electronics_algorithms_mna
  utilities_compatibility
  ${NGSPICE_DEPS}
  DEFS_PUBLIC
  APEX_HAS_LIBNGSPICE=${NGSPICE_HAS}
)

# ------------------------------------------------------------------------------
# Opt-ins (coverage, doxygen, UPX)
# ------------------------------------------------------------------------------

apex_standard_optins(${LIB_NAME})

# ------------------------------------------------------------------------------
# Subdirectories
# ------------------------------------------------------------------------------

apex_add_test_subdirs()
