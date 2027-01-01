/**
 * @file SystemMonitor_uTest.cpp
 * @brief Unit tests for the SystemMonitor support component.
 *
 * Tests cover:
 *  - Default construction and identity
 *  - Configuration (thresholds, domain enable/disable)
 *  - Init snapshot population
 *  - The telemetry task and the collector thread's readings
 *  - A parameter reload between a request and its reading
 *  - Threshold alerting (warn/crit counters)
 *  - Accessor correctness
 *
 * @note These tests run on the host and exercise real /proc and /sys reads.
 *       They verify invariants (e.g., core count > 0) rather than exact values.
 */

#include "src/system/core/support/system_monitor/inc/SystemMonitor.hpp"
#include "src/system/core/support/system_monitor/inc/SystemMonitorConfig.hpp"
#include "src/system/core/support/system_monitor/inc/SystemMonitorSnapshot.hpp"
#include "src/system/core/support/system_monitor/inc/SystemMonitorTlm.hpp"

#include "src/system/core/infrastructure/system_component/posix/inc/TprmPayload.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>

#include <array>
#include <chrono>
#include <fstream>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <filesystem>
#include <unistd.h>

using system_core::support::SysMonHealthTlm;
using system_core::support::SystemMonitor;
using system_core::support::SystemMonitorConfig;
using system_core::support::SystemMonitorTunableParams;
using system_core::system_component::TprmIngest;

namespace system_core {
namespace support {

/// What the cases below need to see of the monitor's private state.
struct SystemMonitorTestAccess {
  /// The collector has finished the reading that is out and no pass has taken it.
  static bool readingFinished(const SystemMonitor& monitor) {
    return monitor.collectState_.load(std::memory_order_acquire) == SystemMonitor::Collect::READY;
  }
};

} // namespace support
} // namespace system_core

using system_core::support::SystemMonitorTestAccess;

