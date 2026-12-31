# ==============================================================================
# apex/Core.cmake - Foundation utilities for Apex CMake infrastructure
# ==============================================================================

include_guard(GLOBAL)

# ------------------------------------------------------------------------------
# apex_require(<VAR>...)
#
# Validate that all listed variables are defined and non-empty.
# Emits FATAL_ERROR with clear message if any are missing.
# ------------------------------------------------------------------------------
function (apex_require)
  foreach (_var IN LISTS ARGN)
    if (NOT DEFINED ${_var} OR "${${_var}}" STREQUAL "")
      message(FATAL_ERROR "apex_require: '${_var}' is required but not set")
    endif ()
  endforeach ()
endfunction ()

# ------------------------------------------------------------------------------
# apex_guard(<target>)
#
# Validate target exists. Emits FATAL_ERROR if not.
# ------------------------------------------------------------------------------
function (apex_guard _target)
  if (NOT TARGET "${_target}")
    message(FATAL_ERROR "apex_guard: target '${_target}' does not exist")
  endif ()
endfunction ()

# ------------------------------------------------------------------------------
# apex_module(<name>)
#
# Set standard module variables from naming convention:
#   LIB_NAME    = <name>
#   SRC_DIR     = ${CMAKE_CURRENT_SOURCE_DIR}/src
#   INC_DIR     = ${CMAKE_CURRENT_SOURCE_DIR}/inc
#   UTST_DIR    = ${CMAKE_CURRENT_SOURCE_DIR}/utst
#   PTST_DIR    = ${CMAKE_CURRENT_SOURCE_DIR}/ptst
#   DTST_DIR    = ${CMAKE_CURRENT_SOURCE_DIR}/dtst
#   README_FILE = ${CMAKE_CURRENT_SOURCE_DIR}/README.md
#
# Test directory conventions:
#   utst/ - Unit tests: one class/function in isolation, registered with CTest
#           and run by `make test`.
#   ptst/ - Performance/benchmark tests: measure throughput/latency, run
#           manually (bin/ptests/), never gated in CI.
#   dtst/ - Component-level tests: a whole component or its integration with
#           others, too coarse/slow for the unit gate, run manually (bin/dtests/).
#
# All directories are optional. CMakeLists should check EXISTS before adding.
# ------------------------------------------------------------------------------
function (apex_module _name)
  set(LIB_NAME
      "${_name}"
      PARENT_SCOPE
  )
  set(SRC_DIR
      "${CMAKE_CURRENT_SOURCE_DIR}/src"
      PARENT_SCOPE
  )
  set(INC_DIR
      "${CMAKE_CURRENT_SOURCE_DIR}/inc"
      PARENT_SCOPE
  )
  set(UTST_DIR
      "${CMAKE_CURRENT_SOURCE_DIR}/utst"
      PARENT_SCOPE
  )
  set(PTST_DIR
      "${CMAKE_CURRENT_SOURCE_DIR}/ptst"
      PARENT_SCOPE
  )
  set(DTST_DIR
      "${CMAKE_CURRENT_SOURCE_DIR}/dtst"
      PARENT_SCOPE
  )
  set(README_FILE
      "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
      PARENT_SCOPE
  )
endfunction ()

# ------------------------------------------------------------------------------
# apex_add_upx_copy(<target>)
#
# A UPX-packed copy of an executable beside it, as upx/<file>.upx, in Release
# and MinSizeRel builds; of a shared or module library too with
# UPX_COMPRESS_SHARED. Respects the ENABLE_UPX toggle. A file UPX does not pack
# is copied as it is, and the build says so.
# ------------------------------------------------------------------------------
function (apex_add_upx_copy _target)
  if (NOT ENABLE_UPX)
    return()
  endif ()

  get_target_property(_type ${_target} TYPE)
  if (_type STREQUAL "EXECUTABLE" OR (UPX_COMPRESS_SHARED AND _type MATCHES
                                                              "^(SHARED|MODULE)_LIBRARY$")
  )
    toolkeeper_upx(
      ${_target}
      OUTPUT
      "$<TARGET_FILE_DIR:${_target}>/upx/$<TARGET_FILE_NAME:${_target}>.upx"
      CONFIGURATIONS
      Release
      MinSizeRel
      ALLOW_UNPACKED
    )
  endif ()
