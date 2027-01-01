/**
 * @file SystemMonitor.cpp
 * @brief Implementation of the SystemMonitor support component.
 *
 * The init phase captures the system snapshot and starts the collector
 * thread, which reads procfs, sysfs and NVML once for each request. The
 * telemetry task checks and posts the last finished reading and requests the
 * next (see the header for what a pass costs).
 */

#include "src/system/core/support/system_monitor/inc/SystemMonitor.hpp"

#include "src/system/core/infrastructure/system_component/posix/inc/HostRequirements.hpp"

#include "src/utilities/concurrency/inc/ThreadConfig.hpp" // WorkerSignalScope

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include "src/system/core/support/system_monitor/inc/SystemMonitorTlm.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/IInternalBus.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/TprmPayload.hpp"

// Seeker APIs used in the telemetry task
#include "src/cpu/inc/CpuUtilization.hpp" // getCpuUtilizationSnapshot, computeUtilizationDelta
#include "src/memory/inc/MemoryStats.hpp" // getMemoryStats

// Seeker NOT RT-safe APIs (used in doInit only)
#include "src/cpu/inc/CpuStats.hpp"         // readCpuInfo, readCpuCount
#include "src/system/inc/KernelInfo.hpp"    // getKernelInfo
#include "src/system/inc/ProcessLimits.hpp" // getProcessLimits
#include "src/system/inc/RtSchedConfig.hpp" // getRtSchedConfig
#include "src/timing/inc/ClockSource.hpp"   // getClockSource
#include "src/timing/inc/TimerConfig.hpp"   // getTimerConfig

// Seeker helpers (RT-safe file I/O)
#include "src/helpers/inc/Files.hpp"   // readFileInt
#include "src/helpers/inc/Strings.hpp" // copyToFixedArray

// TPRM loading
#include "src/utilities/helpers/inc/Files.hpp" // hex2cpp

// System FD monitoring
#include "src/system/inc/FileDescriptorStatus.hpp" // getOpenFdCount, getFdSoftLimit

#if COMPAT_NVML_AVAILABLE
#include "src/gpu/inc/GpuTelemetry.hpp"    // getGpuTelemetry (RT-safe for single device)
#include "src/gpu/inc/GpuTopology.hpp"     // getGpuTopology (NOT RT-safe, init only)
#include "src/gpu/inc/GpuMemoryStatus.hpp" // getGpuMemoryStatus (NOT RT-safe, init only)
#endif

#include <cstddef>
#include <cstring>
#include <ctime>

#include <algorithm>
#include <new>

#include <fmt/format.h>

