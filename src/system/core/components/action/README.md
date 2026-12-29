# Action Component

**Namespace:** `system_core::action`, `system_core::data`
**Platform:** Cross-platform (no OS dependencies)
**C++ Standard:** C++23

Runtime action engine for telemetry monitoring, onboard command sequencing,
and event-driven automation. Evaluates watchpoints, fires events, executes
RTS/ATS command sequences, and routes actions to registered components.

---

## Table of Contents

1. [Quick Reference](#1-quick-reference)
2. [Design Principles](#2-design-principles)
3. [Key Features](#3-key-features)
4. [API Reference](#4-api-reference)
5. [Performance](#5-performance)
6. [Requirements](#6-requirements)
7. [Testing](#7-testing)
8. [See Also](#8-see-also)

---

## 1. Quick Reference

| Module               | Purpose                                         | RT-Safe     |
| -------------------- | ----------------------------------------------- | ----------- |
| `ActionComponent`    | Executive-owned lifecycle wrapper               | Partial     |
| `ActionInterface`    | processCycle pipeline (WP/group/seq/action)     | Yes         |
| `DataWatchpoint`     | Telemetry monitoring with computed functions    | Yes         |
| `WatchpointGroup`    | Composite conditions (AND/OR/custom)            | Yes         |
| `DataSequence`       | RTS/ATS command sequence execution              | Yes         |
| `EventNotification`  | Event callbacks and built-in logging            | Yes         |
| `DataAction`         | COMMAND routing and ARM_CONTROL                 | Yes         |
| `SequenceCatalog`    | O(log N) sequence registry with cached binaries | Lookup: Yes |
| `ResourceCatalog`    | WP/group/notification definition registry       | Lookup: Yes |
| `ActionEngineConfig` | Compile-time table sizes                        | N/A         |

### Question-to-Module

| Question                                      | Module                                   |
| --------------------------------------------- | ---------------------------------------- |
| How do I monitor telemetry values?            | `DataWatchpoint`                         |
| How do I compute rate of change or magnitude? | `WatchFunction` (DELTA, RATE, MAGNITUDE) |
| How do I combine multiple conditions?         | `WatchpointGroup`                        |
| How do I run a command sequence on an event?  | `DataSequence` + `SequenceCatalog`       |
| How do I log when a threshold is crossed?     | `EventNotification`                      |
| How do I send a command to another component? | `DataAction` (COMMAND type)              |
| How do I arm/disarm watchpoints at runtime?   | `ARM_CONTROL` action or ground command   |

---

## 2. Design Principles

| Principle            | Implementation                                                        |
| -------------------- | --------------------------------------------------------------------- |
| RT-safe hot path     | processCycle: no allocation, bounded loops, noexcept                  |
| Debounced triggering | One dispatch per excursion after the configured true-evaluation count |
| Delegate wiring      | No virtual dispatch, Delegate<> function pointers                     |
| Configurable scale   | All table sizes via ActionEngineConfig                                |
| Cached loading       | Sequence binaries cached at boot, memcpy at trigger                   |
| Compute pipeline     | raw bytes -> WatchFunction -> predicate -> edge -> event              |

---

## 3. Key Features

### Watchpoint Compute Functions

Pre-process raw telemetry before predicate evaluation:

| Function  | Description                        | Use Case                       |
| --------- | ---------------------------------- | ------------------------------ |
| NONE      | Raw value comparison               | Simple threshold               |
| DELTA     | abs(current - previous)            | Sudden change detection        |
| RATE      | (current - previous) / dt          | Rate of change monitoring      |
| MAGNITUDE | sqrt(sum of squares) across fields | Vector magnitude (accel, gyro) |
| MEAN      | Rolling average over N samples     | Noise filtering                |
| STALE     | Ticks since value last changed     | Stale data detection           |
| CUSTOM    | User delegate returns double       | Arbitrary computation          |

`STALE` and the `CHANGED` predicate compare a datum with the last one the
watchpoint read: the bytes its target names, up to the first eight, and
how many of those there are. A target with a `byteLen` names that many
bytes every time, so only the bytes can differ. A target with `byteLen` 0
names a whole block at whatever length it resolves to, and the length
compared is the capped one: a block of eight bytes and a block of twelve
with the same first eight are the same sample, and a block that shrinks
under eight bytes, or grows from under it, is a change whatever its bytes,
where `CHANGED` is true and the stale count starts over.

What a watchpoint can read depends on how it reads. The byte predicates
(`BIT_SET`, `BIT_CLEAR`, `CHANGED`) read the target's bytes and do not
consult the data type: `CHANGED` on a one-byte block is evaluated
whatever the data type says. A typed comparison (`GT` to `NE`) and every
watch function, `STALE` among them, read a value of the data type, and a
datum shorter than that type is not a sample at all: nothing fires and
the kept sample stays.

```cpp
// Monitor rate of temperature change > 5 deg/s
auto& wp = iface.watchpoints[0];
wp.target = {sensorUid, DataCategory::OUTPUT, 0, 4};
wp.predicate = WatchPredicate::GT;
wp.dataType = WatchDataType::FLOAT32;
wp.function = WatchFunction::RATE;
wp.eventId = 1;
double threshold = 5.0;
std::memcpy(wp.threshold.data(), &threshold, sizeof(double));
wp.armed = true;
```

### Sequence Catalog

256-entry registry with O(log N) lookup and cached binaries:

- Priority preemption (higher takes slot from lower)
- Blocking relationships (directional)
- Mutual exclusion groups (one-at-a-time)
- Abort events (cleanup on preempt/stop/timeout)
- Chaining by sequence ID
- Hot-add via RESCAN_CATALOG

### Step Timing Contract

A step waits `delayCycles` (RTS: relative to the previous step; ATS:
absolute from sequence start), then executes. `timeoutCycles` counts
from step ENTRY, so a timeout at or under the step's own wait would
fire during the delay and kill the step before its action runs --
validation rejects that shape at load (`TIMEOUT_SHORTER_THAN_DELAY`)
rather than half-executing at runtime. Every timeout-policy firing
(ABORT/SKIP/GOTO) raises `WARN_STEP_TIMEOUT` naming the sequence,
step, and policy: a mission sequence dropping steps is never routine.

### Watchpoint Debounce Semantics

A watchpoint dispatches once per excursion of its predicate. With
`minFireCount` 0 the dispatch is the rising edge. With `minFireCount` N
the predicate must hold for N consecutive evaluations (ticks at the
default cadence; `cadenceTicks` stretches each evaluation) before the
one dispatch, after which the watchpoint stays quiet until the predicate
goes false and re-arms it. So 1 is the edge, 3 is "true for three
evaluations in a row", and a signal that flickers never accumulates a
run. `fireCount` on the watchpoint counts its dispatches; a notification's
callback receives that notification's own `invokeCount`. Each
armed watchpoint states its effective semantics in one INFO line at
TPRM load. Accumulating data-target resolve failures raise
`WARN_RESOLVE_FAILURES` (first failure, then every 4096th). Groups
follow the same rule on their combined result; their config row's
`minFireCount` is read and applied.

### TPRM Optionality

A missing tprm is a valid configuration: defaults at INFO, load
reports success. `false` from `loadTprm` is reserved for a file that
exists and fails its checks, which errors at the component and warns
at the executive. This is the fleet-wide convention (Interface,
Action, SystemMonitor, DataTransform, ShmRingBridge, the sim
models); the scheduler is the exception when an application config
is present, because its table declares the tasks the app expects.

### Ground Command Interface (23 opcodes)

| Range         | Commands                                                                                     |
| ------------- | -------------------------------------------------------------------------------------------- |
| 0x0500-0x0506 | Slot-based: LOAD/START/STOP RTS/ATS, ABORT_ALL_RTS                                           |
| 0x0510-0x0515 | ID-based: START/STOP_BY_ID, SET_PRIORITY, SET_BLOCKING, SET_ABORT_EVENT, SET_EXCLUSION_GROUP |
| 0x0520-0x0523 | Catalog/status: RESCAN, GET_CATALOG, GET_STATUS, GET_RUNNING                                 |
| 0x0530-0x0535 | Resources: ACTIVATE/DEACTIVATE WP, GROUP, NOTIFICATION                                       |

GET_RUNNING answers with one byte: the sequences (RTS and ATS) running
when the last engine cycle ended. The component publishes that count
after each cycle, so the reply is a cycle's end state whichever thread
serves the command; the engine's statistics and tables stay with the
thread that cycles them, and reading them from another thread (INSPECT
of the registered statistics block included) is not synchronized.

---

## 4. API Reference

### ActionComponent

| Method                                     | RT-Safe | Description                          |
| ------------------------------------------ | ------- | ------------------------------------ |
| `setResolver(fn, ctx)`                     | Yes     | Wire registry lookup delegate        |
| `setCommandHandler(fn, ctx)`               | Yes     | Wire command routing delegate        |
| `tick(cycle)`                              | Yes     | Run one processCycle                 |
| `iface()`                                  | Yes     | Direct table access                  |
| `stats()`                                  | Yes     | Engine statistics                    |
| `sequencesRunning()`                       | Yes     | Count published when a cycle ends    |
| `loadTprm(dir)`                            | No      | Load boot configuration              |
| `scanCatalog(rtsDir, atsDir)`              | No      | Populate sequence catalog            |
| `startRtsById(id)`                         | Yes     | Catalog lookup + cached load + start |
| `stopRtsById(id)`                          | Yes     | Stop all instances by ID             |
| `loadAtsFromCatalog()`                     | No      | Load ATS entries into slots          |
| `handleCommand(opcode, payload, response)` | Partial | Ground command dispatch              |

### processCycle Pipeline

| Stage                    | Function                | Complexity             |
| ------------------------ | ----------------------- | ---------------------- |
| 1. Evaluate watchpoints  | `evaluateWatchpoints()` | O(WATCHPOINT_COUNT)    |
| 2. Evaluate groups       | `evaluateGroups()`      | O(GROUP_COUNT \* refs) |
| 3. Dispatch events       | `dispatchEvents()`      | O(events \* popcount)  |
| 4. Tick sequences        | `tickSequences()`       | O(SEQUENCE_TABLE_SIZE) |
| 5. Dispatch abort events | `dispatchAbortEvents()` | O(SEQUENCE_TABLE_SIZE) |
| 6. Process actions       | `processActions()`      | O(ACTION_QUEUE_SIZE)   |

### Index Rebuild Functions

| Function                        | When to Call                        | Cost                                            |
| ------------------------------- | ----------------------------------- | ----------------------------------------------- |
| `rebuildWatchpointIndex(iface)` | After WP activate/deactivate        | 72 ns on the Thor, 317 ns on the Pi 4 (128 WPs) |
| `rebuildEventIndex(iface)`      | After notification/sequence changes | O(tables)                                       |

---

## 5. Performance

Figures from the module's benchmark on two aarch64 hosts, measured
2026-12-27 with the GCC 13 release build and glibc's allocator. Each is
the median of the runs, with the lowest and the highest run beside it.
The figures describe those hosts and that build. No figure here is a
budget.

- **Thor**: a Jetson AGX Thor, 14 cores, Linux 6.8, pinned to one core
  with the clocks locked; six runs of 15 repeats.
- **Pi 4**: a Raspberry Pi 4, four Cortex-A72 cores, Linux 6.18, as it
  boots: the `ondemand` governor and nothing pinned; five runs of 15
  repeats.

### Pipeline Throughput

One call of `processCycle()`; the two cascade rows are a pair of calls, one
that resets every watchpoint and one that fires them. The tables are the
default sizes below: 128 watchpoints, 32 groups, 48 sequence slots.

| Scenario                                             | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| ---------------------------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| Empty cycle                                          | 140 ns  | 140 to 141 ns                | 7.1M/s    | 545 ns  | 524 to 619 ns                |
| 128 watchpoints armed, none firing                   | 796 ns  | 788 to 804 ns                | 1.3M/s    | 3.29 us | 3.23 to 3.41 us              |
| 128 watchpoints, 2 groups, 48 sequences, 4 actions   | 954 ns  | 948 to 960 ns                | 1.0M/s    | 4.08 us | 4.00 to 4.23 us              |
| Full tables: 128, 32 groups, 48 sequences, 8 actions | 1.04 us | 1.03 to 1.04 us              | 966K/s    | 4.53 us | 4.49 to 4.73 us              |
| Cascade, reset and fire: 128 WP to 32 grp to 48 seq  | 2.66 us | 2.65 to 2.76 us              | 376K/s    | 11.4 us | 11.1 to 11.5 us              |
| Computed cascade: 16 RATE, 8 MAGNITUDE, 8 DELTA      | 1.42 us | 1.40 to 1.45 us              | 706K/s    | 5.99 us | 5.96 to 6.59 us              |

### Compute Function Cost

One cycle with one armed watchpoint that does not fire, by the
watchpoint's function. After the runs each row checks that the function
computed its value from the datum and that nothing fired.

| Function            | Thor   | Thor, lowest and highest run | Pi 4   | Pi 4, lowest and highest run |
| ------------------- | ------ | ---------------------------- | ------ | ---------------------------- |
| NONE                | 145 ns | 145 to 145 ns                | 573 ns | 539 to 667 ns                |
| DELTA               | 145 ns | 145 to 154 ns                | 557 ns | 534 to 665 ns                |
| RATE                | 145 ns | 145 to 146 ns                | 558 ns | 537 to 655 ns                |
| MEAN                | 146 ns | 146 to 154 ns                | 556 ns | 540 to 674 ns                |
| STALE               | 151 ns | 151 to 159 ns                | 572 ns | 556 to 692 ns                |
| MAGNITUDE (1-field) | 147 ns | 147 to 155 ns                | 569 ns | 545 to 674 ns                |
| MAGNITUDE (3-field) | 150 ns | 150 to 158 ns                | 595 ns | 563 to 685 ns                |
| CUSTOM (delegate)   | 146 ns | 146 to 154 ns                | 562 ns | 540 to 667 ns                |

Most of each figure is the cycle itself: 140 ns of it on the Thor and
545 ns on the Pi with no watchpoint at all. The functions lie within
6 ns of one another on the Thor; on the Pi their differences are
smaller than the spread between runs.

### Catalog and Trigger Latency

| Operation                                  | Thor    | Thor, lowest and highest run | Pi 4    | Pi 4, lowest and highest run |
| ------------------------------------------ | ------- | ---------------------------- | ------- | ---------------------------- |
| Catalog lookup (200 entries)               | 9.2 ns  | 8.9 to 9.6 ns                | 37.8 ns | 37.3 to 37.8 ns              |
| RTS trigger path (200 catalog, 48 running) | 490 ns  | 490 to 492 ns                | 2.55 us | 2.54 to 3.55 us              |
| Abort dispatch (8 pending)                 | 61.6 ns | 61.6 to 61.6 ns              | 206 ns  | 203 to 227 ns                |
| Activate 32 watchpoints                    | 4.64 us | 4.47 to 4.79 us              | 14.9 us | 14.8 to 18.9 us              |
| Deactivate + reactivate 1 WP               | 117 ns  | 117 to 122 ns                | 433 ns  | 419 to 627 ns                |

### Memory Footprint

| Component                             | Size    |
| ------------------------------------- | ------- |
| ActionInterface (full tables)         | ~102 KB |
| Sequence catalog (256 entries)        | ~360 KB |
| Lookup tables (wpId + event bitmasks) | 3.3 KB  |

---

## 6. Requirements

| Requirement       | Details                                                                                               |
| ----------------- | ----------------------------------------------------------------------------------------------------- |
| C++ Standard      | C++23                                                                                                 |
| Dependencies      | `system_core_system_component`, `utilities_concurrency`, `utilities_helpers`, `utilities_time`, `fmt` |
| OS                | None (no OS-specific calls in hot path)                                                               |
| Resolver delegate | Must be set before `init()`                                                                           |
| Configuration     | All sizes via `ActionEngineConfig` (override with `APEX_ACTION_ENGINE_CUSTOM_CONFIG`)                 |

### Default Table Sizes (POSIX)

| Resource         | Count |
| ---------------- | ----- |
| Watchpoints      | 128   |
| Groups           | 32    |
| Notifications    | 128   |
| RTS slots        | 32    |
| ATS slots        | 16    |
| Action queue     | 64    |
| Sequence catalog | 256   |

---

## 7. Testing

### Test Organization

| Directory | Type              | Tests | Runs with `make test` |
| --------- | ----------------- | ----- | --------------------- |
| `utst/`   | Unit tests        | 305   | Yes                   |
| `ptst/`   | Performance tests | 20    | No (manual)           |

### Test Targets

| Target                  | Tests | Description                                                                 |
| ----------------------- | ----- | --------------------------------------------------------------------------- |
| `TestSystemCoreAction`  | 275   | Watchpoints, groups, sequences, notifications, catalogs, computed functions |
| `ActionInterface_PTEST` | 20    | Pipeline throughput, cascade fire, catalog lookup, trigger path             |

---

## 8. See Also

- [system_component](../../infrastructure/system_component/) - CoreComponentBase lifecycle, DataTarget
- [concurrency](../../../../utilities/concurrency/) - Delegate for resolver/command/compute wiring
- [time](../../../../utilities/time/) - TimeProviderDelegate for ATS timing
- [scheduler](../scheduler/) - Scheduler that drives tick() each frame
