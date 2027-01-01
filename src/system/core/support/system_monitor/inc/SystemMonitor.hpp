#ifndef APEX_SUPPORT_SYSTEM_MONITOR_HPP
#define APEX_SUPPORT_SYSTEM_MONITOR_HPP
/**
 * @file SystemMonitor.hpp
 * @brief Runtime system health monitor (SUPPORT component).
 *
 * Provides two phases of monitoring:
 *
 * 1. Init Snapshot (NOT RT-safe, runs once in doInit()):
 *    Captures static system properties: kernel version, RT config, CPU
 *    topology, memory limits, GPU info. Logged at startup.
 *
 * 2. Runtime Telemetry (scheduled task at configurable rate):
 *    A collector thread the monitor owns reads per-core CPU utilization,
 *    CPU temperature, RAM/swap usage, FD count, RT throttle count, and
 *    optionally GPU telemetry. The scheduled task reads no file: each pass
 *    takes the last finished reading with its age, compares it against the
 *    configurable warn/crit thresholds, posts it, and asks for the next.
 *    A reading is checked and posted only under the configuration it was
 *    asked for: after a parameter reload the packet says it has no reading
 *    until the first one taken under the new parameters.
 *
 * Domains (individually enabled via TPRM):
 *   - CPU: per-core load, temperature, RT throttle events
 *   - Memory: RAM utilization, swap usage, FD exhaustion
 *   - GPU: temperature, utilization, memory, throttle state (CUDA only)
 *
 * componentId = 200  (support component range)
 * fullUid = 0xC800   (single instance, instanceIndex=0)
 *
 * @note NOT RT-safe: doInit(), and the telemetry() task where it formats a
 *       log line (see its note).
 */

#include "src/system/core/support/system_monitor/inc/SystemMonitorConfig.hpp"
#include "src/system/core/support/system_monitor/.auto/SystemMonitorTunableParams_auto.hpp"
#include "src/system/core/support/system_monitor/inc/SystemMonitorSnapshot.hpp"
#include "src/system/core/components/registry/apex/inc/RegistryBase.hpp"
#include "src/system/core/support/system_monitor/inc/SystemMonitorTlm.hpp"

#include "src/system/core/infrastructure/system_component/posix/inc/SupportComponentBase.hpp"
#include "src/utilities/concurrency/inc/Semaphore.hpp"

#include <cstdint>

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <thread>

// Forward-declare seeker types to avoid header inclusion in this header.
// The .cpp includes the actual seeker headers.
namespace seeker {
namespace cpu {
struct CpuUtilizationSnapshot;
} // namespace cpu
} // namespace seeker

namespace system_core {
namespace support {

using system_core::system_component::Status;
using system_core::system_component::SupportComponentBase;

/* ----------------------------- SystemMonitor ----------------------------- */

/**
 * @class SystemMonitor
 * @brief Runtime system health monitor with threshold alerting.
 *
 * Scheduled task:
 *   - telemetry (configurable, default 1 Hz): take the collector thread's
 *     last reading, compare against thresholds, log warnings/errors, post
 *     the health packet and request the next reading.
 *
 * Usage:
 * @code
 *   SystemMonitor monitor;
 *   monitor.setConfig(config);    // Optional: override defaults
 *   executive.registerSupport(&monitor);
 *   // ... executive runs telemetry task at configured rate
 *
 *   // Query results:
 *   monitor.snapshot();           // Init-time system info
 *   monitor.warnCount();          // Total threshold warnings
 *   monitor.critCount();          // Total critical alerts
 * @endcode
 */
class SystemMonitor final : public SupportComponentBase {
public:
  /* ----------------------------- Component Identity ----------------------------- */

  static constexpr std::uint16_t COMPONENT_ID = 200;
  static constexpr const char* COMPONENT_NAME = "SystemMonitor";

  [[nodiscard]] std::uint16_t componentId() const noexcept override { return COMPONENT_ID; }
  [[nodiscard]] const char* componentName() const noexcept override { return COMPONENT_NAME; }

  /* ----------------------------- Task UIDs ----------------------------- */

  enum class TaskUid : std::uint8_t {
    TELEMETRY = 1 ///< Periodic system health check.
  };

  /// sampleAgeMs() and the packet's sampleAgeMs while there is no reading.
  static constexpr std::uint32_t SAMPLE_AGE_NONE = UINT32_MAX;

  /// lastCpuLoad() and the packet's coreLoad entry for a core that was not
  /// read: its index is past the host's cores, or the reading was the first
  /// since the CPU domain was enabled (at start-up or by a reload) and only
  /// set the baseline the next one is a delta from.
  static constexpr float CORE_LOAD_UNREAD = -1.0F;