namespace {

/// Configures and initializes a monitor as instance 0.
bool start(SystemMonitor& monitor, const SystemMonitorConfig& cfg) {
  monitor.setInstanceIndex(0);
  monitor.setConfig(cfg);
  return monitor.init() == 0;
}

/// Runs telemetry passes until the monitor has checked COUNT readings. A pass
/// asks the collector for a reading and a later pass that finds it finished
/// checks it, so a reading takes at least two passes.
bool passUntilSamples(SystemMonitor& monitor, std::uint32_t count) {
  for (int pass = 0; pass < 5000 && monitor.sampleCount() < count; ++pass) {
    monitor.telemetry();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return monitor.sampleCount() == count;
}

/// Waits, for at most five seconds, until the collector has finished the
/// reading that is out. True when it has, so the next pass is known to find it.
bool waitFinished(const SystemMonitor& monitor) {
  for (int spin = 0; spin < 5000 && !SystemMonitorTestAccess::readingFinished(monitor); ++spin) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return SystemMonitorTestAccess::readingFinished(monitor);
}

/// The health packet as the monitor registers it for readback (after init()).
const SysMonHealthTlm& health(const SystemMonitor& monitor) {
  for (std::size_t i = 0; i < monitor.dataCount(); ++i) {
    const auto* entry = monitor.dataDescriptor(i);
    if (std::strcmp(entry->name, "health") == 0) {
      return *static_cast<const SysMonHealthTlm*>(entry->ptr);
    }
  }
  ADD_FAILURE() << "no registered health output";
  static const SysMonHealthTlm none{};
  return none;
}

/// Parameters with every domain off and no threshold that can fire.
SystemMonitorTunableParams quietParams() {
  SystemMonitorTunableParams params{};
  params.cpuEnabled = 0;
  params.monitoredCoreCount = 0;
  params.cpuLoadWarnPercent = 101.0F;
  params.cpuLoadCritPercent = 101.0F;
  params.cpuTempWarnC = INT16_MAX;
  params.cpuTempCritC = INT16_MAX;
  params.cpuRtThrottleWarn = UINT32_MAX;
  params.cpuRtThrottleCrit = UINT32_MAX;
  params.memEnabled = 0;
  params.memRamWarnPercent = 101.0F;
  params.memRamCritPercent = 101.0F;
  params.memSwapWarnBytes = UINT64_MAX;
  params.memSwapCritBytes = UINT64_MAX;
  params.memFdWarnPercent = 101.0F;
  params.memFdCritPercent = 101.0F;
  params.gpuEnabled = 0;
  return params;
}

/// Reloads PARAMS the way the executive does: a payload file with its
/// header in a directory of its own, loaded under the component lock.
/// CORRUPT writes a checksum the body does not have.
TprmIngest reload(SystemMonitor& monitor, const SystemMonitorTunableParams& params,
                  bool corrupt = false) {
  using namespace system_core::system_component;
  const auto DIR =
      std::filesystem::temp_directory_path() / ("sysmon_reload_" + std::to_string(getpid()));
  std::filesystem::create_directories(DIR);

  TprmPayloadHeader header{};
  header.magic = TPRM_PAYLOAD_MAGIC;
  header.version = TPRM_PAYLOAD_VERSION;
  header.payloadSize = sizeof(params);
  header.fullUid = monitor.fullUid();
  header.layoutHash = system_core::support::SYSTEM_MONITOR_TUNABLE_PARAMS_LAYOUT_HASH;
  header.payloadCrc =
      tprmCrc32(reinterpret_cast<const std::uint8_t*>(&params), sizeof(params)) + (corrupt ? 1 : 0);

  std::array<char, 32> name{};
  std::snprintf(name.data(), name.size(), "%06x.tprm", monitor.fullUid());
  {
    std::ofstream file(DIR / name.data(), std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(&header), sizeof(header));
    file.write(reinterpret_cast<const char*>(&params), sizeof(params));
  }

  monitor.lock();
  const TprmIngest RESULT = monitor.loadTprm(DIR);
  monitor.unlock();
  std::filesystem::remove_all(DIR);
  return RESULT;
}

/// A configuration with every domain off and no threshold that can fire.
SystemMonitorConfig quietConfig() {
  SystemMonitorConfig cfg;
  cfg.cpu.enabled = false;
  cfg.memory.enabled = false;
  cfg.gpu.enabled = false;
  cfg.memory.ramUsedWarnPercent = 101.0F;
  cfg.memory.ramUsedCritPercent = 101.0F;
  cfg.memory.swapUsedWarnBytes = UINT64_MAX;
  cfg.memory.swapUsedCritBytes = UINT64_MAX;
  cfg.memory.fdUsedWarnPercent = 101.0F;
  cfg.memory.fdUsedCritPercent = 101.0F;
  cfg.cpu.loadWarnPercent = 101.0F;
  cfg.cpu.loadCritPercent = 101.0F;
  cfg.cpu.tempWarnC = INT16_MAX;
  cfg.cpu.tempCritC = INT16_MAX;
  cfg.cpu.rtThrottleWarn = UINT32_MAX;
  cfg.cpu.rtThrottleCrit = UINT32_MAX;
  return cfg;
}

} // namespace

/* ----------------------------- Default Construction ----------------------------- */

/** @test Verify component identity constants. */
TEST(SystemMonitor, ComponentIdentity) {
  system_core::support::SystemMonitor monitor;

  EXPECT_EQ(monitor.componentId(), 200);
  EXPECT_STREQ(monitor.componentName(), "SystemMonitor");
  EXPECT_STREQ(monitor.label(), "SYS_MON");
}

/** @test Verify default config values. */
TEST(SystemMonitor, DefaultConfig) {
  system_core::support::SystemMonitor monitor;
  const auto& CFG = monitor.config();

  EXPECT_FLOAT_EQ(CFG.sampleRateHz, 1.0F);

  // CPU domain
  EXPECT_TRUE(CFG.cpu.enabled);
  EXPECT_FLOAT_EQ(CFG.cpu.loadWarnPercent, 80.0F);
  EXPECT_FLOAT_EQ(CFG.cpu.loadCritPercent, 95.0F);
  EXPECT_EQ(CFG.cpu.tempWarnC, 75);
  EXPECT_EQ(CFG.cpu.tempCritC, 85);
  EXPECT_EQ(CFG.cpu.monitoredCoreCount, 0);

  // Memory domain
  EXPECT_TRUE(CFG.memory.enabled);
  EXPECT_FLOAT_EQ(CFG.memory.ramUsedWarnPercent, 80.0F);
  EXPECT_EQ(CFG.memory.swapUsedWarnBytes, 1U);

  // GPU domain
  EXPECT_FALSE(CFG.gpu.enabled);
}

/** @test Verify initial counters are zero. */
TEST(SystemMonitor, InitialCountersZero) {
  system_core::support::SystemMonitor monitor;

  EXPECT_EQ(monitor.warnCount(), 0U);
  EXPECT_EQ(monitor.critCount(), 0U);
  EXPECT_EQ(monitor.sampleCount(), 0U);
}

/* ----------------------------- Configuration ----------------------------- */

/** @test Custom config overrides defaults. */
TEST(SystemMonitor, SetConfig) {
  system_core::support::SystemMonitor monitor;

  system_core::support::SystemMonitorConfig cfg;
  cfg.sampleRateHz = 10.0F;
  cfg.cpu.loadWarnPercent = 50.0F;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCores[1] = 2;
  cfg.cpu.monitoredCoreCount = 2;
  cfg.memory.enabled = false;
  cfg.gpu.enabled = false;

  monitor.setConfig(cfg);

  EXPECT_FLOAT_EQ(monitor.config().sampleRateHz, 10.0F);
  EXPECT_FLOAT_EQ(monitor.config().cpu.loadWarnPercent, 50.0F);
  EXPECT_EQ(monitor.config().cpu.monitoredCoreCount, 2);
  EXPECT_FALSE(monitor.config().memory.enabled);
}

/* ----------------------------- Init Snapshot ----------------------------- */

/** @test Init populates kernel snapshot with non-empty release string. */
TEST(SystemMonitor, InitKernelSnapshot) {
  system_core::support::SystemMonitor monitor;
  monitor.setInstanceIndex(0);
  (void)monitor.init();

  const auto& SNAP = monitor.snapshot();

  // Kernel release should be non-empty on any Linux host
  EXPECT_GT(std::strlen(SNAP.kernel.release.data()), 0U);
}

/** @test Init populates CPU snapshot with valid core count. */
TEST(SystemMonitor, InitCpuSnapshot) {
  system_core::support::SystemMonitor monitor;
  monitor.setInstanceIndex(0);
  (void)monitor.init();

  const auto& SNAP = monitor.snapshot();

  // Must have at least 1 core
  EXPECT_GE(SNAP.cpu.coreCount, 1);

  // Clock source should be non-empty
  EXPECT_GT(std::strlen(SNAP.cpu.clockSource.data()), 0U);
}

/** @test Init populates memory snapshot with valid RAM total. */
TEST(SystemMonitor, InitMemorySnapshot) {
  system_core::support::SystemMonitor monitor;
  monitor.setInstanceIndex(0);
  (void)monitor.init();

  const auto& SNAP = monitor.snapshot();

  // Must have some RAM
  EXPECT_GT(SNAP.memory.totalRamBytes, 0U);

  // FD limits should be reasonable
  EXPECT_GT(SNAP.memory.fdSoftLimit, 0U);
}

/** @test Init populates GPU snapshot as unavailable when GPU disabled. */
TEST(SystemMonitor, InitGpuSnapshotDisabled) {
  system_core::support::SystemMonitor monitor;
  monitor.setInstanceIndex(0);

  system_core::support::SystemMonitorConfig cfg;
  cfg.gpu.enabled = false;
  monitor.setConfig(cfg);
  (void)monitor.init();

  EXPECT_FALSE(monitor.snapshot().gpu.available);
}

/* ----------------------------- Telemetry Task ----------------------------- */

/** @test The first pass only asks for a reading: it has none to check. */
TEST(SystemMonitor, FirstPassHasNoReading) {
  SystemMonitor monitor;
  ASSERT_TRUE(start(monitor, quietConfig()));

  monitor.telemetry();

  EXPECT_EQ(monitor.sampleCount(), 0U);
  EXPECT_FALSE(monitor.sampleValid());
  EXPECT_EQ(monitor.sampleAgeMs(), SystemMonitor::SAMPLE_AGE_NONE);
}

/** @test Each request yields one reading, which a later pass checks once. */
TEST(SystemMonitor, EachRequestYieldsOneReading) {
  SystemMonitor monitor;
  ASSERT_TRUE(start(monitor, quietConfig()));

  ASSERT_TRUE(passUntilSamples(monitor, 1));
  EXPECT_TRUE(monitor.sampleValid());

  ASSERT_TRUE(passUntilSamples(monitor, 2));
  ASSERT_TRUE(passUntilSamples(monitor, 3));
  EXPECT_TRUE(monitor.sampleValid());
}

/** @test Without its collector thread the task checks nothing and says it has no reading. */
TEST(SystemMonitor, WithoutCollectorNoReadingIsReported) {
  SystemMonitor monitor;
  monitor.setInstanceIndex(0);
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  cfg.memory.ramUsedWarnPercent = 0.0F; // Any reading would count a breach.
  cfg.memory.ramUsedCritPercent = 0.0F;
  monitor.setConfig(cfg);

  // No init(), so no collector: the request of the first pass stays out.
  for (int pass = 0; pass < 3; ++pass) {
    monitor.telemetry();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  EXPECT_EQ(monitor.sampleCount(), 0U);
  EXPECT_EQ(monitor.lateCount(), 2U); // Every pass after the one that asked.
  EXPECT_FALSE(monitor.sampleValid());
  EXPECT_EQ(monitor.sampleAgeMs(), SystemMonitor::SAMPLE_AGE_NONE);
  EXPECT_EQ(monitor.critCount(), 0U);
  EXPECT_FLOAT_EQ(monitor.lastRamUsedPercent(), 0.0F);
}

/** @test A reading's age is no more than the time since the pass that asked for it. */
TEST(SystemMonitor, ReadingAgeIsWithinTheTimeSinceItsRequest) {
  SystemMonitor monitor;
  ASSERT_TRUE(start(monitor, quietConfig()));

  const auto BEFORE = std::chrono::steady_clock::now();
  ASSERT_TRUE(passUntilSamples(monitor, 1));
  const auto ELAPSED_MS = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - BEFORE)
                              .count();

  EXPECT_LE(monitor.sampleAgeMs(), static_cast<std::uint32_t>(ELAPSED_MS));
}

/** @test The age counts from the end of the reading: a pass 30 ms after it reports 30 ms or more.
 */
TEST(SystemMonitor, ReadingAgeCountsFromTheEndOfTheReading) {
  SystemMonitor monitor;
  ASSERT_TRUE(start(monitor, quietConfig()));

  const auto ASKED = std::chrono::steady_clock::now();
  monitor.telemetry();
  ASSERT_TRUE(waitFinished(monitor));
  EXPECT_EQ(health(monitor).sampleAgeMs, SystemMonitor::SAMPLE_AGE_NONE); // Not taken yet.

  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  monitor.telemetry();
  const auto SINCE_ASKED_MS = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - ASKED)
                                  .count();