endfunction ()

# ------------------------------------------------------------------------------
# apex_standard_optins(<target>)
#
# Apply standard opt-in features to a target:
#   - apex_add_doxygen (respects PROJECT_BUILD_DOCS)
#   - apex_add_upx_copy (respects ENABLE_UPX)
#   - clang-tidy on its CUDA sources (respects ENABLE_CLANG_TIDY): the
#     project's own headers, the findings alone, and the build goes on
#
# Safe to call on any target type. No-ops gracefully when features disabled
# or when target was skipped (e.g., due to bare-metal BAREMETAL guard).
# ------------------------------------------------------------------------------
function (apex_standard_optins _target)
  # Silently return if target doesn't exist (skipped by BAREMETAL guard)
  if (NOT TARGET "${_target}")
    return()
  endif ()

  # Doxygen documentation
  apex_add_doxygen(${_target})

  # UPX compression
  apex_add_upx_copy(${_target})

  # CUDA-specific: clang-tidy on .cu files
  if (ENABLE_CLANG_TIDY AND CMAKE_CUDA_COMPILER_LOADED)
    get_target_property(_cu_files ${_target} SOURCES)
    list(FILTER _cu_files INCLUDE REGEX "\\.cu$")
    if (_cu_files)
      toolkeeper_clang_tidy_cuda(
        ${_target}
        FILES
        ${_cu_files}
        ARGS
        --quiet
        "--header-filter=^${CMAKE_SOURCE_DIR}/(src|prod)/"
        --extra-arg=-Wno-everything
        REPORT
      )
    endif ()
  endif ()
endfunction ()

# ------------------------------------------------------------------------------
# apex_add_test_subdirs([<dir_kind>...])
#
# Add test subdirectories that exist. Each named kind maps to a path variable
# set by apex_module():
#   utst  -> ${UTST_DIR}    Unit tests (registered with CTest)
#   ptst  -> ${PTST_DIR}    Performance/benchmark tests (manual execution)
#   dtst  -> ${DTST_DIR}    Component-level tests (manual execution)
#
# Called with no arguments, it auto-discovers all standard kinds and adds
# whichever have a CMakeLists.txt -- the conventional usage, so a module gains
# or drops a test tier just by adding/removing the directory. Explicit kinds
# remain accepted for the rare case of opting a present directory out.
#
# Skipped on bare-metal builds (tests require host execution).
#
# Example:
#   apex_add_test_subdirs()           # auto-discover utst/ptst/dtst
#   apex_add_test_subdirs(utst)       # unit tests only, even if ptst exists
# ------------------------------------------------------------------------------
function (apex_add_test_subdirs)
  if (APEX_PLATFORM_BAREMETAL)
    return()
  endif ()

  set(_kinds ${ARGN})
  if (NOT _kinds)
    set(_kinds utst ptst dtst)
  endif ()

  foreach (_kind IN LISTS _kinds)
    if (_kind STREQUAL "utst")
      set(_dir "${UTST_DIR}")
    elseif (_kind STREQUAL "ptst")
      set(_dir "${PTST_DIR}")
    elseif (_kind STREQUAL "dtst")
      set(_dir "${DTST_DIR}")
    else ()
      message(WARNING "apex_add_test_subdirs: unknown kind '${_kind}'")
      continue()
    endif ()

    if (EXISTS "${_dir}/CMakeLists.txt")
      add_subdirectory("${_kind}")
    endif ()
  endforeach ()
endfunction ()
