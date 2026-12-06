# ==============================================================================
# demos/test_plugin - The hot-swap test plugin the demos share
#
# One component, built with different version numbers:
#   - TestPlugin_v1.so (VERSION=1)
#   - TestPlugin_v2.so (VERSION=2)
# and with a readiness hook that works for a fixed time before the
# replacement is published:
#   - TestPlugin_hook1ms.so   (VERSION=3, 1 ms)
#   - TestPlugin_hook10ms.so  (VERSION=4, 10 ms)
#   - TestPlugin_hook300ms.so (VERSION=5, 300 ms)
#
# The ops and HIL demo executives link the component as their hot-swap
# target; their checkouts upload TestPlugin_v2.so and swap it in with
# RELOAD_LIBRARY. The hook builds are for measuring a reload under load
# and for stopping an executive while a hook runs. The libraries are not
# installed.
# ==============================================================================

include(apex/All)

foreach (_version 1 2)
  apex_add_test_plugin(
    TARGET TestPlugin_v${_version} SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/TestPlugin_v${_version}.cpp" LINK system_core_system_component
  )
endforeach ()

# name:version:microseconds
foreach (_hook "1ms:3:1000" "10ms:4:10000" "300ms:5:300000")
  string(REPLACE ":" ";" _fields "${_hook}")
  list(GET _fields 0 _name)
  list(GET _fields 1 _version)
  list(GET _fields 2 _microseconds)
  apex_add_test_plugin(
    TARGET TestPlugin_hook${_name} SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/TestPlugin_hook.cpp" LINK
    system_core_system_component
  )
  if (TARGET TestPlugin_hook${_name})
    target_compile_definitions(
      TestPlugin_hook${_name} PRIVATE APEX_TEST_PLUGIN_VERSION=${_version}
                                      APEX_TEST_PLUGIN_HOOK_US=${_microseconds}
    )
  endif ()
endforeach ()

# Unit tests of the plugin's header.
add_subdirectory(utst)
