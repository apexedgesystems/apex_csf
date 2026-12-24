#ifndef APEX_DEMOS_TEST_PLUGIN_HPP
#define APEX_DEMOS_TEST_PLUGIN_HPP
/**
 * @file TestPlugin.hpp
 * @brief Minimal component for hot-swap testing, shared by the demos that
 *        swap a library at run time.
 *
 * This component does nothing useful. It exists purely to verify
 * the RELOAD_LIBRARY (dlopen/dlclose) pipeline end-to-end:
 *   1. Load .so via dlopen
 *   2. Resolve factory symbols
 *   3. Create component instance
 *   4. Verify componentId matches old component
 *   5. Transfer identity (instanceIndex)
 *   6. loadTprm + init
 *   7. Re-wire scheduler tasks
 *   8. Update registry
 *
 * The version is the build's (APEX_TEST_PLUGIN_VERSION). A client tells
 * builds apart, and tells that the build's task is the one being scheduled,
 * through two observations:
 *   - The registered output block holds the version. It is written
 *     before the instance is registered and never after, so INSPECT,
 *     which copies registered bytes on the command thread, reads it
 *     without synchronization.
 *   - GET_STATS returns the version and the number of times the task
 *     has run since the instance was initialized. The count is an
 *     atomic the task increments and the command loads, so it is never
 *     reached through a copy of raw bytes.
 *
 * A build that defines APEX_TEST_PLUGIN_HOOK_US also has a readiness
 * hook, for exercising a reload whose replacement does work before it
 * is published. The hook computes for that many microseconds, then
 * posts one command to its own component over the internal bus. The
 * work stands in for whatever a real component's hook does for a
 * bounded time; the posted command is the kind of thing such a hook
 * exists to send. GET_HOOK_STATS reports the hook's runs, the length of
 * the last one, and how many of its commands were accepted by the bus
 * and how many were delivered. A build without the definition has no
 * hook and answers neither opcode.
 */

