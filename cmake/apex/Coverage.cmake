# ==============================================================================
# apex/Coverage.cmake - What is measured for code coverage
# ==============================================================================
#
# The instrumentation and the report are toolkeeper's (toolkeeper_coverage,
# toolkeeper_coverage_report), and mk/coverage.mk holds the figures to their
# floors. What is here is the project's: when a build measures, which targets
# are instrumented and which source files are not counted.

include_guard(GLOBAL)

option(ENABLE_COVERAGE "Enable code coverage instrumentation" OFF)

set(APEX_COVERAGE_OUTPUT_DIR
    "${CMAKE_BINARY_DIR}/coverage"
    CACHE PATH "Coverage report output directory"
)

set(APEX_COVERAGE_IGNORE_REGEX
    ".*/build/_deps/.*|.*_uTest.*|.*_dTest.*|.*_pTest.*|/usr/local/.*"
    CACHE STRING "Regex for files to ignore in coverage reports"
)

# ------------------------------------------------------------------------------
# apex_coverage_init()
#
# Call once after project(). Creates the interface library that carries the
# instrumentation. Coverage is measured on a native, unoptimized Clang build.
# ------------------------------------------------------------------------------
function (apex_coverage_init)
  if (NOT ENABLE_COVERAGE)
    return()
  endif ()
  if (CMAKE_CROSSCOMPILING
      OR NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang"
      OR NOT CMAKE_BUILD_TYPE STREQUAL "Debug"
  )
    message(WARNING "[Coverage] Disabled: it needs a native Debug build with Clang")
    set(ENABLE_COVERAGE
        OFF
        PARENT_SCOPE
    )
    return()
  endif ()
  # A build that asked for coverage and has no llvm-cov stops here.
  add_library(apex_coverage_flags INTERFACE)
  add_library(apex::coverage_flags ALIAS apex_coverage_flags)
  toolkeeper_coverage(apex_coverage_flags MCDC REQUIRED)
  install(TARGETS apex_coverage_flags EXPORT apexTargets)
  cmake_language(DEFER CALL _apex_coverage_finalize)
endfunction ()

# ------------------------------------------------------------------------------
# apex_coverage_register(<test_target> <library_target>)
#
# Called by apex_add_gtest for each library a test measures.
# ------------------------------------------------------------------------------
function (apex_coverage_register _test _lib)
  set_property(GLOBAL APPEND PROPERTY APEX_COVERAGE_TESTS ${_test})
  set_property(GLOBAL APPEND PROPERTY APEX_COVERAGE_LIBS ${_lib})
endfunction ()

# One report over every registered test and library, with a row for each
# library's directory.
function (_apex_coverage_finalize)
  get_property(_tests GLOBAL PROPERTY APEX_COVERAGE_TESTS)
  get_property(_libs GLOBAL PROPERTY APEX_COVERAGE_LIBS)
  if (NOT _tests)
    return()
  endif ()
  list(REMOVE_DUPLICATES _tests)
  list(REMOVE_DUPLICATES _libs)
  toolkeeper_coverage_report(
    coverage-report
    OBJECTS ${_tests} ${_libs}
    OUTPUT "${APEX_COVERAGE_OUTPUT_DIR}"
    IGNORE "${APEX_COVERAGE_IGNORE_REGEX}"
    GROUPS ${_libs}
    REQUIRED
  )
endfunction ()