  ASSERT_EQ(health(monitor).sampleValid, 1U);
  EXPECT_GE(health(monitor).sampleAgeMs, 30U);
  EXPECT_LE(health(monitor).sampleAgeMs, static_cast<std::uint32_t>(SINCE_ASKED_MS));
  EXPECT_EQ(monitor.sampleAgeMs(), health(monitor).sampleAgeMs);
}

/** @test Every reading is taken anew: one asked for after a change shows the change. */
TEST(SystemMonitor, AReadingAskedForAfterAChangeShowsIt) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  ASSERT_TRUE(start(monitor, cfg));
  ASSERT_TRUE(passUntilSamples(monitor, 1));
  const std::uint32_t BEFORE = monitor.lastFdCount();

  std::array<int, 5> extra{};
  for (int& fd : extra) {
    fd = ::dup(STDIN_FILENO);
    ASSERT_GE(fd, 0);
  }
  // The second reading may have been under way at the first dup; the third was asked for after.
  ASSERT_TRUE(passUntilSamples(monitor, 3));
  for (const int FD : extra) {
    ::close(FD);
  }

  EXPECT_EQ(monitor.lastFdCount(), BEFORE + 5);
}

/** @test A pass that finds its reading unfinished repeats the values and counts itself late. */
TEST(SystemMonitor, LatePassRepeatsTheValuesWithTheirAge) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  cfg.memory.ramUsedWarnPercent = 0.0F; // A breach for each reading checked.
  ASSERT_TRUE(start(monitor, cfg));
  ASSERT_TRUE(passUntilSamples(monitor, 1));

  // A pass straight after another finds the collector still reading, unless the
  // collector finished in between: then the pair is run again.
  bool late = false;
  for (int attempt = 0; attempt < 500 && !late; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    monitor.telemetry();
    const std::uint32_t SAMPLES = monitor.sampleCount();
    const std::uint32_t WARNS = monitor.warnCount();
    const std::uint32_t LATE = monitor.lateCount();
    const std::uint32_t AGE = monitor.sampleAgeMs();
    const float RAM = monitor.lastRamUsedPercent();

    monitor.telemetry();

    late = monitor.lateCount() == LATE + 1;
    if (late) {
      EXPECT_EQ(monitor.sampleCount(), SAMPLES);
      EXPECT_EQ(monitor.warnCount(), WARNS);
      EXPECT_FLOAT_EQ(monitor.lastRamUsedPercent(), RAM);
      EXPECT_TRUE(monitor.sampleValid());
      EXPECT_GE(monitor.sampleAgeMs(), AGE);
    }
  }
  EXPECT_TRUE(late);
}

