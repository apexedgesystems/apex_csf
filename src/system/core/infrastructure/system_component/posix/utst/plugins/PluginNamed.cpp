/**
 * @file PluginNamed.cpp
 * @brief A complete plugin library whose component carries the name the
 *        build gives it, so that two builds of this file can be told apart
 *        once loaded.
 */

#include "src/system/core/infrastructure/system_component/posix/inc/PluginInterface.hpp"

#include <cstdint>

#if !defined(APEX_TEST_PLUGIN_COMPONENT_NAME)
#error "APEX_TEST_PLUGIN_COMPONENT_NAME names the component of this build"
#endif

namespace {

class NamedComponent final : public system_core::system_component::SystemComponentBase {
public:
  [[nodiscard]] std::uint16_t componentId() const noexcept override { return 997; }
  [[nodiscard]] const char* componentName() const noexcept override {
    return APEX_TEST_PLUGIN_COMPONENT_NAME;
  }
  [[nodiscard]] const char* label() const noexcept override { return "NAMED"; }

protected:
  [[nodiscard]] std::uint8_t doInit() noexcept override { return 0; }
};

} // namespace

APEX_PLUGIN_FACTORY(NamedComponent)