  /* ----------------------------- Construction ----------------------------- */

  SystemMonitor() noexcept;
  ~SystemMonitor() override;

  /* ----------------------------- Configuration ----------------------------- */

  /**
   * @brief Set monitor configuration (thresholds, enabled domains).
   * @param config Configuration struct.
   * @note Must be called before init() if overriding defaults. After
   *       init() it is a configuration change like a loaded TPRM (see
   *       loadTprm()), to be made with the component locked.
   * @note NOT RT-safe.
   */
  void setConfig(const SystemMonitorConfig& config) noexcept {
    config_ = config;
    ++configGen_;
  }

  /**
   * @brief Get current configuration.
   * @return Reference to active config.
   * @note RT-safe.
   */
  [[nodiscard]] const SystemMonitorConfig& config() const noexcept { return config_; }

  /**
   * @brief Load tunable parameters from TPRM directory.
   * @param tprmDir Path to directory containing extracted TPRMs.
   * @return LOADED when the payload was taken, DEFAULTS when there is no
   *         file, REJECTED when the payload fails a check. Only LOADED
   *         changes the configuration; the other two leave it, and what is
   *         published under it, as they were.
   * @pre Must call setInstanceIndex() first to assign UID.
   * @note NOT RT-safe. At run time the caller holds the component lock, so
   *       no telemetry() pass runs during the call. The pass after a LOADED
   *       return withdraws the published values (sampleValid 0) and drops
   *       the reading asked for under the old parameters without checking
   *       it; the first reading asked for under the new ones is checked
   *       against them.
   */
  system_component::TprmIngest loadTprm(const std::filesystem::path& tprmDir) noexcept override;

  /**
   * @brief Layout hash staged payloads must carry for this component.
   *
   * Enforced at VERIFY_TPRM and the verify-gated RELOAD; the constant
   * comes from the spec-generated header.
   */
  [[nodiscard]] const std::uint32_t* expectedLayoutHash() const noexcept override {
    return &SYSTEM_MONITOR_TUNABLE_PARAMS_LAYOUT_HASH;
  }

  /* ----------------------------- Task Methods ----------------------------- */

  /**
   * @brief Periodic threshold check of the collector thread's last reading.
   *
   * The readings are taken on the collector thread, one for each request:
   *   CPU:    /proc/stat delta per core, thermal zone temp, RT throttle count.
   *   Memory: /proc/meminfo, the process's FD count.
   *   GPU:    NVML telemetry.
   *
   * A pass takes the reading its previous pass asked for, if the collector
   * has finished it: checks each enabled domain against its thresholds,
   * logs a warning or an error on a breach and increments the warn/crit
   * counters. It then posts the health packet, which carries whether a
   * reading exists and the time since the collector finished it, and asks
   * for the next reading. So the values of a pass were read before it, by
   * up to a task period while the collector keeps up, and the first pass
   * has none. A pass that finds its reading unfinished checks nothing,
   * counts itself late, posts the previous values with their greater age
   * and logs one warning for the run of such passes.
   *
   * The request carries the domains and cores of the configuration it was
   * made under. A reading is checked, counted and posted only while that
   * configuration is still in force; a pass that finds the configuration
   * changed posts a packet with no reading, and a reading asked for before
   * the change is dropped.
   *
   * @return 0 on success.
   * @note NOT RT-safe: the pass formats and logs a line, which allocates,
   *       on a threshold breach, on a reading that is late, every tenth
   *       reading (the summary) and on the first pass (the host
   *       requirements report). Without a line to log a pass opens no
   *       file and allocates nothing: it reads the clock, copies the
   *       reading, posts the packet and releases a semaphore, which is a
   *       futex wake, a system call, while the collector waits.
   */
  std::uint8_t telemetry() noexcept;

  [[nodiscard]] const char* label() const noexcept override { return "SYS_MON"; }

  /* ----------------------------- Accessors ----------------------------- */

  /// Init-time system snapshot.
  [[nodiscard]] const SystemMonitorSnapshot& snapshot() const noexcept { return snapshot_; }

  /// Total warning threshold breaches since init.
  [[nodiscard]] std::uint32_t warnCount() const noexcept { return warnCount_; }

  /// Total critical threshold breaches since init.
  [[nodiscard]] std::uint32_t critCount() const noexcept { return critCount_; }

  /// Readings the telemetry task has taken from the collector and checked.
  [[nodiscard]] std::uint32_t sampleCount() const noexcept { return sampleCount_; }