/** @test The monitor stops its collector with a request out, and with a reading nobody took. */
TEST(SystemMonitor, DestroyedWithARequestOut) {
  SystemMonitorConfig cfg = quietConfig();
  cfg.cpu.enabled = true;
  cfg.memory.enabled = true;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCoreCount = 1;

  // Where the collector is when the destructor runs is not held: it may be
  // asleep, reading, or done. The odd rounds wait until it is done.
  for (int round = 0; round < 20; ++round) {
    SystemMonitor monitor;
    ASSERT_TRUE(start(monitor, cfg));
    monitor.telemetry();
    if ((round % 2) != 0) {
      ASSERT_TRUE(waitFinished(monitor));
    }
  }
}

/* ----------------------------- Parameter Reload ----------------------------- */

/**
 * @test A reading finished before a reload is not checked or posted under the new
 *       parameters, and the first reading under them is. The new parameters switch
 *       memory off with a threshold any reading reaches, and switch the CPU domain on.
 */
TEST(SystemMonitor, ReloadDropsAReadingFinishedUnderTheOldParameters) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  ASSERT_TRUE(start(monitor, cfg));
  ASSERT_TRUE(passUntilSamples(monitor, 1));
  EXPECT_GT(health(monitor).ramUsedPercent, 0.0F);
  EXPECT_GE(health(monitor).fdCount, 3U);
  ASSERT_TRUE(waitFinished(monitor)); // A second memory reading nobody has taken.

  SystemMonitorTunableParams params = quietParams();
  params.memRamWarnPercent = 0.0F; // Memory is off: these must not fire.
  params.memRamCritPercent = 0.0F;
  params.cpuEnabled = 1;
  params.monitoredCores[0] = 0;
  params.monitoredCores[1] = 1;
  params.monitoredCoreCount = 2;
  ASSERT_EQ(reload(monitor, params), TprmIngest::LOADED);

  // The pass after the reload has the old reading in hand and publishes nothing
  // from it, and nothing of the reading before it.
  monitor.telemetry();
  const SysMonHealthTlm& tlm = health(monitor);
  EXPECT_EQ(tlm.sampleCount, 1U);
  EXPECT_EQ(tlm.warnCount, 0U);
  EXPECT_EQ(tlm.critCount, 0U);
  EXPECT_EQ(tlm.sampleValid, 0U);
  EXPECT_EQ(tlm.sampleAgeMs, SystemMonitor::SAMPLE_AGE_NONE);
  EXPECT_EQ(tlm.monitoredCoreCount, 2U);
  EXPECT_FLOAT_EQ(tlm.coreLoad[0], SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_FLOAT_EQ(tlm.coreLoad[1], SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_FLOAT_EQ(tlm.ramUsedPercent, 0.0F);
  EXPECT_EQ(tlm.fdCount, 0U);

  // The first reading asked for under the new parameters: no memory value, no
  // alert, and no core load yet, since the CPU domain has only its baseline.
  ASSERT_TRUE(waitFinished(monitor));
  monitor.telemetry();
  EXPECT_EQ(tlm.sampleCount, 2U);
  EXPECT_EQ(tlm.sampleValid, 1U);
  EXPECT_NE(tlm.sampleAgeMs, SystemMonitor::SAMPLE_AGE_NONE);
  EXPECT_EQ(tlm.warnCount, 0U);
  EXPECT_EQ(tlm.critCount, 0U);
  EXPECT_FLOAT_EQ(tlm.ramUsedPercent, 0.0F);
  EXPECT_EQ(tlm.fdCount, 0U);
  EXPECT_EQ(tlm.monitoredCoreCount, 2U);
  EXPECT_FLOAT_EQ(tlm.coreLoad[0], SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_FLOAT_EQ(tlm.coreLoad[1], SystemMonitor::CORE_LOAD_UNREAD);

  // The second has both loads.
  ASSERT_TRUE(waitFinished(monitor));
  monitor.telemetry();
  EXPECT_EQ(tlm.sampleCount, 3U);
  EXPECT_GE(tlm.coreLoad[0], 0.0F);
  EXPECT_LE(tlm.coreLoad[0], 100.0F);
  EXPECT_GE(tlm.coreLoad[1], 0.0F);
  EXPECT_LE(tlm.coreLoad[1], 100.0F);
  EXPECT_FLOAT_EQ(tlm.coreLoad[2], 0.0F);
  EXPECT_EQ(tlm.critCount, 0U);
}

/**
 * @test A request still out at a reload: its reading is dropped when it arrives, and the
 *       next request is made under the new parameters. The collector is started after
 *       the reload, so the request is certain to be out when the reload is made.
 */
TEST(SystemMonitor, ReloadDropsTheReadingOfARequestStillOut) {
  SystemMonitor monitor;
  monitor.setInstanceIndex(0);
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  monitor.setConfig(cfg);

  monitor.telemetry(); // Asks for a memory reading; no collector yet to take it.

  SystemMonitorTunableParams params = quietParams();
  params.memRamWarnPercent = 0.0F; // Memory is off: these must not fire.
  params.memRamCritPercent = 0.0F;
  ASSERT_EQ(reload(monitor, params), TprmIngest::LOADED);

  monitor.telemetry(); // The old request is out: nothing to check, nothing new to ask.
  EXPECT_EQ(monitor.lateCount(), 1U);
  EXPECT_FALSE(monitor.sampleValid());

  ASSERT_EQ(monitor.init(), 0); // The collector starts and takes the old request.
  ASSERT_TRUE(waitFinished(monitor));
  monitor.telemetry();
  const SysMonHealthTlm& tlm = health(monitor);
  EXPECT_EQ(tlm.sampleCount, 0U);
  EXPECT_EQ(tlm.critCount, 0U);
  EXPECT_EQ(tlm.sampleValid, 0U);
  EXPECT_EQ(tlm.sampleAgeMs, SystemMonitor::SAMPLE_AGE_NONE);
  EXPECT_FLOAT_EQ(tlm.ramUsedPercent, 0.0F);

  ASSERT_TRUE(waitFinished(monitor));
  monitor.telemetry();
  EXPECT_EQ(tlm.sampleCount, 1U);
  EXPECT_EQ(tlm.sampleValid, 1U);
  EXPECT_EQ(tlm.warnCount, 0U);
  EXPECT_EQ(tlm.critCount, 0U);
  EXPECT_FLOAT_EQ(tlm.ramUsedPercent, 0.0F);
  EXPECT_EQ(monitor.lateCount(), 1U);
}

/**
 * @test A reload that changes the number and order of the cores never posts a load under
 *       another core's position. A core index no host has marks a position: it reads
 *       as not read, and the cores beside it keep theirs.
 */
TEST(SystemMonitor, ReloadThatReordersCoresKeepsEachLoadWithItsCore) {
  constexpr std::uint16_t NO_SUCH_CORE = 60000;
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.cpu.enabled = true;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCores[1] = NO_SUCH_CORE;
  cfg.cpu.monitoredCoreCount = 2;
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 2)); // The first CPU reading is the baseline.
  const SysMonHealthTlm& tlm = health(monitor);
  EXPECT_EQ(tlm.monitoredCoreCount, 2U);
  EXPECT_GE(tlm.coreLoad[0], 0.0F);
  EXPECT_FLOAT_EQ(tlm.coreLoad[1], SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_FLOAT_EQ(monitor.lastCpuLoad(1), SystemMonitor::CORE_LOAD_UNREAD);
  ASSERT_TRUE(waitFinished(monitor)); // A reading in the old order nobody has taken.

  SystemMonitorTunableParams params = quietParams();
  params.cpuEnabled = 1;
  params.monitoredCores[0] = NO_SUCH_CORE;
  params.monitoredCores[1] = 0;
  params.monitoredCores[2] = 0;
  params.monitoredCoreCount = 3;
  ASSERT_EQ(reload(monitor, params), TprmIngest::LOADED);

  monitor.telemetry();
  EXPECT_EQ(tlm.sampleCount, 2U);
  EXPECT_EQ(tlm.sampleValid, 0U);
  EXPECT_EQ(tlm.monitoredCoreCount, 3U);
  EXPECT_FLOAT_EQ(tlm.coreLoad[0], SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_FLOAT_EQ(tlm.coreLoad[1], SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_FLOAT_EQ(tlm.coreLoad[2], SystemMonitor::CORE_LOAD_UNREAD);

  // The CPU domain stayed on, so the first reading in the new order has its loads.
  ASSERT_TRUE(waitFinished(monitor));
  monitor.telemetry();
  EXPECT_EQ(tlm.sampleCount, 3U);
  EXPECT_EQ(tlm.sampleValid, 1U);
  EXPECT_FLOAT_EQ(tlm.coreLoad[0], SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_GE(tlm.coreLoad[1], 0.0F);
  EXPECT_GE(tlm.coreLoad[2], 0.0F);
  EXPECT_FLOAT_EQ(tlm.coreLoad[3], 0.0F);
}

/** @test The CPU domain switched off and on again starts from a baseline of its own. */
TEST(SystemMonitor, CpuDomainSwitchedOffAndOnStartsFromANewBaseline) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.cpu.enabled = true;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCoreCount = 1;
  ASSERT_TRUE(start(monitor, cfg));
  ASSERT_TRUE(passUntilSamples(monitor, 2));
  EXPECT_GE(monitor.lastCpuLoad(0), 0.0F);

  ASSERT_EQ(reload(monitor, quietParams()), TprmIngest::LOADED); // CPU off.
  ASSERT_TRUE(passUntilSamples(monitor, 3));
  EXPECT_EQ(health(monitor).monitoredCoreCount, 0U);

  SystemMonitorTunableParams params = quietParams();
  params.cpuEnabled = 1;
  params.monitoredCores[0] = 0;
  params.monitoredCoreCount = 1;
  ASSERT_EQ(reload(monitor, params), TprmIngest::LOADED);

  // Its first reading would otherwise be a delta over the time the domain was off.
  ASSERT_TRUE(passUntilSamples(monitor, 4));
  EXPECT_FLOAT_EQ(health(monitor).coreLoad[0], SystemMonitor::CORE_LOAD_UNREAD);
  ASSERT_TRUE(passUntilSamples(monitor, 5));
  EXPECT_GE(health(monitor).coreLoad[0], 0.0F);
}

/** @test setConfig() after init() is a configuration change too: the reading in hand is dropped. */
TEST(SystemMonitor, SetConfigAfterInitDropsTheReadingInHand) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  ASSERT_TRUE(start(monitor, cfg));
  monitor.telemetry();
  ASSERT_TRUE(waitFinished(monitor));

  SystemMonitorConfig off = quietConfig();
  off.memory.ramUsedCritPercent = 0.0F; // Memory is off: this must not fire.
  monitor.lock();
  monitor.setConfig(off);
  monitor.unlock();

  monitor.telemetry();
  EXPECT_EQ(health(monitor).sampleCount, 0U);
  EXPECT_EQ(health(monitor).critCount, 0U);
  EXPECT_EQ(health(monitor).sampleValid, 0U);

  ASSERT_TRUE(waitFinished(monitor));
  monitor.telemetry();
  EXPECT_EQ(health(monitor).sampleCount, 1U);
  EXPECT_EQ(health(monitor).critCount, 0U);
  EXPECT_FLOAT_EQ(health(monitor).ramUsedPercent, 0.0F);
}

/** @test A reload that is refused, or finds no file, leaves the parameters and what is published.
 */
TEST(SystemMonitor, RefusedReloadLeavesTheReadingsAndAlertsAsTheyWere) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  cfg.memory.ramUsedWarnPercent = 0.0F; // A warning for each reading checked.
  ASSERT_TRUE(start(monitor, cfg));
  ASSERT_TRUE(passUntilSamples(monitor, 1));
  ASSERT_TRUE(waitFinished(monitor));

  EXPECT_EQ(reload(monitor, quietParams(), true), TprmIngest::REJECTED);
  const auto EMPTY =
      std::filesystem::temp_directory_path() / ("sysmon_empty_" + std::to_string(getpid()));
  std::filesystem::create_directories(EMPTY);
  EXPECT_EQ(monitor.loadTprm(EMPTY), TprmIngest::DEFAULTS);
  std::filesystem::remove_all(EMPTY);
  EXPECT_TRUE(monitor.config().memory.enabled);

  // The reading that was out is taken and checked under the parameters that stand.
  monitor.telemetry();
  const SysMonHealthTlm& tlm = health(monitor);
  EXPECT_EQ(tlm.sampleCount, 2U);
  EXPECT_EQ(tlm.warnCount, 2U);
  EXPECT_EQ(tlm.sampleValid, 1U);
  EXPECT_GT(tlm.ramUsedPercent, 0.0F);
}

/* ----------------------------- Boot Reset ----------------------------- */

/**
 * @test init(), reset(), init() with the CPU domain on: the collector started by the
 *       first init() serves the second, and the monitor reads and stops. The sequence
 *       without a pass is the one to run with leak detection on (it allocates nothing).
 */
TEST(SystemMonitor, SecondInitAfterResetKeepsTheOneCollector) {
  SystemMonitorConfig cfg = quietConfig();
  cfg.cpu.enabled = true;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCoreCount = 1;
  {
    SystemMonitor boot;
    ASSERT_TRUE(start(boot, cfg));
    boot.reset();
    ASSERT_EQ(boot.init(), 0);
  }

  SystemMonitor monitor;
  ASSERT_TRUE(start(monitor, cfg));
  ASSERT_TRUE(passUntilSamples(monitor, 1));
  monitor.reset();
  ASSERT_EQ(monitor.init(), 0);

  ASSERT_TRUE(passUntilSamples(monitor, 3));
  EXPECT_GE(health(monitor).coreLoad[0], 0.0F);
}

/** @test A reading carries the load of each monitored core. */
TEST(SystemMonitor, TelemetryCpuLoad) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.cpu.enabled = true;
  cfg.cpu.loadWarnPercent = 101.0F;
  cfg.cpu.loadCritPercent = 101.0F;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCoreCount = 1;
  ASSERT_TRUE(start(monitor, cfg));

  // The first CPU reading is the baseline; the second has the load.
  ASSERT_TRUE(passUntilSamples(monitor, 1));
  EXPECT_FLOAT_EQ(monitor.lastCpuLoad(0), SystemMonitor::CORE_LOAD_UNREAD);
  ASSERT_TRUE(passUntilSamples(monitor, 2));

  const float LOAD = monitor.lastCpuLoad(0);
  EXPECT_GE(LOAD, 0.0F);
  EXPECT_LE(LOAD, 100.0F);
  EXPECT_EQ(health(monitor).monitoredCoreCount, 1U);
  EXPECT_FLOAT_EQ(health(monitor).coreLoad[0], LOAD);
  EXPECT_FLOAT_EQ(health(monitor).coreLoad[1], 0.0F);
}