namespace system_core {
namespace support {

/* ----------------------------- Constants ----------------------------- */

/// Path to CPU thermal zone 0 temperature (millidegrees Celsius).
/// This is a single file read, RT-safe on all Linux platforms.
static constexpr const char* THERMAL_ZONE0_PATH = "/sys/class/thermal/thermal_zone0/temp";

/// Path to RT throttle count in /proc/sys/kernel/sched_rt_throttled.
/// Not available on all kernels; returns 0 if missing.
static constexpr const char* RT_THROTTLE_PATH = "/proc/sys/kernel/sched_rt_throttled";

/// A thermal zone reading at or below this was not read (the read's fallback).
static constexpr std::int32_t TEMP_UNREAD_MILLI_C = -1000;

/// CLOCK_MONOTONIC in nanoseconds (no system call where the vDSO serves it).
static std::int64_t monotonicNs() noexcept {
  timespec ts{};
  (void)::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

/* ----------------------------- CpuSnapStorage ----------------------------- */

/// Opaque wrapper around seeker::cpu::CpuUtilizationSnapshot: the previous
/// CPU reading, which the next one is a delta from. The collector allocates
/// it at its first CPU reading and is the only thread to touch it.
struct SystemMonitor::CpuSnapStorage {
  seeker::cpu::CpuUtilizationSnapshot snap;
  bool primed{false}; ///< snap is the reading before this one, with no CPU-less request between.
};

/* ----------------------------- Construction ----------------------------- */

SystemMonitor::SystemMonitor() noexcept { lastCoreLoad_.fill(CORE_LOAD_UNREAD); }

SystemMonitor::~SystemMonitor() {
  if (collector_.joinable()) {
    collectStop_.store(true, std::memory_order_release);
    collectWake_.release();
    collector_.join();
  }
}

/* ----------------------------- TPRM Loading ----------------------------- */

system_component::TprmIngest
SystemMonitor::loadTprm(const std::filesystem::path& tprmDir) noexcept {
  using system_component::TprmIngest;
  if (!isRegistered()) {
    return TprmIngest::REJECTED;
  }

  char filename[32];
  std::snprintf(filename, sizeof(filename), "%06x.tprm", fullUid());
  std::filesystem::path tprmPath = tprmDir / filename;

  if (!std::filesystem::exists(tprmPath)) {
    // Optional tprm: defaults + success, so the executive does not warn
    // and a live library reload does not fail on an absent file.
    auto* log = componentLog();
    if (log != nullptr) {
      log->info(label(), "No TPRM found, using defaults");
    }
    return TprmIngest::DEFAULTS;
  }

  SystemMonitorTunableParams loaded{};
  const auto CHECK = system_component::readTprmPayload(tprmPath, fullUid(), loaded,
                                                       &SYSTEM_MONITOR_TUNABLE_PARAMS_LAYOUT_HASH);
  if (CHECK != system_component::TprmPayloadCheck::OK) {
    auto* log = componentLog();
    if (log != nullptr) {
      log->error(label(), system_component::toFaultCode(CHECK),
                 fmt::format("TPRM rejected ({}): {}", system_component::toString(CHECK),
                             tprmPath.string()));
    }
    return TprmIngest::REJECTED;
  }

  // Cache raw TPRM for INSPECT readback
  tunableParams_ = loaded;

  // The payload is taken: what was read or asked for under the old
  // parameters no longer stands (see telemetry()).
  ++configGen_;

  // Unpack into runtime config
  config_.sampleRateHz = loaded.sampleRateHz;

  // CPU domain
  config_.cpu.enabled = (loaded.cpuEnabled != 0);
  config_.cpu.monitoredCoreCount = loaded.monitoredCoreCount;
  const std::uint8_t CORE_COUNT = loaded.monitoredCoreCount > MAX_MONITORED_CORES
                                      ? static_cast<std::uint8_t>(MAX_MONITORED_CORES)
                                      : loaded.monitoredCoreCount;
  for (std::uint8_t i = 0; i < CORE_COUNT; ++i) {
    config_.cpu.monitoredCores[i] = loaded.monitoredCores[i];
  }
  config_.cpu.loadWarnPercent = loaded.cpuLoadWarnPercent;
  config_.cpu.loadCritPercent = loaded.cpuLoadCritPercent;
  config_.cpu.tempWarnC = loaded.cpuTempWarnC;
  config_.cpu.tempCritC = loaded.cpuTempCritC;
  config_.cpu.rtThrottleWarn = loaded.cpuRtThrottleWarn;
  config_.cpu.rtThrottleCrit = loaded.cpuRtThrottleCrit;

  // Memory domain
  config_.memory.enabled = (loaded.memEnabled != 0);
  config_.memory.ramUsedWarnPercent = loaded.memRamWarnPercent;
  config_.memory.ramUsedCritPercent = loaded.memRamCritPercent;
  config_.memory.swapUsedWarnBytes = loaded.memSwapWarnBytes;
  config_.memory.swapUsedCritBytes = loaded.memSwapCritBytes;
  config_.memory.fdUsedWarnPercent = loaded.memFdWarnPercent;
  config_.memory.fdUsedCritPercent = loaded.memFdCritPercent;

  // GPU domain
  config_.gpu.enabled = (loaded.gpuEnabled != 0);
  config_.gpu.deviceIndex = loaded.gpuDeviceIndex;
  config_.gpu.tempWarnC = loaded.gpuTempWarnC;
  config_.gpu.tempCritC = loaded.gpuTempCritC;
  config_.gpu.utilWarnPercent = loaded.gpuUtilWarnPercent;
  config_.gpu.utilCritPercent = loaded.gpuUtilCritPercent;
  config_.gpu.memUsedWarnPercent = loaded.gpuMemWarnPercent;
  config_.gpu.memUsedCritPercent = loaded.gpuMemCritPercent;
  config_.gpu.throttleWarnOnAny = (loaded.gpuThrottleWarnOnAny != 0);

  auto* log = componentLog();
  if (log != nullptr) {
    log->info(label(), fmt::format("TPRM loaded from {}", tprmPath.string()));
  }

  return TprmIngest::LOADED;
}

/* ----------------------------- Lifecycle ----------------------------- */

std::uint8_t SystemMonitor::doInit() noexcept {
  // Register telemetry task
  registerTask<SystemMonitor, &SystemMonitor::telemetry>(
      static_cast<std::uint8_t>(TaskUid::TELEMETRY), this, "telemetry");

  // Register tunable params for INSPECT readback
  registerData(data::DataCategory::TUNABLE_PARAM, "tunableParams", &tunableParams_,
               sizeof(SystemMonitorTunableParams));

  // Register health snapshot as OUTPUT for INSPECT readback.
  // Populated on each telemetry sample cycle.
  registerData(data::DataCategory::OUTPUT, "health", &healthTlm_, sizeof(SysMonHealthTlm));

  // RT grant probe (cold path): can this process actually get a FIFO
  // thread? The executive's own RT config failures log warnings, but a
  // direct probe gives the posture assessment a ground truth plus the
  // errno and rlimit evidence for the denial reason.
  {
    rlimit rl{};
    if (getrlimit(RLIMIT_RTPRIO, &rl) == 0) {
      rlimitRtPrio_ = static_cast<long>(rl.rlim_cur);
    }
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
      sched_param sp{};
      sp.sched_priority = 1;
      (void)pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
      (void)pthread_attr_setschedparam(&attr, &sp);
      (void)pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
      pthread_t th{};
      const int RC = pthread_create(&th, &attr, [](void*) -> void* { return nullptr; }, nullptr);
      if (RC == 0) {
        rtProbeGranted_ = true;
        (void)pthread_join(th, nullptr);
      } else {
        rtProbeErrno_ = RC;
      }
      (void)pthread_attr_destroy(&attr);
    }
  }

  // Capture init-time snapshot (NOT RT-safe, cold path)
  captureKernelSnapshot();
  captureCpuSnapshot();
  captureMemorySnapshot();
  captureGpuSnapshot();

  // Capture initial RT throttle count for delta tracking
  prevRtThrottleCount_ =
      static_cast<std::uint64_t>(seeker::helpers::files::readFileInt64(RT_THROTTLE_PATH, 0));

  // Log the snapshot
  logSnapshot();

  // Start the collector last, once: an init() after reset() finds it running.
  // Without it the task keeps running and reports that it has no reading.
  if (!collector_.joinable()) {
    try {
      // The collector inherits the blocked process signals from this scope.
      const apex::concurrency::WorkerSignalScope SIGNALS;
      collector_ = std::thread([this]() { collectLoop(); });
    } catch (...) {
      auto* log = componentLog();
      if (log != nullptr) {
        log->error(label(), 0, "collector thread not started: no readings will be taken");
      }
    }
  }

  return static_cast<std::uint8_t>(Status::SUCCESS);
}

/* ----------------------------- Init Helpers ----------------------------- */

void SystemMonitor::captureKernelSnapshot() noexcept {
  const auto INFO = seeker::system::getKernelInfo();

  seeker::helpers::strings::copyToFixedArray(snapshot_.kernel.release, INFO.release.data());
  seeker::helpers::strings::copyToFixedArray(snapshot_.kernel.preemptModel, INFO.preemptStr.data());
  snapshot_.kernel.isRtKernel = INFO.isRtKernel();
  snapshot_.kernel.nohzFull = INFO.nohzFull;
  snapshot_.kernel.isolCpus = INFO.isolCpus;

  const auto TIMER_CFG = seeker::timing::getTimerConfig();
  snapshot_.kernel.highResTimers = TIMER_CFG.highResTimersEnabled;
}

void SystemMonitor::captureCpuSnapshot() noexcept {
  const auto CPU_COUNT = seeker::cpu::readCpuCount();
  snapshot_.cpu.coreCount = static_cast<std::uint16_t>(CPU_COUNT.count);

  const auto CPU_INFO = seeker::cpu::readCpuInfo();
  seeker::helpers::strings::copyToFixedArray(snapshot_.cpu.modelName, CPU_INFO.model.data());

  const auto CLOCK = seeker::timing::getClockSource();
  seeker::helpers::strings::copyToFixedArray(snapshot_.cpu.clockSource, CLOCK.current.data());

  const auto RT_SCHED = seeker::system::getRtSchedConfig();
  snapshot_.cpu.rtBandwidthPercent = RT_SCHED.bandwidth.bandwidthPercent();
  snapshot_.cpu.rtBandwidthUnlimited = RT_SCHED.bandwidth.isUnlimited();
}

void SystemMonitor::captureMemorySnapshot() noexcept {
  const auto MEM = seeker::memory::getMemoryStats();
  snapshot_.memory.totalRamBytes = MEM.totalBytes;
  snapshot_.memory.totalSwapBytes = MEM.swapTotalBytes;
  snapshot_.memory.swappiness = MEM.swappiness;
  snapshot_.memory.overcommitMemory = MEM.overcommitMemory;

  const auto LIMITS = seeker::system::getProcessLimits();
  snapshot_.memory.memlockSoftBytes = LIMITS.memlock.soft;
  snapshot_.memory.memlockHardBytes = LIMITS.memlock.hard;
  snapshot_.memory.memlockUnlimited = LIMITS.memlock.unlimited;
  snapshot_.memory.fdSoftLimit = LIMITS.nofile.soft;
  snapshot_.memory.fdHardLimit = LIMITS.nofile.hard;
  snapshot_.memory.canUseRtScheduling = LIMITS.canUseRtScheduling();
}

void SystemMonitor::captureGpuSnapshot() noexcept {
#if COMPAT_NVML_AVAILABLE
  if (!config_.gpu.enabled) {
    return;
  }

  const auto TOPO = seeker::gpu::getGpuTopology();
  if (!TOPO.hasGpu()) {
    snapshot_.gpu.available = false;
    return;
  }

  snapshot_.gpu.available = true;
  const auto& DEV = TOPO.devices[static_cast<std::size_t>(config_.gpu.deviceIndex)];
  seeker::helpers::strings::copyToFixedArray(snapshot_.gpu.deviceName, DEV.name.c_str());
  seeker::helpers::strings::copyToFixedArray(snapshot_.gpu.computeCap,
                                             DEV.computeCapability().c_str());
  snapshot_.gpu.totalMemoryBytes = DEV.totalMemoryBytes;

  const auto TEL = seeker::gpu::getGpuTelemetry(config_.gpu.deviceIndex);
  snapshot_.gpu.shutdownTempC = static_cast<std::int16_t>(TEL.temperatureShutdownC);
  snapshot_.gpu.slowdownTempC = static_cast<std::int16_t>(TEL.temperatureSlowdownC);
#else
  snapshot_.gpu.available = false;
#endif
}

void SystemMonitor::logSnapshot() noexcept {
  auto* log = componentLog();
  if (log == nullptr) {
    return;
  }

  // Kernel
  log->info(label(), fmt::format("Kernel: {} preempt={} rt={}", snapshot_.kernel.release.data(),
                                 snapshot_.kernel.preemptModel.data(),
                                 snapshot_.kernel.isRtKernel ? "yes" : "no"));

  log->info(label(), fmt::format("  nohz_full={} isolcpus={} hrtimers={}",
                                 snapshot_.kernel.nohzFull ? "yes" : "no",
                                 snapshot_.kernel.isolCpus ? "yes" : "no",
                                 snapshot_.kernel.highResTimers ? "yes" : "no"));

  // CPU
  log->info(label(), fmt::format("CPU: {} cores model={} clock={}", snapshot_.cpu.coreCount,
                                 snapshot_.cpu.modelName.data(), snapshot_.cpu.clockSource.data()));

  log->info(label(), fmt::format("  RT bandwidth: {:.1f}%{}", snapshot_.cpu.rtBandwidthPercent,
                                 snapshot_.cpu.rtBandwidthUnlimited ? " (unlimited)" : ""));

  // Memory
  const double RAM_GB =
      static_cast<double>(snapshot_.memory.totalRamBytes) / (1024.0 * 1024.0 * 1024.0);
  log->info(label(),
            fmt::format("Memory: {:.1f}GB swap={}MB swappiness={} overcommit={}", RAM_GB,
                        snapshot_.memory.totalSwapBytes / (static_cast<std::uint64_t>(1024 * 1024)),
                        snapshot_.memory.swappiness, snapshot_.memory.overcommitMemory));

  log->info(label(),
            fmt::format("  memlock={}{} fd_limit={}/{} rt_sched={}",
                        snapshot_.memory.memlockUnlimited ? "unlimited" : "",
                        snapshot_.memory.memlockUnlimited
                            ? ""
                            : fmt::format("{}MB", snapshot_.memory.memlockSoftBytes /
                                                      (static_cast<std::uint64_t>(1024 * 1024)))
                                  .c_str(),
                        snapshot_.memory.fdSoftLimit, snapshot_.memory.fdHardLimit,
                        snapshot_.memory.canUseRtScheduling ? "yes" : "no"));

  // GPU
  if (snapshot_.gpu.available) {
    const double GPU_GB =
        static_cast<double>(snapshot_.gpu.totalMemoryBytes) / (1024.0 * 1024.0 * 1024.0);
    log->info(label(),
              fmt::format("GPU: {} compute={} mem={:.1f}GB shutdown={}C slowdown={}C",
                          snapshot_.gpu.deviceName.data(), snapshot_.gpu.computeCap.data(), GPU_GB,
                          snapshot_.gpu.shutdownTempC, snapshot_.gpu.slowdownTempC));
  } else {
    log->info(label(), "GPU: not available");
  }

  // Monitored cores
  if (config_.cpu.enabled && config_.cpu.monitoredCoreCount > 0) {
    std::string cores;
    for (std::uint8_t i = 0; i < config_.cpu.monitoredCoreCount; ++i) {
      if (i > 0) {
        cores += ',';
      }
      cores += fmt::format("{}", config_.cpu.monitoredCores[i]);
    }
    log->info(label(), fmt::format("Monitoring cores: [{}]", cores));
  }

  // Thresholds summary
  if (config_.cpu.enabled) {
    log->info(label(), fmt::format("CPU thresholds: load={}/{}% temp={}/{}C rtThrottle={}/{}",
                                   config_.cpu.loadWarnPercent, config_.cpu.loadCritPercent,
                                   config_.cpu.tempWarnC, config_.cpu.tempCritC,
                                   config_.cpu.rtThrottleWarn, config_.cpu.rtThrottleCrit));
  }
  if (config_.memory.enabled) {
    log->info(label(),
              fmt::format("Memory thresholds: ram={}/{}% swap={}/{}B fd={}/{}%",
                          config_.memory.ramUsedWarnPercent, config_.memory.ramUsedCritPercent,
                          config_.memory.swapUsedWarnBytes, config_.memory.swapUsedCritBytes,
                          config_.memory.fdUsedWarnPercent, config_.memory.fdUsedCritPercent));
  }
}

/* ----------------------------- Telemetry Task ----------------------------- */

/* ----------------------------- assessHostRequirements ----------------------------- */

void SystemMonitor::assessHostRequirements() noexcept {
  auto* log = componentLog();
  if (registry_ == nullptr || log == nullptr) {
    return;
  }

  // Discover every publisher by the conventional record name and shape;
  // the monitor knows no component identities -- attribution comes from
  // each registry entry's owner fullUid.
  std::size_t publishers = 0;
  log->info(label(), "========== HOST REQUIREMENTS ==========");
  for (const auto& entry : registry_->getAllData()) {
    if (entry.name == nullptr || entry.dataPtr == nullptr ||
        std::strcmp(entry.name, system_component::HOST_REQUIREMENTS_NAME) != 0 ||
        entry.size < sizeof(system_component::HostRequirements)) {
      continue;
    }
    ++publishers;
    system_component::HostRequirements req{};
    std::memcpy(&req, entry.dataPtr, sizeof(req));

    bool anyRtRequest = false;
    std::uint64_t wantedCpus = 0;
    for (std::size_t i = 0; i < req.rowCount && i < system_component::HOST_REQUIREMENTS_ROW_CAP;
         ++i) {
      if (req.rows[i].policy != 0U) {
        anyRtRequest = true;
      }
      wantedCpus |= req.rows[i].affinityMask;
    }

    log->info(label(), fmt::format("publisher {:#08x}: {} Hz, {} task(s), {} group(s), "
                                   "rt-request={}",
                                   entry.fullUid, req.rateHz, req.taskCount, req.rowCount,
                                   anyRtRequest ? "yes" : "no"));

    if (anyRtRequest) {
      if (rtProbeGranted_) {
        log->info(label(), "[PASS] RT policy: host grants FIFO threads");
      } else {
        log->warning(label(), 0,
                     fmt::format("[WARN] RT policy requested but the host denies FIFO "
                                 "(probe errno={}, RLIMIT_RTPRIO={}): threads will run "
                                 "SCHED_OTHER and inherit host load",
                                 rtProbeErrno_, rlimitRtPrio_));
      }
      if (snapshot_.memory.totalSwapBytes > 0) {
        log->warning(label(), 0,
                     fmt::format("[WARN] swap enabled ({} MB) with RT requests: page-out "
                                 "stalls can breach deadlines",
                                 snapshot_.memory.totalSwapBytes / (1024ULL * 1024ULL)));
      } else {
        log->info(label(), "[PASS] swap: disabled");
      }
      if (!snapshot_.cpu.rtBandwidthUnlimited && snapshot_.cpu.rtBandwidthPercent < 100.0) {
        log->info(label(), fmt::format("[INFO] RT bandwidth capped at {:.1f}%: sustained RT "
                                       "load beyond it will throttle",
                                       snapshot_.cpu.rtBandwidthPercent));
      }
    }
    if (wantedCpus != 0 && !snapshot_.kernel.isolCpus) {
      log->warning(label(), 0,
                   fmt::format("[WARN] pinned cores requested (mask {:#x}) but no isolcpus on "
                               "the kernel cmdline: OS tasks share those cores",
                               wantedCpus));
    } else if (wantedCpus != 0) {
      log->info(label(), "[PASS] pinning: isolcpus present for requested cores");
    }
  }
  if (publishers == 0) {
    log->info(label(), "no host-requirements records published; correlation skipped");
  }
  log->info(label(), "=======================================");
}

std::uint8_t SystemMonitor::telemetry() noexcept {
  if (!postureAssessed_) {
    postureAssessed_ = true;
    assessHostRequirements();
  }

  const std::int64_t NOW_NS = monotonicNs();
  const Collect STATE = collectState_.load(std::memory_order_acquire);
  auto* log = componentLog();

  // The configuration changed since the last pass: the values published
  // under the old one are withdrawn until a reading is taken under this one.
  if (publishedGen_ != configGen_) {
    publishedGen_ = configGen_;
    withdrawValues();
  }

  const bool CHECKED = STATE == Collect::READY && requestGen_ == configGen_;
  if (CHECKED) {
    // The collector has handed back a reading asked for under this
    // configuration: check what was asked for.
    withdrawValues();
    if (request_.cpu) {
      checkCpu(request_, sample_);
    }
    if (request_.memory) {
      checkMemory(sample_);
    }
    if (request_.gpu) {
      checkGpu(sample_);
    }
    lastTakenNs_ = sample_.takenNs;
    ++sampleCount_;
    healthTlm_.sampleValid = 1;
  }
  if (STATE == Collect::READY) {
    // A reading asked for under a configuration since replaced is dropped here.
    lateLogged_ = false;
  } else if (STATE == Collect::REQUESTED) {
    ++lateCount_;
    if (!lateLogged_ && log != nullptr) {
      log->warning(label(), 0, "reading not finished by the next pass");
    }
    lateLogged_ = true;
  }

  // Update persistent health snapshot (also used for INSPECT OUTPUT readback).
  const std::uint8_t CORES = static_cast<std::uint8_t>(
      std::min<std::size_t>(config_.cpu.monitoredCoreCount, MAX_MONITORED_CORES));
  healthTlm_.sampleCount = sampleCount_;
  healthTlm_.warnCount = warnCount_;
  healthTlm_.critCount = critCount_;
  healthTlm_.monitoredCoreCount = CORES;
  healthTlm_.cpuTempC = lastCpuTempC_;
  for (std::size_t i = 0; i < MAX_MONITORED_CORES; ++i) {
    healthTlm_.coreLoad[i] = i < CORES ? lastCoreLoad_[i] : 0.0F;
  }
  healthTlm_.ramUsedPercent = lastRamUsedPercent_;
  healthTlm_.fdCount = lastFdCount_;
  if (healthTlm_.sampleValid != 0) {
    const std::int64_t AGE_MS = (NOW_NS - lastTakenNs_) / 1'000'000;
    healthTlm_.sampleAgeMs = static_cast<std::uint32_t>(
        std::clamp<std::int64_t>(AGE_MS, 0, static_cast<std::int64_t>(SAMPLE_AGE_NONE) - 1));
  }

  // Post structured telemetry via interface pipeline (RT-safe, zero-alloc at call site).
  auto* bus = internalBus();
  if (bus != nullptr) {
    const auto PAYLOAD = apex::compat::rospan<std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(&healthTlm_), sizeof(healthTlm_));
    (void)bus->postInternalTelemetry(
        fullUid(), static_cast<std::uint16_t>(SysMonTlmOpcode::HEALTH_SAMPLE), PAYLOAD);
  }

