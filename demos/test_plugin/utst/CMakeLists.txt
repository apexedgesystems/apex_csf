# ==============================================================================
# Unit tests: the demos' hot-swap test plugin
# ==============================================================================

include(apex/All)

apex_add_gtest(
  TARGET
  TestDemoTestPlugin
  SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/TestPlugin_uTest.cpp"
  LINK
  system_core_system_component
  LABELS
  demos
  test_plugin
)

# The build with the readiness hook is a different definition of the same
# class, so its tests are an executable of their own.
apex_add_gtest(
  TARGET
  TestDemoTestPluginHook
  SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/TestPluginHook_uTest.cpp"
  LINK
  system_core_system_component
  LABELS
  demos
  test_plugin
)