/** @test A reading carries RAM utilization and the open descriptor count. */
TEST(SystemMonitor, TelemetryMemory) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 1));

  // A running host uses some RAM; the process holds stdin, stdout and stderr.
  EXPECT_GT(monitor.lastRamUsedPercent(), 0.0F);
  EXPECT_LE(monitor.lastRamUsedPercent(), 100.0F);
  EXPECT_GE(monitor.lastFdCount(), 3U);
}

/** @test CPU temperature returns a value (may be -1 in containers). */
TEST(SystemMonitor, TelemetryCpuTemp) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.cpu.enabled = true;
  cfg.cpu.tempWarnC = INT16_MAX;
  cfg.cpu.tempCritC = INT16_MAX;
  cfg.cpu.loadWarnPercent = 101.0F;
  cfg.cpu.loadCritPercent = 101.0F;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCoreCount = 1;
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 1));

  // Temperature is either a reasonable value or -1 (unavailable in Docker)
  const std::int16_t TEMP = monitor.lastCpuTempC();
  EXPECT_TRUE(TEMP == -1 || (TEMP >= -40 && TEMP <= 150));
}

/* ----------------------------- Threshold Alerting ----------------------------- */

/** @test One reading above the RAM warn threshold counts one warning and no critical. */
TEST(SystemMonitor, WarnThresholdRam) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  cfg.memory.ramUsedWarnPercent = 0.0F; // Any utilization reaches it.
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 1));

  EXPECT_EQ(monitor.warnCount(), 1U);
  EXPECT_EQ(monitor.critCount(), 0U);
}

