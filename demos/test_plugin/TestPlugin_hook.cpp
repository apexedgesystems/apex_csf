/**
 * @file TestPlugin_hook.cpp
 * @brief The test plugin with a readiness hook. The build gives the
 *        version and the hook's length.
 */

#if !defined(APEX_TEST_PLUGIN_VERSION) || !defined(APEX_TEST_PLUGIN_HOOK_US)
#error "TestPlugin_hook.cpp needs APEX_TEST_PLUGIN_VERSION and APEX_TEST_PLUGIN_HOOK_US"
#endif

#include "demos/test_plugin/TestPlugin.hpp"

APEX_PLUGIN_FACTORY(test::TestPlugin)