#include "src/system/core/infrastructure/system_component/posix/inc/SwModelBase.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/PluginInterface.hpp"
#if defined(APEX_TEST_PLUGIN_HOOK_US)
#include "src/system/core/infrastructure/system_component/posix/inc/IInternalBus.hpp"
#include "src/utilities/helpers/inc/Cpu.hpp"
#endif

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace test {

/* ----------------------------- TestPlugin ----------------------------- */

class TestPlugin final : public system_core::system_component::SwModelBase {
public:
  /* ----------------------------- Component Identity ----------------------------- */

  /// Use componentId 250 (0xFA) -- well outside system and demo ranges.
  static constexpr std::uint16_t COMPONENT_ID = 250;
  static constexpr const char* COMPONENT_NAME = "TestPlugin";

  [[nodiscard]] std::uint16_t componentId() const noexcept override { return COMPONENT_ID; }
  [[nodiscard]] const char* componentName() const noexcept override { return COMPONENT_NAME; }

  /* ----------------------------- Version ----------------------------- */

  /// Version number -- changes between v1 and v2 builds.
  static constexpr std::uint8_t VERSION = APEX_TEST_PLUGIN_VERSION;

  [[nodiscard]] std::uint8_t version() const noexcept { return VERSION; }

  /* ----------------------------- Output ----------------------------- */

  /// The registered output block. Never written once the instance exists.
  struct Output {
    std::uint32_t version{VERSION}; ///< The build this instance came from.
  };

  /* ----------------------------- Commands ----------------------------- */

  /// Returns a Stats block.
  static constexpr std::uint16_t GET_STATS = 0x0100;

  /// The GET_STATS reply.
  struct Stats {
    std::uint32_t version{VERSION}; ///< The build that answered.
    std::uint32_t tickCount{0};     ///< Task runs since this instance was initialized.
  };

#if defined(APEX_TEST_PLUGIN_HOOK_US)
  /// Returns a HookStats block.
  static constexpr std::uint16_t GET_HOOK_STATS = 0x0101;

  /// The command the readiness hook posts to its own component.
  static constexpr std::uint16_t HOOK_MARK = 0x0102;

  /// How long the readiness hook computes for, in microseconds.
  static constexpr std::uint32_t HOOK_US = APEX_TEST_PLUGIN_HOOK_US;

  /// The GET_HOOK_STATS reply.
  struct HookStats {
    std::uint32_t runs{0};      ///< Times the hook has run on this instance.
    std::uint32_t lastUs{0};    ///< Length of the last run, post included.
    std::uint32_t posted{0};    ///< HOOK_MARK commands the bus accepted.
    std::uint32_t delivered{0}; ///< HOOK_MARK commands this instance received.
  };
#endif

  /* ----------------------------- Task UIDs ----------------------------- */

  enum class TaskUid : std::uint8_t {
    TICK = 1 ///< Simple counter task.
  };

  /* ----------------------------- Construction ----------------------------- */

  TestPlugin() noexcept = default;
  ~TestPlugin() override = default;

  [[nodiscard]] const char* label() const noexcept override { return "TEST_PLUGIN"; }

protected:
  [[nodiscard]] std::uint8_t doInit() noexcept override {
    const bool OK = registerData(system_core::data::DataCategory::OUTPUT, "output", &output_,
                                 sizeof(output_)) &&
                    registerTask<TestPlugin, &TestPlugin::tick>(
                        static_cast<std::uint8_t>(TaskUid::TICK), this, "tick");
    return OK ? 0 : 1;
  }

public:
  /* ----------------------------- Task Methods ----------------------------- */

  std::uint8_t tick() noexcept {
    tickCount_.fetch_add(1U, std::memory_order_relaxed);
    return 0;
  }

  [[nodiscard]] std::uint32_t tickCount() const noexcept {
    return tickCount_.load(std::memory_order_relaxed);
  }

#if defined(APEX_TEST_PLUGIN_HOOK_US)
  /* ----------------------------- Readiness Hook ----------------------------- */

  /**
   * @brief Compute for HOOK_US microseconds, then post HOOK_MARK to this
   *        component.
   *
   * The loop ends on the monotonic clock, so the hook lasts at least
   * HOOK_US however fast the processor is. A hook with no bus, or one
   * whose post the bus refuses, counts the run and no post.
   *
   * @note NOT RT-safe: runs for HOOK_US by design.
   */
  void onBusReady() noexcept override {
    const std::uint64_t START_NS = apex::helpers::cpu::getMonotonicNs();
    const std::uint64_t END_NS = START_NS + static_cast<std::uint64_t>(HOOK_US) * 1000U;
    std::uint32_t work = hookWork_.load(std::memory_order_relaxed);
    while (apex::helpers::cpu::getMonotonicNs() < END_NS) {
      for (int i = 0; i < 64; ++i) {
        work = work * 1664525U + 1013904223U;
      }
    }
    hookWork_.store(work, std::memory_order_relaxed);

    auto* bus = internalBus();
    if (bus != nullptr && bus->postInternalCommand(fullUid(), fullUid(), HOOK_MARK, {})) {
      hookPosted_.fetch_add(1U, std::memory_order_relaxed);
    }
    const std::uint64_t LENGTH_NS = apex::helpers::cpu::getMonotonicNs() - START_NS;
    hookLastUs_.store(static_cast<std::uint32_t>(LENGTH_NS / 1000U), std::memory_order_relaxed);
    hookRuns_.fetch_add(1U, std::memory_order_relaxed);
  }
#endif

  /* ----------------------------- Command Handling ----------------------------- */

  /**
   * @brief Answer GET_STATS and, in a build with the readiness hook,
   *        GET_HOOK_STATS and HOOK_MARK; every other opcode goes to the
   *        base class.
   * @note Each count is a counter on its own: no other state is read
   *       with it, so relaxed ordering is enough on both sides.
   */
  [[nodiscard]] std::uint8_t handleCommand(std::uint16_t opcode,
                                           apex::compat::rospan<std::uint8_t> payload,
                                           std::vector<std::uint8_t>& response) noexcept override {
#if defined(APEX_TEST_PLUGIN_HOOK_US)
    if (opcode == HOOK_MARK) {
      hookDelivered_.fetch_add(1U, std::memory_order_relaxed);
      return static_cast<std::uint8_t>(system_core::system_component::CommandResult::SUCCESS);
    }
    if (opcode == GET_HOOK_STATS) {
      HookStats stats{};
      stats.runs = hookRuns_.load(std::memory_order_relaxed);
      stats.lastUs = hookLastUs_.load(std::memory_order_relaxed);
      stats.posted = hookPosted_.load(std::memory_order_relaxed);
      stats.delivered = hookDelivered_.load(std::memory_order_relaxed);
      response.resize(sizeof(stats));
      std::memcpy(response.data(), &stats, sizeof(stats));
      return static_cast<std::uint8_t>(system_core::system_component::CommandResult::SUCCESS);
    }
#endif
    if (opcode != GET_STATS) {
      return SwModelBase::handleCommand(opcode, payload, response);
    }
    Stats stats{};
    stats.tickCount = tickCount();
    response.resize(sizeof(stats));
    std::memcpy(response.data(), &stats, sizeof(stats));
    return static_cast<std::uint8_t>(system_core::system_component::CommandResult::SUCCESS);
  }

  /* ----------------------------- TPRM ----------------------------- */

  system_core::system_component::TprmIngest
  loadTprm(const std::filesystem::path& /*tprmDir*/) noexcept override {
    // No TPRM surface -- nothing to ingest.
    setConfigured(true);
    return system_core::system_component::TprmIngest::NONE;
  }

private:
  const Output output_{};
  std::atomic<std::uint32_t> tickCount_{0};
#if defined(APEX_TEST_PLUGIN_HOOK_US)
  std::atomic<std::uint32_t> hookWork_{1};
  std::atomic<std::uint32_t> hookRuns_{0};
  std::atomic<std::uint32_t> hookLastUs_{0};
  std::atomic<std::uint32_t> hookPosted_{0};
  std::atomic<std::uint32_t> hookDelivered_{0};
#endif
};

} // namespace test

#endif // APEX_DEMOS_TEST_PLUGIN_HPP