/** @test One reading above the RAM crit threshold counts one critical and no warning. */
TEST(SystemMonitor, CritThresholdRam) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  cfg.memory.ramUsedWarnPercent = 0.0F;
  cfg.memory.ramUsedCritPercent = 0.0F; // Any utilization reaches it.
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 1));

  EXPECT_EQ(monitor.critCount(), 1U);
  EXPECT_EQ(monitor.warnCount(), 0U);
}

/** @test A breach is counted once for its reading, not once for each pass. */
TEST(SystemMonitor, BreachIsCountedOnceForEachReading) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  cfg.memory.ramUsedWarnPercent = 0.0F;
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 3));

  EXPECT_EQ(monitor.warnCount(), 3U);
}

/** @test No alerts when no threshold can be reached. */
TEST(SystemMonitor, NoAlertsWithHighThresholds) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg = quietConfig();
  cfg.memory.enabled = true;
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 1));

  EXPECT_GT(monitor.lastRamUsedPercent(), 0.0F);
  EXPECT_EQ(monitor.warnCount(), 0U);
  EXPECT_EQ(monitor.critCount(), 0U);
}

/* ----------------------------- Accessor Tests ----------------------------- */

/** @test lastCpuLoad out of bounds returns 0; a core with no reading is "not read". */
TEST(SystemMonitor, CpuLoadOutOfBounds) {
  system_core::support::SystemMonitor monitor;

  EXPECT_FLOAT_EQ(monitor.lastCpuLoad(0), SystemMonitor::CORE_LOAD_UNREAD);
  EXPECT_FLOAT_EQ(monitor.lastCpuLoad(999), 0.0F);
  EXPECT_FLOAT_EQ(monitor.lastCpuLoad(system_core::support::MAX_MONITORED_CORES), 0.0F);
}

