# SystemMonitor

**Namespace:** `system_core::support`
**Platform:** Linux (POSIX)
**C++ Standard:** C++23

Runtime system health monitor with configurable threshold alerting across
CPU, memory, and GPU domains.

---

## Table of Contents

1. [Quick Start](#1-quick-start)
2. [Key Features](#2-key-features)
3. [Common Workflows](#3-common-workflows)
4. [API Reference](#4-api-reference)
5. [Requirements](#5-requirements)
6. [Testing](#6-testing)
7. [See Also](#7-see-also)

---

## 1. Quick Start

```cpp
#include "src/system/core/support/system_monitor/inc/SystemMonitor.hpp"

system_core::support::SystemMonitor monitor;

// Override defaults (optional)
system_core::support::SystemMonitorConfig cfg;
cfg.cpu.monitoredCores[0] = 0;
cfg.cpu.monitoredCores[1] = 2;
cfg.cpu.monitoredCoreCount = 2;
cfg.gpu.enabled = false;
monitor.setConfig(cfg);

// Register with executive (executive calls init + schedules telemetry)
executive.registerSupport(&monitor);
```

---

## 2. Key Features

### Two-Phase Monitoring

1. **Init Snapshot** (NOT RT-safe, runs once): Captures static system
   properties -- kernel version, RT config, CPU topology, memory limits,
   GPU info. Logged at startup.

2. **Runtime Telemetry** (periodic task and a collector thread): a thread
   the monitor owns reads per-core CPU utilization, CPU temperature,
   RAM/swap usage, FD count, RT throttle events, and optionally GPU
   telemetry. The scheduled task compares the last finished reading against
   configurable warn/crit thresholds and posts it.

### Readings Are Taken Off the Schedule

Reading procfs, sysfs and NVML takes about a millisecond on a Raspberry Pi 4,
a whole frame at 1 kHz, so the scheduled task does none of it. `init()`
starts a collector thread (named `sysmon`, `SCHED_OTHER`, process signals
blocked) that sleeps until the task asks for a reading and takes one for each
request.

A `telemetry()` pass:

1. takes the reading its previous pass asked for, if the collector has
   finished it, and checks it against the thresholds;
2. posts the health packet, which says whether its values come from a reading
   (`sampleValid`) and how long ago the collector finished it (`sampleAgeMs`);
3. asks for the next reading.

So the values of a pass were read before it: by up to one task period while
the collector keeps up, and `sampleAgeMs` gives the time. The first pass has
none (`sampleValid` 0, `sampleAgeMs` 4294967295). A pass that finds its reading
unfinished checks nothing, adds one to `lateCount()`, posts the previous
values with their greater age and logs one warning for the run of such
passes. If the thread could not be started, `init()` logs an error, every
pass after the first is late, and the monitor reports no reading for as long
as it runs: health monitoring is then off, and the packet and the log say so.
The request and its reading belong to one side at a time, passed through one
atomic word, so a pass never sees part of a reading and never waits for the
collector. The destructor stops and joins the thread, also with a request
out. `init()` after `reset()` keeps the collector it has.

**What a packet's values are.** All the values of a packet with `sampleValid`
1 come from one reading, and `sampleAgeMs` is that reading's age; nothing is
kept from an earlier one. Within it:

| Value                       | Not read is | When                                                                                                                                       |
| --------------------------- | ----------- | ------------------------------------------------------------------------------------------------------------------------------------------ |
| `coreLoad[i]`               | -1          | The core's index is past the host's cores, or the reading is the first since the CPU domain was enabled (the baseline the next is against) |
| `cpuTempC`                  | -1          | The CPU domain is off, or the thermal zone cannot be read                                                                                  |
| `ramUsedPercent`, `fdCount` | 0           | The memory domain is off                                                                                                                   |

`monitoredCoreCount` is the number of configured cores and `coreLoad[i]`
belongs to the i-th of them, read or not; entries past the count are 0. So a
load is a percentage from the second reading of an enabled CPU domain on.

**Across a parameter reload.** A reading is checked, counted and posted only
under the parameters it was asked for. The pass after a reload (or a
`setConfig()` made with the component locked) posts `sampleValid` 0 with every
value at its "not read", and a reading asked for before the change is dropped
when it arrives; the first reading asked for under the new parameters is
checked against them. A reload that is refused, or finds no file, changes
nothing.

### Three Monitoring Domains

| Domain | Metrics                                    | Data Sources                                             |
| ------ | ------------------------------------------ | -------------------------------------------------------- |
| CPU    | Per-core load, temperature, RT throttle    | `/proc/stat`, `/sys/class/thermal/`, `/proc/sys/kernel/` |
| Memory | RAM utilization, swap usage, FD count      | `/proc/meminfo`, `/proc/self/fd`, `getrlimit()`          |
| GPU    | Temperature, utilization, memory, throttle | NVML (CUDA builds only)                                  |

Each domain is independently enabled/disabled via configuration.

### Threshold Alerting

Two severity levels per metric:

- **Warn**: Logs a warning, increments `warnCount()`
- **Crit**: Logs an error, increments `critCount()`

### TPRM Integration

All thresholds are loadable from TPRM binary files, enabling runtime
reconfiguration without recompilation.

### Structured Telemetry

Posts a packed telemetry struct via the internal bus at each pass of the
task. The Interface component wraps these in APROTO for external TCP clients.

---

## 3. Common Workflows

### Standalone Usage (Without Executive)

```cpp
system_core::support::SystemMonitor monitor;
monitor.setInstanceIndex(0);

system_core::support::SystemMonitorConfig cfg;
cfg.cpu.monitoredCores[0] = 0;
cfg.cpu.monitoredCoreCount = 1;
cfg.gpu.enabled = false;
monitor.setConfig(cfg);
monitor.init();

// Periodic passes (call at configured rate). The first asks for a reading;
// each later one checks the reading the pass before it asked for. The first
// CPU reading is the baseline, so the core load comes with the second.
for (int pass = 0; pass < 3; ++pass) {
  monitor.telemetry();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

// Query results
fmt::print("CPU load: {:.1f}%\n", monitor.lastCpuLoad(0));
fmt::print("RAM: {:.1f}%\n", monitor.lastRamUsedPercent());
fmt::print("FDs: {}\n", monitor.lastFdCount());
fmt::print("Warns: {} Crits: {}\n", monitor.warnCount(), monitor.critCount());
```

### Custom Thresholds for RT Systems

```cpp
system_core::support::SystemMonitorConfig cfg;

// Tight CPU thresholds for RT-critical cores
cfg.cpu.loadWarnPercent = 60.0F;
cfg.cpu.loadCritPercent = 80.0F;
cfg.cpu.tempWarnC = 70;
cfg.cpu.tempCritC = 80;

// Any swap usage is critical on RT systems
cfg.memory.swapUsedWarnBytes = 1;
cfg.memory.swapUsedCritBytes = 1;

// FD exhaustion early warning
cfg.memory.fdUsedWarnPercent = 50.0F;
cfg.memory.fdUsedCritPercent = 75.0F;

monitor.setConfig(cfg);
```

### Init Snapshot Inspection

```cpp
monitor.init();
const auto& SNAP = monitor.snapshot();

fmt::print("Kernel: {} RT={}\n",
           SNAP.kernel.release.data(),
           SNAP.kernel.isRtKernel ? "yes" : "no");
fmt::print("CPU: {} cores, clock={}\n",
           SNAP.cpu.coreCount,
           SNAP.cpu.clockSource.data());
fmt::print("RAM: {:.1f} GB\n",
           static_cast<double>(SNAP.memory.totalRamBytes) / (1024.0 * 1024.0 * 1024.0));
```

---

## 4. API Reference

### SystemMonitor

**RT-safe:** the accessors. `init()`, `setConfig()`, `loadTprm()` and `telemetry()`
are NOT RT-safe. A `telemetry()` pass formats and logs a line, which allocates,
on a threshold breach, on a late reading, every tenth reading (the summary) and
on the first pass (the host requirements report). With no line to log it opens
no file and allocates nothing: it reads the clock, copies the reading, posts the
packet and releases a semaphore, which is a futex wake, a system call, while the
collector waits. The file reads are the collector thread's (34 system calls and
about 1 ms a reading on a Raspberry Pi 4 with the CPU and memory domains
enabled, measured when the task made them).

| Method                 | RT-Safe | Description                                  |
| ---------------------- | ------- | -------------------------------------------- |
| `setConfig(cfg)`       | No      | Set thresholds and domain enable flags       |
| `config()`             | Yes     | Get current configuration                    |
| `loadTprm(dir)`        | No      | Load configuration from TPRM binary          |
| `init()`               | No      | Capture system snapshot, allocate state      |
| `telemetry()`          | No      | Check the last reading, post, ask for a next |
| `snapshot()`           | Yes     | Get init-time system snapshot                |
| `warnCount()`          | Yes     | Total warning threshold breaches             |
| `critCount()`          | Yes     | Total critical threshold breaches            |
| `sampleCount()`        | Yes     | Readings the task has checked                |
| `sampleValid()`        | Yes     | Whether the values come from a reading       |
| `sampleAgeMs()`        | Yes     | Time since that reading ended (ms)           |
| `lateCount()`          | Yes     | Passes that found their reading unfinished   |
| `lastCpuLoad(i)`       | Yes     | Per-core CPU load (0-100%, -1 = not read)    |
| `lastCpuTempC()`       | Yes     | CPU temperature (Celsius, -1 = N/A)          |
| `lastRamUsedPercent()` | Yes     | RAM utilization (0-100%, 0 = not read)       |
| `lastSwapUsedBytes()`  | Yes     | Swap usage (bytes)                           |
| `lastFdCount()`        | Yes     | Open file descriptor count (0 = not read)    |
| `lastGpuTempC()`       | Yes     | GPU temperature (Celsius, -1 = N/A)          |
| `lastGpuUtilPercent()` | Yes     | GPU utilization (0-100%, -1 = N/A)           |

### SystemMonitorConfig

**RT-safe:** Yes (pure data structure)

Top-level configuration with per-domain sub-structs:

| Field          | Type             | Default  | Description          |
| -------------- | ---------------- | -------- | -------------------- |
| `sampleRateHz` | float            | 1.0      | Telemetry task rate  |
| `cpu`          | CpuThresholds    | enabled  | CPU domain config    |
| `memory`       | MemoryThresholds | enabled  | Memory domain config |
| `gpu`          | GpuThresholds    | disabled | GPU domain config    |

### SystemMonitorSnapshot

**RT-safe:** Yes (pure data structure, populated once at init)

| Sub-struct | Key Fields                                                               |
| ---------- | ------------------------------------------------------------------------ |
| `kernel`   | release, preemptModel, isRtKernel, nohzFull, isolCpus, highResTimers     |
| `cpu`      | coreCount, modelName, clockSource, rtBandwidthPercent                    |
| `memory`   | totalRamBytes, totalSwapBytes, swappiness, memlockSoftBytes, fdSoftLimit |
| `gpu`      | available, deviceName, computeCap, totalMemoryBytes, shutdownTempC       |

### SysMonHealthTlm

**RT-safe:** Yes (92-byte POD; spec-defined in `apex_data.toml`, generated into `.auto/`)

Telemetry wire format posted via internal bus at each pass. Contains
sample/warn/crit counters, whether the values come from a reading
(`sampleValid`), per-core load, CPU temperature, RAM utilization, FD count
and the time since the reading ended in milliseconds (`sampleAgeMs`). The
task does not look at what the bus returns for the post, and nothing in the
monitor counts a packet the bus did not take.

---

## 5. Requirements

### Dependencies

| Dependency                     | Type               | Purpose                            |
| ------------------------------ | ------------------ | ---------------------------------- |
| `system_core_system_component` | Public             | SupportComponentBase, IComponent   |
| `seeker_cpu`                   | Private            | CPU utilization and topology       |
| `seeker_memory`                | Private            | Memory statistics                  |
| `seeker_system`                | Private            | Kernel info, process limits        |
| `seeker_timing`                | Private            | Clock source, timer config         |
| `seeker_helpers`               | Private            | System file reads                  |
| `seeker_gpu`                   | Private (optional) | GPU telemetry (CUDA builds)        |
| `utilities_concurrency`        | Public             | Semaphore that wakes the collector |
| `utilities_helpers`            | Private            | TPRM binary loading                |
| `fmt`                          | Private            | Log formatting                     |

### Platform

- Linux only (reads `/proc/`, `/sys/`)
- Optional NVIDIA GPU support via NVML (requires CUDA toolkit)

---

## 6. Testing

```bash
# Build
make compose-debug

# Run all tests
make compose-testp

# Run SystemMonitor tests only
docker compose run --rm -T dev-cuda ctest --test-dir build/hosted-x86_64-debug -L support
```

### Test Organization

| Test File               | Tests | Coverage                            |
| ----------------------- | ----- | ----------------------------------- |
| SystemMonitor_uTest.cpp | 37    | CPU/memory/threshold/accessor paths |

Tests run on the host and exercise real `/proc` and `/sys` reads. They
verify invariants (core count > 0, load in 0-100%) rather than exact values.
The collector is covered at its first pass, late, absent and stopped with a
request out; a parameter reload with a reading finished, with a request out,
with the cores reordered and when refused; the reported age against a known
wait; and `init()` after `reset()`. GPU paths are not covered (requires
NVIDIA hardware).

---

## 7. See Also

- `src/system/core/infrastructure/system_component/` - SupportComponentBase
- `src/system/core/executive/posix/` - ApexExecutive (registers and schedules monitor)
- `src/system/core/infrastructure/protocols/aproto/` - APROTO telemetry transport
