/**
 * @file SystemMonitor_uTest.cpp
 * @brief Unit tests for the SystemMonitor support component.
 *
 * Tests cover:
 *  - Default construction and identity
 *  - Configuration (thresholds, domain enable/disable)
 *  - Init snapshot population
 *  - The telemetry task and the collector thread's readings
 *  - Threshold alerting (warn/crit counters)
 *  - Accessor correctness
 *
 * @note These tests run on the host and exercise real /proc and /sys reads.
 *       They verify invariants (e.g., core count > 0) rather than exact values.
 */

#include "src/system/core/support/system_monitor/inc/SystemMonitor.hpp"
#include "src/system/core/support/system_monitor/inc/SystemMonitorConfig.hpp"
#include "src/system/core/support/system_monitor/inc/SystemMonitorSnapshot.hpp"

#include <cstdint>
#include <cstring>

#include <array>
#include <chrono>
#include <thread>

#include <gtest/gtest.h>
#include <filesystem>
#include <unistd.h>

using system_core::support::SystemMonitor;
using system_core::support::SystemMonitorConfig;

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

/** @test The monitor stops its collector with a reading under way. */
TEST(SystemMonitor, DestroyedWithAReadingUnderWay) {
  SystemMonitorConfig cfg = quietConfig();
  cfg.cpu.enabled = true;
  cfg.memory.enabled = true;
  cfg.cpu.monitoredCores[0] = 0;
  cfg.cpu.monitoredCoreCount = 1;

  for (int round = 0; round < 20; ++round) {
    SystemMonitor monitor;
    ASSERT_TRUE(start(monitor, cfg));
    monitor.telemetry();
  }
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

  ASSERT_TRUE(passUntilSamples(monitor, 2));

  const float LOAD = monitor.lastCpuLoad(0);
  EXPECT_GE(LOAD, 0.0F);
  EXPECT_LE(LOAD, 100.0F);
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

/** @test lastCpuLoad out of bounds returns 0. */
TEST(SystemMonitor, CpuLoadOutOfBounds) {
  system_core::support::SystemMonitor monitor;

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