/** @test Disabled domains are not read: readings arrive, with no value and no alert. */
TEST(SystemMonitor, DisabledDomainsNoEffect) {
  SystemMonitor monitor;
  SystemMonitorConfig cfg;
  cfg.cpu.enabled = false;
  cfg.memory.enabled = false;
  cfg.gpu.enabled = false;
  cfg.memory.ramUsedWarnPercent = 0.0F; // Would fire on any memory reading.
  ASSERT_TRUE(start(monitor, cfg));

  ASSERT_TRUE(passUntilSamples(monitor, 3));

  EXPECT_EQ(monitor.warnCount(), 0U);
  EXPECT_EQ(monitor.critCount(), 0U);
  EXPECT_FLOAT_EQ(monitor.lastRamUsedPercent(), 0.0F);
  EXPECT_EQ(monitor.lastFdCount(), 0U);
  EXPECT_EQ(monitor.lastCpuTempC(), -1);
}

/* ----------------------------- Config Struct Tests ----------------------------- */

/** @test CpuThresholds default values. */
TEST(SystemMonitorConfig, CpuDefaults) {
  system_core::support::CpuThresholds cpu;

  EXPECT_TRUE(cpu.enabled);
  EXPECT_EQ(cpu.monitoredCoreCount, 0);
  EXPECT_FLOAT_EQ(cpu.loadWarnPercent, 80.0F);
  EXPECT_FLOAT_EQ(cpu.loadCritPercent, 95.0F);
  EXPECT_EQ(cpu.tempWarnC, 75);
  EXPECT_EQ(cpu.tempCritC, 85);
  EXPECT_EQ(cpu.rtThrottleWarn, 1U);
  EXPECT_EQ(cpu.rtThrottleCrit, 10U);
}