  /// Whether the latest values below come from a reading taken under the
  /// configuration in force (false until the first one, and again after a
  /// configuration change until the first reading under it).
  [[nodiscard]] bool sampleValid() const noexcept { return healthTlm_.sampleValid != 0; }

  /// Time from the collector finishing the reading the latest values come
  /// from to the last telemetry pass, in milliseconds (SAMPLE_AGE_NONE
  /// while sampleValid() is false). It grows while late passes repeat the
  /// values.
  [[nodiscard]] std::uint32_t sampleAgeMs() const noexcept { return healthTlm_.sampleAgeMs; }

  /// Telemetry passes that found the reading they had asked for unfinished.
  [[nodiscard]] std::uint32_t lateCount() const noexcept { return lateCount_; }

  /* ----------------------------- Latest Telemetry ----------------------------- */

  /// Latest per-core CPU load (percent, 0-100), by position in
  /// monitoredCores. CORE_LOAD_UNREAD for a core that was not read; 0 for a
  /// position past MAX_MONITORED_CORES.
  [[nodiscard]] float lastCpuLoad(std::size_t monitoredIdx) const noexcept;

  /// Latest CPU temperature (Celsius). -1 if unavailable.
  [[nodiscard]] std::int16_t lastCpuTempC() const noexcept { return lastCpuTempC_; }

  /// Latest RAM utilization (percent, 0-100). 0 while the memory domain has no reading.
  [[nodiscard]] float lastRamUsedPercent() const noexcept { return lastRamUsedPercent_; }

  /// Latest swap used (bytes). 0 while the memory domain has no reading.
  [[nodiscard]] std::uint64_t lastSwapUsedBytes() const noexcept { return lastSwapUsedBytes_; }

  /// Latest open FD count. 0 while the memory domain has no reading.
  [[nodiscard]] std::uint32_t lastFdCount() const noexcept { return lastFdCount_; }

  /// Latest GPU temperature (Celsius). -1 if unavailable.
  [[nodiscard]] std::int16_t lastGpuTempC() const noexcept { return lastGpuTempC_; }

  /// Latest GPU utilization (percent, 0-100). -1 if unavailable.
  [[nodiscard]] std::int8_t lastGpuUtilPercent() const noexcept { return lastGpuUtilPercent_; }

protected:
  /* ----------------------------- Lifecycle ----------------------------- */

  [[nodiscard]] std::uint8_t doInit() noexcept override;

public:
  /**
   * @brief Wire the registry for cross-component data reads.
   *
   * Optional: without it the host-requirements correlation is skipped.
   * The monitor reads only PUBLIC registered data discovered by the
   * conventional record name -- the same surface any user-built
   * support component gets; no publisher identities are known here.
   */
  void setRegistry(registry::RegistryBase* reg) noexcept { registry_ = reg; }

private:
  /**
   * @brief Correlate host posture against every published
   *        host-requirements record; logs one PASS/WARN section per
   *        publisher. Runs once, on the first telemetry pass (the
   *        registry is frozen by then). Publishers are discovered by
   *        the conventional record name -- the monitor knows no
   *        component identities.
   */
  void assessHostRequirements() noexcept;

private:
  /// White-box access for the unit tests, which wait for the collector to
  /// finish a reading before the pass that is to find it.
  friend struct SystemMonitorTestAccess;

  /* ----------------------------- Init Helpers ----------------------------- */

  void captureKernelSnapshot() noexcept;
  void captureCpuSnapshot() noexcept;
  void captureMemorySnapshot() noexcept;
  void captureGpuSnapshot() noexcept;
  void logSnapshot() noexcept;

  /* ----------------------------- Collection ----------------------------- */

  /// What the task asks the collector to read: the configuration as of the
  /// request, so the collector never looks at config_.
  struct Request {
    bool cpu{false};
    bool memory{false};
    bool gpu{false};
    std::int8_t gpuDevice{0};
    std::uint8_t coreCount{0}; ///< Entries of cores, at most MAX_MONITORED_CORES.
    std::array<std::uint16_t, MAX_MONITORED_CORES> cores{};
  };

  /// One reading of the requested domains.
  struct Sample {
    std::int64_t takenNs{0}; ///< CLOCK_MONOTONIC when the reading finished.
    std::array<float, MAX_MONITORED_CORES> coreLoad{}; ///< Percent, by monitored index.
    std::uint16_t coreRead{0};                         ///< Bit i set: coreLoad[i] was read.
    std::int32_t cpuTempMilliC{0};                     ///< TEMP_UNREAD_MILLI_C or below: not read.
    std::uint64_t rtThrottleCount{0};                  ///< Cumulative.
    float ramUsedPercent{0.0F};
    std::uint64_t swapUsedBytes{0};
    std::uint32_t fdCount{0};
    std::uint64_t fdLimit{0};
    std::int16_t gpuTempC{-1};
    float gpuUtilPercent{0.0F};
    float gpuMemUsedPercent{0.0F};
    bool gpuThrottling{false};
    bool gpuThermalThrottle{false};
    bool gpuPowerThrottle{false};
  };

