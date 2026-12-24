# ==============================================================================
# Unit Tests: utilities_compatibility
#
# Unit tests for compatibility shims (C++ polyfills).
#   ctest -L compatibility  # Run all compatibility tests
# ==============================================================================

include(apex/All)

# ------------------------------------------------------------------------------
# Sources (4 files)
# ------------------------------------------------------------------------------

set(UNIT_TEST_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/compat_endian_uTest.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/compat_byteswap_uTest.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/compat_span_uTest.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/compat_concurrency_uTest.cpp"
)

# ------------------------------------------------------------------------------
# Unit Tests
# ------------------------------------------------------------------------------

apex_add_gtest(
  TARGET
  TestUtilitiesCompatibility
  SOURCES
  ${UNIT_TEST_SOURCES}
  LINK
  utilities_compatibility
  LABELS
  utilities
  compatibility
)

# ------------------------------------------------------------------------------
# The concurrency shim at C++17
#
# Below C++20 waitEq() and the notify calls are the shim's own: a futex on a
# 32-bit word, a spin on any other width, and a spin on every width without the
# futex, where parkIfEq() is waitEq() too. The build's own standard compiles
# none of that, so the shim's cases run again as C++17, with the futex and
# without it.
# ------------------------------------------------------------------------------

foreach (_variant IN ITEMS Cpp17 Cpp17NoFutex)
  set(_defs "")
  if (_variant STREQUAL "Cpp17NoFutex")
    set(_defs DEFS COMPAT_DISABLE_FUTEX)
  endif ()
  apex_add_gtest(
    TARGET
    TestUtilitiesCompatibility${_variant}
    SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/compat_concurrency_uTest.cpp"
    LINK
    utilities_compatibility
    ${_defs}
    LABELS
    utilities
    compatibility
    TEST_SUFFIX
    .${_variant}
    NO_PCH
  )
  if (TARGET TestUtilitiesCompatibility${_variant})
    set_target_properties(
      TestUtilitiesCompatibility${_variant} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
    )
  endif ()
endforeach ()