/** @test MemoryThresholds default values. */
TEST(SystemMonitorConfig, MemoryDefaults) {
  system_core::support::MemoryThresholds mem;

  EXPECT_TRUE(mem.enabled);
  EXPECT_FLOAT_EQ(mem.ramUsedWarnPercent, 80.0F);
  EXPECT_FLOAT_EQ(mem.ramUsedCritPercent, 95.0F);
  EXPECT_EQ(mem.swapUsedWarnBytes, 1U);
  EXPECT_EQ(mem.fdUsedWarnPercent, 70.0F);
}

/** @test GpuThresholds default values. */
TEST(SystemMonitorConfig, GpuDefaults) {
  system_core::support::GpuThresholds gpu;

  EXPECT_FALSE(gpu.enabled);
  EXPECT_EQ(gpu.deviceIndex, 0);
  EXPECT_EQ(gpu.tempWarnC, 75);
  EXPECT_FLOAT_EQ(gpu.utilWarnPercent, 90.0F);
  EXPECT_TRUE(gpu.throttleWarnOnAny);
}

/* ----------------------------- Snapshot Struct Tests ----------------------------- */

/** @test Default snapshot has zeroed fields. */
TEST(SystemMonitorSnapshot, DefaultConstruction) {
  system_core::support::SystemMonitorSnapshot snap;

  EXPECT_EQ(snap.kernel.release[0], '\0');
  EXPECT_FALSE(snap.kernel.isRtKernel);
  EXPECT_EQ(snap.cpu.coreCount, 0);
  EXPECT_EQ(snap.memory.totalRamBytes, 0U);
  EXPECT_FALSE(snap.gpu.available);
}

/* ----------------------------- TPRM Load Contract ----------------------------- */

/** @test Missing tprm is optional: defaults and success (no executive warning). */
TEST(SystemMonitor, LoadTprmMissingFileIsOptional) {
  const auto DIR =
      std::filesystem::temp_directory_path() / ("sysmon_tprm_missing_" + std::to_string(getpid()));
  std::filesystem::create_directories(DIR);

  system_core::support::SystemMonitor mon;
  mon.setInstanceIndex(0);
  EXPECT_EQ(mon.loadTprm(DIR), system_core::system_component::TprmIngest::DEFAULTS);

  std::filesystem::remove_all(DIR);
}
