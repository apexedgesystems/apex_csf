/**
 * @file TaskWithdrawnReloadTargetPlugin.cpp
 * @brief A plugin library whose component stops offering the task the linked
 *        ReloadTarget registers once it has been told the bus is ready.
 */

#include "src/system/core/executive/posix/utst/plugins/ReloadTarget.hpp"

#include "src/system/core/infrastructure/system_component/posix/inc/PluginInterface.hpp"

APEX_PLUGIN_FACTORY(executive::test::TaskWithdrawnReloadTarget)