  /// Who holds request_ and sample_: the task (IDLE, READY) or the collector (REQUESTED).
  enum class Collect : std::uint32_t { IDLE, REQUESTED, READY };

  void collectLoop() noexcept;
  void collectCpu(const Request& want, Sample& out) noexcept;
  static void collectMemory(Sample& out) noexcept;
  static void collectGpu(const Request& want, Sample& out) noexcept;

  /* ----------------------------- Telemetry Helpers ----------------------------- */

  /// Count and log a breach of crit, or else of warn. TEXT(limit) is the line.
  template <class Value, class Limit, class Text>
  void grade(Value value, Limit warn, Limit crit, const Text& text) noexcept;

  void checkCpu(const Request& asked, const Sample& in) noexcept;
  void checkMemory(const Sample& in) noexcept;
  void checkGpu(const Sample& in) noexcept;

  /// Withdraws the latest values: no reading, every value at its "not read".
  void withdrawValues() noexcept;

  /* ----------------------------- State ----------------------------- */

  SystemMonitorConfig config_;
  SystemMonitorTunableParams tunableParams_{};

  /// Counts the changes of config_. Written with it (setConfig(), a loaded
  /// TPRM), so under the component lock at run time; read by the task.
  std::uint32_t configGen_{0};
  std::uint32_t publishedGen_{0}; ///< configGen_ the latest values were taken under.
  std::uint32_t requestGen_{0};   ///< configGen_ the request that is out was made under.
  SystemMonitorSnapshot snapshot_;

  /// Counters.
  std::uint32_t warnCount_{0};
  std::uint32_t critCount_{0};
  std::uint32_t sampleCount_{0};
  std::uint32_t lateCount_{0};

  /// CPU utilization snapshot (previous reading for delta computation).
  /// Opaque storage to avoid seeker header in this header.
  /// Actual type: seeker::cpu::CpuUtilizationSnapshot (aligned, ~82 KB).
  /// Allocated once, by the collector thread at its first CPU reading, and
  /// touched by that thread alone.
  struct CpuSnapStorage;
  std::unique_ptr<CpuSnapStorage> cpuSnap_;

  /// The request and its reading, handed between the task and the collector.
  /// collectState_ says whose they are; each side touches them only while it
  /// holds them.
  Request request_{};
  Sample sample_{};
  std::atomic<Collect> collectState_{Collect::IDLE};
  apex::concurrency::Semaphore collectWake_{0}; ///< One permit a request, one to stop.
  std::atomic<bool> collectStop_{false};
  std::thread collector_;

  std::int64_t lastTakenNs_{0}; ///< takenNs of the reading the latest values come from.
  bool lateLogged_{false};      ///< The current run of late passes has its warning.

  /// Latest telemetry values.
  std::array<float, MAX_MONITORED_CORES> lastCoreLoad_{};
  std::int16_t lastCpuTempC_{-1};
  float lastRamUsedPercent_{0.0F};
  std::uint64_t lastSwapUsedBytes_{0};
  std::uint32_t lastFdCount_{0};
  float lastFdUsedPercent_{0.0F};
  std::int16_t lastGpuTempC_{-1};      // NOLINT(misc-non-private-member-variables-in-classes)
  std::int8_t lastGpuUtilPercent_{-1}; // NOLINT(misc-non-private-member-variables-in-classes)
  [[maybe_unused]] float lastGpuMemUsedPercent_{0.0F};

  /// RT throttle tracking (cumulative from /proc/sys/kernel/sched_rt_throttled).
  std::uint64_t prevRtThrottleCount_{0};

  /// Health snapshot for INSPECT OUTPUT readback (populated on each telemetry pass).
  SysMonHealthTlm healthTlm_{};

  /* ----------------------------- Host Requirements ----------------------------- */

  registry::RegistryBase* registry_{nullptr}; ///< Optional; wired by the executive.
  bool postureAssessed_{false};               ///< One-shot latch.
  bool rtProbeGranted_{false};                ///< Host granted a FIFO test thread.
  int rtProbeErrno_{0};                       ///< errno from the denied probe.
  long rlimitRtPrio_{0};                      ///< RLIMIT_RTPRIO soft limit at init.
};

} // namespace support
} // namespace system_core

#endif // APEX_SUPPORT_SYSTEM_MONITOR_HPP