  // Event-level log: periodic summary only (not per-reading).
  if (CHECKED && (sampleCount_ % 10) == 0 && log != nullptr) {
    log->info(label(), fmt::format("samples={} warns={} crits={} late={}", sampleCount_, warnCount_,
                                   critCount_, lateCount_));
  }

  // The pair is the task's unless a request is out: ask for the next reading,
  // under the configuration in force now.
  if (STATE != Collect::REQUESTED) {
    requestGen_ = configGen_;
    request_.cpu = config_.cpu.enabled;
    request_.memory = config_.memory.enabled;
    request_.gpu = config_.gpu.enabled && snapshot_.gpu.available;
    request_.gpuDevice = config_.gpu.deviceIndex;
    request_.coreCount = CORES;
    std::copy_n(config_.cpu.monitoredCores, CORES, request_.cores.begin());
    collectState_.store(Collect::REQUESTED, std::memory_order_release);
    collectWake_.release();
  }

  return 0;
}

/* ----------------------------- Collector Thread ----------------------------- */

void SystemMonitor::collectLoop() noexcept {
  // Off the real-time classes, whatever the thread that ran init() has.
  const sched_param OTHER{};
  (void)pthread_setschedparam(pthread_self(), SCHED_OTHER, &OTHER);
  (void)pthread_setname_np(pthread_self(), "sysmon");

  while (true) {
    collectWake_.acquire();
    if (collectStop_.load(std::memory_order_acquire)) {
      return;
    }

    // One permit is one request, and the pair is this thread's until READY.
    sample_ = Sample{};
    if (request_.cpu) {
      collectCpu(request_, sample_);
    } else if (cpuSnap_ != nullptr) {
      cpuSnap_->primed = false; // The next CPU reading starts from a baseline of its own.
    }
    if (request_.memory) {
      collectMemory(sample_);
    }
    if (request_.gpu) {
      collectGpu(request_, sample_);
    }
    sample_.takenNs = monotonicNs();
    collectState_.store(Collect::READY, std::memory_order_release);
  }
}

void SystemMonitor::collectCpu(const Request& want, Sample& out) noexcept {
  // CPU utilization delta since the previous reading. The first reading
  // after the domain is enabled has no previous one: it sets the baseline
  // and reports no core as read.
  if (cpuSnap_ == nullptr) {
    cpuSnap_.reset(new (std::nothrow) CpuSnapStorage{});
  }
  if (cpuSnap_ != nullptr) {
    const auto NOW = seeker::cpu::getCpuUtilizationSnapshot();
    if (cpuSnap_->primed) {
      const auto DELTA = seeker::cpu::computeUtilizationDelta(cpuSnap_->snap, NOW);
      for (std::size_t i = 0; i < want.coreCount; ++i) {
        const std::uint16_t CORE_IDX = want.cores[i];
        if (CORE_IDX < DELTA.coreCount) {
          out.coreLoad[i] = static_cast<float>(DELTA.perCore[CORE_IDX].active());
          out.coreRead = static_cast<std::uint16_t>(out.coreRead | (1U << i));
        }
      }
    }

    // Store for next delta
    cpuSnap_->snap = NOW;
    cpuSnap_->primed = true;
  }

  out.cpuTempMilliC = seeker::helpers::files::readFileInt(THERMAL_ZONE0_PATH, TEMP_UNREAD_MILLI_C);
  out.rtThrottleCount =
      static_cast<std::uint64_t>(seeker::helpers::files::readFileInt64(RT_THROTTLE_PATH, 0));
}

void SystemMonitor::collectMemory(Sample& out) noexcept {
  const auto MEM = seeker::memory::getMemoryStats();
  out.ramUsedPercent = static_cast<float>(MEM.utilizationPercent());
  out.swapUsedBytes = MEM.swapUsedBytes();

  // Iterates /proc/self/fd; the limit is one getrlimit call.
  out.fdCount = seeker::system::getOpenFdCount();
  out.fdLimit = seeker::system::getFdSoftLimit();
}

void SystemMonitor::collectGpu(const Request& want, Sample& out) noexcept {
#if COMPAT_NVML_AVAILABLE
  const auto TEL = seeker::gpu::getGpuTelemetry(want.gpuDevice);
  out.gpuTempC = static_cast<std::int16_t>(TEL.temperatureC);
  out.gpuUtilPercent = static_cast<float>(TEL.gpuUtilization);
  out.gpuMemUsedPercent = static_cast<float>(TEL.memoryUtilization);
  out.gpuThrottling = TEL.throttleReasons.isThrottling();
  out.gpuThermalThrottle = TEL.throttleReasons.isThermalThrottling();
  out.gpuPowerThrottle = TEL.throttleReasons.isPowerThrottling();
#else
  (void)want;
  (void)out;
#endif
}

/* ----------------------------- Threshold Checks ----------------------------- */

template <class Value, class Limit, class Text>
void SystemMonitor::grade(Value value, Limit warn, Limit crit, const Text& text) noexcept {
  auto* log = componentLog();
  if (value >= crit) {
    ++critCount_;
    if (log != nullptr) {
      log->error(label(), 0, text(crit));
    }
  } else if (value >= warn) {
    ++warnCount_;
    if (log != nullptr) {
      log->warning(label(), 0, text(warn));
    }
  }
}

void SystemMonitor::withdrawValues() noexcept {
  lastCoreLoad_.fill(CORE_LOAD_UNREAD);
  lastCpuTempC_ = -1;
  lastRamUsedPercent_ = 0.0F;
  lastSwapUsedBytes_ = 0;
  lastFdCount_ = 0;
  lastFdUsedPercent_ = 0.0F;
  lastGpuTempC_ = -1;
  lastGpuUtilPercent_ = -1;
  lastGpuMemUsedPercent_ = 0.0F;
  healthTlm_.sampleValid = 0;
  healthTlm_.sampleAgeMs = SAMPLE_AGE_NONE;
}

void SystemMonitor::checkCpu(const Request& asked, const Sample& in) noexcept {
  const auto& cpu = config_.cpu;

  for (std::size_t i = 0; i < asked.coreCount; ++i) {
    if ((in.coreRead & (1U << i)) == 0) {
      continue; // Left at CORE_LOAD_UNREAD.
    }
    const float LOAD = in.coreLoad[i];
    lastCoreLoad_[i] = LOAD;
    grade(LOAD, cpu.loadWarnPercent, cpu.loadCritPercent, [&](float limit) {
      return fmt::format("core {} load {:.1f}% >= {:.0f}%", asked.cores[i], LOAD, limit);
    });
  }

  if (in.cpuTempMilliC > TEMP_UNREAD_MILLI_C) {
    lastCpuTempC_ = static_cast<std::int16_t>(in.cpuTempMilliC / 1000);
    grade(lastCpuTempC_, cpu.tempWarnC, cpu.tempCritC, [&](std::int16_t limit) {
      return fmt::format("CPU temp {}C >= {}C", lastCpuTempC_, limit);
    });
  }

  // RT throttle count delta since the previous reading
  if (in.rtThrottleCount > prevRtThrottleCount_) {
    const std::uint64_t DELTA_THROTTLE = in.rtThrottleCount - prevRtThrottleCount_;
    grade(DELTA_THROTTLE, static_cast<std::uint64_t>(cpu.rtThrottleWarn),
          static_cast<std::uint64_t>(cpu.rtThrottleCrit), [&](std::uint64_t limit) {
            return fmt::format("RT throttle delta {} >= {}", DELTA_THROTTLE, limit);
          });
  }
  prevRtThrottleCount_ = in.rtThrottleCount;
}

void SystemMonitor::checkMemory(const Sample& in) noexcept {
  const auto& mem = config_.memory;

  lastRamUsedPercent_ = in.ramUsedPercent;
  grade(lastRamUsedPercent_, mem.ramUsedWarnPercent, mem.ramUsedCritPercent, [&](float limit) {
    return fmt::format("RAM {:.1f}% >= {:.0f}%", lastRamUsedPercent_, limit);
  });

  lastSwapUsedBytes_ = in.swapUsedBytes;
  grade(lastSwapUsedBytes_, mem.swapUsedWarnBytes, mem.swapUsedCritBytes, [&](std::uint64_t limit) {
    return fmt::format("swap {}B >= {}B", lastSwapUsedBytes_, limit);
  });

  lastFdCount_ = in.fdCount;
  if (in.fdLimit > 0) {
    lastFdUsedPercent_ = static_cast<float>(in.fdCount) / static_cast<float>(in.fdLimit) * 100.0F;
    grade(lastFdUsedPercent_, mem.fdUsedWarnPercent, mem.fdUsedCritPercent, [&](float limit) {
      return fmt::format("FD {}/{} ({:.1f}%) >= {:.0f}%", in.fdCount, in.fdLimit,
                         lastFdUsedPercent_, limit);
    });
  }
}

void SystemMonitor::checkGpu(const Sample& in) noexcept {
#if COMPAT_NVML_AVAILABLE
  const auto& gpu = config_.gpu;

  lastGpuTempC_ = in.gpuTempC;
  lastGpuUtilPercent_ = static_cast<std::int8_t>(in.gpuUtilPercent);
  lastGpuMemUsedPercent_ = in.gpuMemUsedPercent;

  grade(lastGpuTempC_, gpu.tempWarnC, gpu.tempCritC, [&](std::int16_t limit) {
    return fmt::format("GPU temp {}C >= {}C", lastGpuTempC_, limit);
  });
  grade(in.gpuUtilPercent, gpu.utilWarnPercent, gpu.utilCritPercent, [&](float limit) {
    return fmt::format("GPU util {:.0f}% >= {:.0f}%", in.gpuUtilPercent, limit);
  });
  grade(in.gpuMemUsedPercent, gpu.memUsedWarnPercent, gpu.memUsedCritPercent, [&](float limit) {
    return fmt::format("GPU mem {:.0f}% >= {:.0f}%", in.gpuMemUsedPercent, limit);
  });

  if (gpu.throttleWarnOnAny && in.gpuThrottling) {
    ++warnCount_;
    auto* log = componentLog();
    if (log != nullptr) {
      log->warning(label(), 0,
                   fmt::format("GPU throttling (thermal={} power={})",
                               in.gpuThermalThrottle ? "yes" : "no",
                               in.gpuPowerThrottle ? "yes" : "no"));
    }
  }
#else
  (void)in;
#endif
}

/* ----------------------------- Accessors ----------------------------- */

float SystemMonitor::lastCpuLoad(std::size_t monitoredIdx) const noexcept {
  if (monitoredIdx >= MAX_MONITORED_CORES) {
    return 0.0F;
  }
  return lastCoreLoad_[monitoredIdx];
}

} // namespace support
} // namespace system_core
