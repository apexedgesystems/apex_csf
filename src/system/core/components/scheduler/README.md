# Scheduler Library

**Namespace:** `system_core::scheduler`
**Platform:** Linux (POSIX), bare-metal MCU (McuScheduler)
**C++ Standard:** C++23

RT-friendly task scheduling with scheduler-owned configuration, N/D frequency decimation, and support for single-threaded, multi-threaded, and bare-metal execution models.

---

## Table of Contents

1. [Quick Reference](#1-quick-reference)
2. [When to Use](#2-when-to-use)
3. [Performance](#3-performance)
4. [Architecture](#4-architecture)
5. [Key Features](#5-key-features)
6. [API Reference](#6-api-reference)
7. [Usage Examples](#7-usage-examples)
8. [Requirements](#8-requirements)
9. [Testing](#9-testing)
10. [See Also](#10-see-also)

---

## 1. Quick Reference

| Component               | Purpose                                 | RT-Safe |
| ----------------------- | --------------------------------------- | ------- |
| `IScheduler`            | Pure virtual scheduler interface        | Yes     |
| `SchedulerBase`         | Abstract scheduler with task management | Partial |
| `SchedulerSingleThread` | Sequential execution                    | Partial |
| `SchedulerMultiThread`  | Parallel execution with ThreadPool      | Partial |
| `McuScheduler<N>`       | Static-table scheduler for MCUs         | Partial |
| `TaskConfig`            | Scheduling configuration (POD)          | Yes     |
| `TaskEntry`             | Task + config + runtime state           | Yes     |
| `SequenceGroup`         | Phase-based task sequencing             | Partial |
| `TaskBuilder`           | Delegate binding helpers                | Yes     |
| `Status`                | Typed status codes                      | Yes     |

`Partial` marks a component whose operations differ: the
[RT-Safety Summary](#rt-safety-summary) gives each operation's conditions,
including the sequencing helpers `waitForPhase()` and `advancePhase()`.

### Quick Example

```cpp
#include "src/system/core/components/scheduler/posix/inc/SchedulerSingleThread.hpp"
#include "src/system/core/infrastructure/schedulable/inc/TaskBuilder.hpp"

using system_core::scheduler::SchedulerSingleThread;
using system_core::scheduler::TaskConfig;
using system_core::schedulable::SchedulableTask;
using system_core::schedulable::bindMember;

struct SensorReader {
  std::uint8_t read() noexcept { return 0; }
};

SensorReader sensor;
auto delegate = bindMember<SensorReader, &SensorReader::read>(&sensor);
SchedulableTask task(delegate, "sensor_read");

SchedulerSingleThread scheduler(nullptr, 1000, "/tmp/logs");
TaskConfig config(100, 1, 0, PRIORITY_HIGH);
scheduler.addTask(task, config);
scheduler.init();
scheduler.executeTasksOnTickSingle(0);
```

---

## 2. When to Use

| Scenario                                     | Use This Library?                              |
| -------------------------------------------- | ---------------------------------------------- |
| Deterministic single-threaded task execution | Yes -- `SchedulerSingleThread`                 |
| Parallel task execution with thread pools    | Yes -- `SchedulerMultiThread`                  |
| Bare-metal MCU scheduling (no heap)          | Yes -- `McuScheduler<N>`                       |
| N/D task rates with phase offsets            | Yes -- `TaskConfig` with freqN/freqD/offset    |
| Intra-frame task ordering dependencies       | Yes -- `SequenceGroup` with phase-based waits  |
| TPRM-based runtime task configuration        | Yes -- `SchedulerData` with SDAT binary export |
| Simple timer/callback scheduling             | No -- use OS timer APIs directly               |

**Design intent:** Tasks are minimal executables; the scheduler owns all configuration. Two execution modes (sequential, parallel) share a common base. The MCU variant provides zero-heap scheduling for MCU targets with static task tables.

---

## 3. Performance

Measured on x86_64 (clang-21, -O2), Docker container, 15 repeats per data point, 10000 cycles.

### Single-Threaded Execution

| Operation             | Median (us) | Calls/s | CV%  |
| --------------------- | ----------- | ------- | ---- |
| Empty tick overhead   | 0.015       | 67.6M   | 4.7% |
| 100 tasks, no work    | 2.260       | 442.5K  | 8.5% |
| 100 tasks, light work | 26.434      | 37.8K   | 1.9% |
| 1000 tasks, execute   | 8.749       | 114.3K  | 1.0% |

### Multi-Threaded Execution

| Operation             | Median (us) | Calls/s | CV%  |
| --------------------- | ----------- | ------- | ---- |
| Empty tick overhead   | 0.047       | 21.3M   | 4.8% |
| 100 tasks, dispatch   | 379.3       | 2.6K    | 4.9% |
| 100 tasks, light work | 381.0       | 2.6K    | 4.9% |
| 1000 tasks, scaling   | 1443.4      | 693     | 1.7% |
| Concurrent stress     | 1467.2      | 682     | 1.1% |

### Sequencing Overhead

| Operation                                     | Median (us) | Calls/s | CV%  |
| --------------------------------------------- | ----------- | ------- | ---- |
| `waitForPhase` (fast path)                    | 0.002       | 454.5M  | 6.5% |
| `advancePhase`                                | 0.007       | 135.1M  | 2.3% |
| `advancePhase`, another group's waiter asleep | 0.088       | 11.4M   | 3.5% |
| `waitForPhase` (spin/park path)               | 78.158      | 12.8K   | 1.9% |
| Chain4 minimal work                           | 213.0       | 4.7K    | 1.4% |
| Pool dispatch latency                         | 1.950       | 512.8K  | 3.2% |

Dispatch pools are lock-free (Vyukov MPMC ring + waiter-gated futex
wake): the tick thread's enqueue is a CAS push with no mutex and no
syscall unless a worker is parked.

### McuScheduler Execution

| Operation                     | Median (us) | Calls/s | CV%   |
| ----------------------------- | ----------- | ------- | ----- |
| Empty tick (0 tasks)          | 0.009       | 116.3M  | 5.8%  |
| 8 noop tasks                  | 0.051       | 19.5M   | 0.8%  |
| 32 noop tasks                 | 0.191       | 5.2M    | 37.1% |
| 8 tasks, light work (spin=64) | 0.798       | 1.3M    | 1.3%  |
| 16 tasks, mixed rate groups   | 0.093       | 10.7M   | 3.6%  |
| addTask x32                   | 0.221       | 4.5M    | 2.9%  |
| init (sort 32 tasks)          | 0.322       | 3.1M    | 1.8%  |

### Profiler Analysis (gperftools)

**MCU AllTests (184 samples):**

| Function                      | Self-Time | Type                        |
| ----------------------------- | --------- | --------------------------- |
| `mcuTaskThunk` (user payload) | 43.5%     | CPU-bound (task execution)  |
| `addTask`                     | 20.7%     | CPU-bound (array insertion) |
| `shouldExecute`               | 14.7%     | CPU-bound (modulus check)   |
| `McuScheduler` (constructor)  | 6.5%      | CPU-bound (array zeroing)   |
| `tick`                        | 6.0%      | CPU-bound (iteration loop)  |
| `sortTasksByPriority`         | 2.7%      | CPU-bound (insertion sort)  |

**ST TaskCountScaling/1000 (8410 samples):**

| Function                   | Self-Time | Type                              |
| -------------------------- | --------- | --------------------------------- |
| `SchedulableTask::execute` | 29.9%     | CPU-bound (delegate dispatch)     |
| `executeTasksOnTickSingle` | 20.1%     | CPU-bound (task iteration loop)   |
| `taskThunk`                | 13.3%     | CPU-bound (thunk indirection)     |
| `DelegateU8::operator()`   | 11.3%     | CPU-bound (function pointer call) |
| `TaskEntry::shouldRun`     | 8.3%      | CPU-bound (frequency check)       |

**MT AddTaskWarmCost (14856 samples):**

| Function                      | Self-Time | Type                                 |
| ----------------------------- | --------- | ------------------------------------ |
| `SchedulerBase::addTask`      | 13.5%     | CPU-bound (collision check + insert) |
| `std::vector::empty`          | 5.3%      | CPU-bound (vector bookkeeping)       |
| `std::vector::back`           | 3.3%      | CPU-bound (element access)           |
| `SchedulerBase::addTask::$_1` | 2.6%      | CPU-bound (lambda in addTask)        |

### Memory Footprint

| Component               | Stack                                | Heap                        |
| ----------------------- | ------------------------------------ | --------------------------- |
| `SchedulerSingleThread` | ~512B (base + log ptr)               | Vector storage for entries  |
| `SchedulerMultiThread`  | ~640B (base + pool ptr)              | ThreadPool + vector storage |
| `McuScheduler<32>`      | ~416B (32 \* 12B entries + counters) | 0                           |
| `TaskEntry`             | 64B                                  | 0                           |
| `TaskConfig`            | 12B                                  | 0                           |
| `SequenceGroup`         | 32B + atomic counter                 | 0                           |

---

## 4. Architecture

### Design Philosophy

**Tasks are minimal, scheduler owns configuration.**

| Component               | Responsibility                                            |
| ----------------------- | --------------------------------------------------------- |
| `IScheduler`            | Pure virtual interface (tick, taskCount, fundamentalFreq) |
| `SchedulerBase`         | Schedule geometry, task management, TPRM loading          |
| `SchedulerSingleThread` | Sequential execution, deterministic order                 |
| `SchedulerMultiThread`  | Parallel execution with ThreadPool                        |
| `McuScheduler<N>`       | Static task table, no heap, MCU targets                   |

This separation enables:

- Scheduler-side optimization without touching tasks
- No allocation on the prepared dispatch path of a release build (see the
  RT-Safety Summary for the conditions)
- Single source of truth for scheduling metadata
- Same IScheduler interface for Linux and MCU targets

### Library Structure

| Directory | Library                 | Purpose                            |
| --------- | ----------------------- | ---------------------------------- |
| `base/`   | `scheduler_base`        | IScheduler interface (header-only) |
| `posix/`  | `system_core_scheduler` | Full implementation (SHARED)       |
| `mcu/`    | `scheduler_mcu`         | MCU implementation (header-only)   |

### File Organization

| File                        | Component               | Purpose                                 |
| --------------------------- | ----------------------- | --------------------------------------- |
| `IScheduler.hpp`            | `IScheduler`            | Pure virtual scheduler interface        |
| `SchedulerBase.hpp`         | `SchedulerBase`         | Abstract scheduler with task management |
| `SchedulerSingleThread.hpp` | `SchedulerSingleThread` | Sequential execution                    |
| `SchedulerMultiThread.hpp`  | `SchedulerMultiThread`  | Parallel execution                      |
| `McuScheduler.hpp`          | `McuScheduler<N>`       | Static-table MCU scheduler              |
| `SchedulerData.hpp`         | `SchedulerTaskEntry`    | Packed 15-byte task config for TPRM     |
| `SchedulerStatus.hpp`       | `Status`                | Typed status codes                      |
| `SchedulerExport.hpp`       | SDAT export             | Binary schedule database export         |
| `TaskConfig.hpp`            | `TaskConfig`            | Scheduling configuration (POD)          |
| `TaskCtxPool.hpp`           | `TaskCtxPool`           | Context pool for parallel execution     |
| `SchedulerWaitPolicy.hpp`   | `WaitPolicy`            | Thread wait strategies                  |

### RT-Safety Summary

| Operation                                             | RT-Safe | Notes                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| ----------------------------------------------------- | ------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `task.execute()`                                      | Depends | Direct delegate call (~5-10ns); the task's body carries its own contract                                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| `TaskCadence::due()`, `McuScheduler::shouldExecute()` | Yes     | The inline run-this-tick check: one comparison on POSIX, integer arithmetic on MCU                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `executeTasksOnTickSingle()`                          | Depends | Visits the tick's tasks in order; bounded if each task is. A task that returns an error or throws makes the caller format a log message                                                                                                                                                                                                                                                                                                                                                                                                |
| `executeTasksOnTickMulti()`                           | Depends | Release build, every task dispatched, no error reported: no heap allocation and no scheduler mutex; the pool enqueue has no per-caller retry bound and may issue a futex wake. A debug build may allocate a task context when the preallocated pool is exhausted. A reported task error is collected under a mutex, and an error, an overrun or a dropped dispatch makes the caller format a log message                                                                                                                               |
| `scheduler.addTask()`                                 | No      | Vector growth possible                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `scheduler.init()`                                    | No      | Log creation, allocations                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| `waitForPhase()`                                      | No      | Returns at once only when the phase has already arrived. Otherwise it spins on a time budget (20 us from its first clock read, looked at once a round), then sleeps until the predecessor advances the phase or an abort is notified, sleeping again after a wake that finds the phase not yet arrived: there is no deadline. A sleep is one futex wait on Linux with the futex enabled, with no yield of the CPU ahead of it; elsewhere it is the library's atomic wait where the target has one, a spin with yields where it has not |
| `advancePhase()`                                      | Depends | A compare-and-swap loop with no per-caller retry bound, then one load of the process's count of sleeping waiters. While that count is not zero it wakes every sleeper on the counter: a futex wake on Linux, the library's notify elsewhere                                                                                                                                                                                                                                                                                            |
| `McuScheduler::tick()`                                | Depends | No heap; O(n) over the registered tasks, plus each task's own work                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |

---

### Preflight & Observability

| Surface           | Opcode / OUTPUT                                                    | Purpose                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| ----------------- | ------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Table feasibility | `RUN_PREFLIGHT` 0x0104 / `GET_PREFLIGHT` 0x0105 / `tablePreflight` | Static verdicts at load: missing pools (FAIL), dispatch burst (WARN + evidence), chain dispatch-order liveness (FAIL), chain shape (WARN: as many waiting tasks on one instant as the pool has workers), tasks the table sequences and their component does not (FAIL). Tasks are counted together only on the cycles they share: a slot that holds tasks paced over several seconds is taken second by second over the span their paces repeat after, within a fixed budget; a slot past the budget is taken with every task due, reported as an upper bound, and an order hazard seen only there is a WARN. The hazard counts stop at 255; a verdict does not depend on its count |
| Task census       | `RUN_TASK_CENSUS` 0x0102 / `GET_TASK_CENSUS` 0x0103 / `taskCensus` | Pre-clock execution pass: cold first-run vs steady cost per task against its period budget; strictly refused after ticks start (`--task-census` runs it at executive startup)                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| Runtime stats     | `GET_TASK_STATS` 0x0101 / `taskStats`                              | Per-task last/max runtime, overruns, deadline violations                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| Requirements      | `GET_REQUIREMENTS` 0x0106 / `requirements`                         | Declared host needs per pool: policy, priority, affinity mask, workers -- consumers correlate host posture against these                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| Health            | `GET_HEALTH` 0x0100 / `health`                                     | Aggregate scheduler health snapshot                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |

All surfaces ride the generic component command path and the registry;
no consumer is privileged. Hard-RT FATALs name their violating task,
and frame-loss events list the tasks in flight when cycles fall behind.

The frame-loss list is read on the clock thread while the thread that
dispatches may be changing the table (a table reload, a component's
tasks rebound to a replacement, a task added). `inFlightSummary()` reads
under a `TableRead`, which never blocks: a change waits for the reads
already begun, and a read that arrives during a change returns
`unavailable (task table changing)` without touching the entries. Any
other reader of `entries()` off the dispatching thread takes a
`TableRead` the same way.

### Deadline Semantics

The deadline base is **dispatch time**: `markDispatched` stamps the
tick's dispatch-decision time (one clock read per tick, shared by
every same-tick dispatch), so queue wait charges to the task. The
shared base makes the producer path's timing cost independent of
table size. A task counts as violating
its period when it is still running (queued or executing) at its next
scheduled dispatch. This is deliberate -- from the frame's
perspective, work that has not finished by its next period is late
regardless of whether the delay was queueing or execution -- and the
preflight surfaces make the distinction visible instead of silent:
the dispatch-burst analysis shows where queue pressure concentrates,
and the task census separates first-run cost from steady state.

Skip-on-busy is currently a scheduler-wide mode; per-task skip policy
from the table is a known follow-on (it requires a task-table format
extension).

## 5. Key Features

### Task Rates

A task runs at `freqN / freqD` Hz on a fundamental of `Hz` ticks per
second: `N` times in every `D` seconds, run `k` on tick
`offset + floor(k * Hz * D / N)`, counted from the first tick ever
dispatched. Successive runs are `floor(Hz * D / N)` ticks apart, or one
more, so the count per `D` seconds is exact and the spacing is uneven
by at most one tick when the rate does not land on whole ticks. Such a
rate is admitted with a warning in the scheduler log that names the
spacing; the shipped configs all use whole-tick rates.

```cpp
// 1000 Hz fundamental
scheduler.addTask(task, 100, 1);      // 100 Hz: every 10th tick
scheduler.addTask(task, 50, 1);       // 50 Hz: every 20th tick
scheduler.addTask(task, 100, 2);      // 50 Hz as well: 100 runs every 2 s
scheduler.addTask(task, 100, 3);      // 33.3 Hz: 100 runs every 3 s, every 30th tick
scheduler.addTask(task, 1, 4, 150);   // 0.25 Hz: ticks 150, 4150, 8150, ...

// 100 Hz fundamental
scheduler.addTask(task, 30, 1);       // 30 Hz: 30 runs a second, spaced 3, 3, 4 ticks (warned)
scheduler.addTask(task, 2, 4);        // 0.5 Hz: every 200 ticks
```

Refused, with the row named in the log: a zero numerator or
denominator, a rate above the fundamental (`N > Hz * D`), and an offset
at or beyond the first period (`offset * N >= Hz * D`). A refused row in
a config is skipped and the boot continues without it.

Limits: the fastest task rate is the fundamental; the slowest is
`1 / 65535` Hz, one run every 65,535 s (18 h 12 min 15 s), which at
1000 Hz is a period of 65,535,000 ticks; the offset is a 16-bit tick
count, so a phase deeper than 65,535 ticks into a longer period cannot
be expressed. The budget a run is measured against (`periodNs`, the
overrun and census figures) is the shortest gap to the task's next run.

A task added or reloaded while the clock is running keeps the phase it
would have had from the first tick: a 1 Hz task at offset 30 runs on
cycles 30, 130, 230, ... whichever cycle it arrived on.

### Zero-Allocation Delegate Pattern

Task callables use `DelegateU8` (function pointer + context), so invoking one
allocates nothing; what the callable does carries its own contract:

```cpp
// Member function binding (zero-cost abstraction)
auto delegate = bindMember<MyClass, &MyClass::process>(&instance);

// Stateless lambda binding
auto delegate = bindLambda([]() -> std::uint8_t { return 0; });

// Free function binding
auto delegate = bindFreeFunction(&myFunction);
```

### Scheduler-Owned Configuration

All task configuration lives in `TaskConfig`:

```cpp
TaskConfig config(
    100,              // freqN: frequency numerator
    1,                // freqD: frequency denominator (>=1)
    0,                // offset: tick offset
    PRIORITY_HIGH,    // priority: logical priority [-128, 127]
    0                 // poolId: thread pool ID (multi-threaded only)
);
```

Thread affinity and scheduling policy are configured at pool level (`PoolConfig`), not per-task.

### Phase-Based Sequencing

For intra-frame task ordering, use `SequenceGroup`:

```cpp
SequenceGroup seq(4);

seq.addTask(taskPre1, 1);  // Phase 1 - runs first
seq.addTask(taskPre2, 1);  // Phase 1 - parallel with pre1
seq.addTask(taskStep, 3);  // Phase 3 - waits for phase 1+2
seq.addTask(taskPost, 4);  // Phase 4 - runs after step

TaskConfig cfg(100, 1, 0);
scheduler.addTask(taskPre1, cfg, &seq);
scheduler.addTask(taskPre2, cfg, &seq);
scheduler.addTask(taskStep, cfg, &seq);
scheduler.addTask(taskPost, cfg, &seq);
```

Phases are an order. The scheduler places each task among the tasks of its group that it dispatches on the same tick, so the numbers only have to sort: counting tasks as above (two at phase 1, the next at 3) and numbering 1, 2, 3 come to the same thing.

The tasks of a group may run at different rates. A 100 Hz step and a 1 Hz report at a later phase share a tick once a second; on that tick the report waits for the step, and on the others the step runs alone and waits for nothing. A task whose earlier phases are not dispatched on its tick (another rate, another offset, skipped while busy) does not wait for them.

The same holds for a task its pool refuses (no free context, or the pool's ring rejecting it): it is a counted drop, and the tasks of its group that were handed over neither wait for it nor count it. A sequenced task is handed to its pool with its wait already set: one more than the tasks of its group at earlier phases that their pools accepted on the tick. A group's tasks are handed over in ascending phase order, where they sit on the slot when the table passes the order preflight and after the slot's other tasks when it does not, so every earlier phase has been accepted or refused before a later one goes out and no worker waits to learn its place. The scheduler sets the group's counter to 1 when it dispatches the group and each task advances it once on completing; between ticks it holds one more than the number of tasks the last tick ran.

A group still running from an earlier tick is not dispatched again. While any of its tasks is running or waiting, the tasks of the group due on a tick are skipped and counted (`totalSkipCount()`, a warning per skip), in every real-time mode and whether or not busy tasks are otherwise skipped: a task dispatched into a group that is mid-count would be counted with the unfinished tick. A task that is itself still running also raises the period violation as before.

### McuScheduler for MCUs

Zero-heap scheduler with compile-time-sized task table:

```cpp
using system_core::scheduler::mcu::McuScheduler;

// 8-task table, uint32_t counter (for 8-bit MCUs)
McuScheduler<8, uint32_t> sched(100);  // 100 Hz

sched.addTask({myTask, &ctx, 1, 1, 0, 0, 1});   // 100 Hz
sched.addTask({slowTask, &ctx, 1, 10, 0, 0, 2}); // 10 Hz
sched.init();

while (running) {
  tickSource.waitForNextTick();
  sched.tick();
}
```

Each `McuTaskEntry` is 12 bytes. `McuScheduler<32>` uses 384 bytes of SRAM.

### Schedule Database Export

Export scheduler state to SDAT binary format for offline analysis:

```cpp
scheduler.init();
auto status = scheduler.exportSchedule("/path/to/db/");
// Creates: /path/to/db/schedule.sdat
```

### Dedicated Component Log

Scheduler creates a dedicated log at `logs/scheduler.log`:

```cpp
SchedulerSingleThread scheduler(sysLog, 1000, logDir);
scheduler.init();  // Creates scheduler.log with schedule layout
```

---

## 6. API Reference

### 6.1 IScheduler

| Method              | Purpose                        |
| ------------------- | ------------------------------ |
| `tick()`            | Execute one scheduler tick     |
| `tickCount()`       | Get current tick count         |
| `taskCount()`       | Get number of registered tasks |
| `fundamentalFreq()` | Get fundamental frequency (Hz) |

### 6.2 SchedulerBase

| Method                                | Purpose                   |
| ------------------------------------- | ------------------------- |
| `addTask(task, config)`               | Add task with TaskConfig  |
| `addTask(task, config, seq)`          | Add task with sequencing  |
| `addTask(task, freqN, freqD, offset)` | Add task with params      |
| `getEntry(task)`                      | Get TaskEntry for a task  |
| `fundamentalFreq()`                   | Get fundamental frequency |
| `schedStatus()`                       | Get typed status          |

### 6.3 Scheduler Implementations

| Class                   | Execution Model                                              |
| ----------------------- | ------------------------------------------------------------ |
| `SchedulerSingleThread` | `executeTasksOnTickSingle(tick)` - sequential, deterministic |
| `SchedulerMultiThread`  | `executeTasksOnTickMulti(tick)` - parallel with ThreadPool   |

### 6.4 TaskConfig

| Field/Method     | Purpose                         |
| ---------------- | ------------------------------- |
| `freqN`, `freqD` | Frequency numerator/denominator |
| `offset`         | Tick offset within period       |
| `priority`       | Logical priority [-128, 127]    |
| `poolId`         | Thread pool ID (0 = default)    |
| `frequency()`    | Computed frequency (N/D)        |

### 6.5 TaskEntry

| Field/Method    | Purpose                                          |
| --------------- | ------------------------------------------------ |
| `task`          | Non-owning pointer to SchedulableTask            |
| `config`        | TaskConfig for this task                         |
| `holdCtr`       | Frequency decimation counter                     |
| `seqCounter`    | Shared sequencing counter (null = no sequencing) |
| `seqPhase`      | Registered phase: the task's place in its group  |
| `seqMaxPhase`   | The group's registered maximum phase             |
| `shouldRun()`   | Check if task runs this tick                     |
| `isSequenced()` | Check if task has sequencing                     |
| `resetHold()`   | Reset decimation counter                         |

### 6.6 SequenceGroup

| Method                    | Purpose                                   |
| ------------------------- | ----------------------------------------- |
| `SequenceGroup(maxPhase)` | Construct with max phase count            |
| `addTask(task, phase)`    | Register task at phase                    |
| `getSeqInfo(task)`        | Get SeqInfo for task                      |
| `counter()`               | Pointer to the group-owned atomic counter |
| `maxPhase()`              | Get max phase number                      |
| `reset()`                 | Reset counter to phase 1                  |

Helper functions:

| Function                              | Purpose                                     |
| ------------------------------------- | ------------------------------------------- |
| `waitForPhase(counter, phase, abort)` | Wait until counter >= phase; false on abort |
| `advancePhase(counter, maxPhase)`     | Increment counter, wake sleeping waiters    |
| `wakeWaiters(counter)`                | Wake sleepers after a change made directly  |

### 6.7 TaskBuilder Helpers

| Function                  | Purpose                           |
| ------------------------- | --------------------------------- |
| `bindMember<T, &T::fn>()` | Zero-cost member function binding |
| `bindLambda()`            | Stateless lambda binding          |
| `bindFreeFunction()`      | C-style function binding          |

### 6.8 McuScheduler

| Method                 | Purpose                    |
| ---------------------- | -------------------------- |
| `McuScheduler(freqHz)` | Construct with frequency   |
| `addTask(entry)`       | Add task to static table   |
| `tick()`               | Execute one scheduler tick |
| `taskCount()`          | Get registered task count  |
| `maxTasks()`           | Get compile-time capacity  |
| `task(idx)`            | Get task entry by index    |
| `clearTasks()`         | Remove all tasks           |

### 6.9 Priority Constants

```cpp
PRIORITY_LOWEST   // -128
PRIORITY_LOW      // -64
PRIORITY_NORMAL   // 0
PRIORITY_HIGH     // 63
PRIORITY_HIGHEST  // 127
```

### 6.10 Status Codes

| Status                      | Meaning                   |
| --------------------------- | ------------------------- |
| `SUCCESS`                   | Operation succeeded       |
| `ERROR_NOT_INITIALIZED`     | Scheduler not initialized |
| `ERROR_ALREADY_INITIALIZED` | Duplicate init() call     |
| `ERROR_NULL_TASK`           | Null task pointer         |
| `ERROR_CAPACITY_EXCEEDED`   | Max tasks reached         |
| `ERROR_DUPLICATE_TASK`      | Task already registered   |

---

## 7. Usage Examples

### 7.1 Single-Threaded Execution

```cpp
SchedulerSingleThread scheduler(sysLog, 1000, logDir);

TaskConfig cfg100Hz(100, 1, 0, PRIORITY_HIGH);
TaskConfig cfg50Hz(50, 1, 0);
scheduler.addTask(sensorTask, cfg100Hz);
scheduler.addTask(logTask, cfg50Hz);

scheduler.init();
scheduler.executeTasksOnTickSingle(tick);
```

### 7.2 Multi-Threaded Execution

```cpp
SchedulerMultiThread scheduler(sysLog, 1000, logDir);

scheduler.addTask(task1, 100, 1);
scheduler.addTask(task2, 100, 1);
scheduler.addTask(task3, 100, 1);

scheduler.init();
scheduler.executeTasksOnTickMulti(tick);
```

### 7.3 Schedule Geometry

```cpp
// Fundamental: 1000 Hz, task: 100 Hz
// run k on tick offset + floor(k * 1000 * 1 / 100) = offset + 10 k
// Task runs at ticks: 0, 10, 20, 30, ...

// With offset = 5
// Task runs at ticks: 5, 15, 25, 35, ...
scheduler.addTask(task, 100, 1, 5);

// 100/2: 100 runs every 2 s, floor(k * 2000 / 100) = 20 k, 50 Hz
scheduler.addTask(task, 100, 2);

// 100 Hz fundamental, 30/1: floor(k * 100 / 30) = 0, 3, 6, 10, 13, ...
// 30 runs a second, spaced 3, 3, 4 (admitted with a warning)
scheduler.addTask(task, 30, 1);
```

The one-second table holds, for each tick index, every task whose
cadence ever lands on that index. A denominator of one makes the
pattern one second long, so those slots are exact and every visit is a
run. A multi-second pattern (`D > 1`) lands on more residues than it
runs on in any one second, so its entry consults its cadence on each
visit, one 64-bit compare and a few additions. A slot that holds no
multi-second task runs a loop with no per-visit test; the dispatch
entry itself notes the cycle it serves (two compares and a store per
dispatch) so a table loaded mid-run aligns to the true phase.

Phase is defined on the full cycle count the caller supplies
(`executeTasksOnCycle*`); the executive passes its task-cycle count and
the scheduler's own `tick()` passes its tick count, which advances
through `sleep()`. The tick-index entries (`executeTasksOnTick*`) are
for callers that dispatch every tick in order and keep no count: they
cannot report whole seconds they skipped.

### 7.4 MCU Bare-Metal

The bare-metal scheduler reads the same two fields differently: there
`freqN / freqD` is a fraction of the fundamental, not a rate in hertz
(`1, 10` is 10 Hz on a 100 Hz fundamental, where POSIX would read
0.1 Hz), and its integer division truncates rates that do not divide
the fundamental. The two meanings are being reconciled separately.

```cpp
// AVR/STM32: 8-task, 32-bit counter
McuScheduler<8, uint32_t> sched(100);

void sensorRead(void* ctx) noexcept { /* ... */ }
void commTx(void* ctx) noexcept { /* ... */ }

sched.addTask({sensorRead, nullptr, 1, 1, 0, 10, 1});  // 100 Hz, high priority
sched.addTask({commTx, nullptr, 1, 10, 0, 0, 2});      // 10 Hz, normal priority
sched.init();

while (true) {
  waitForTick();
  sched.tick();
}
```

---

## 8. Requirements

### Build Dependencies

- C++23 compiler, the project build (Clang 21 recommended); the worker
  pools come from `utilities_concurrency`, whose hosted library needs C++20
- fmt library (formatting)
- POSIX threads (pthreads)

### Runtime

- Linux (POSIX scheduler semantics)
- CAP_SYS_NICE for real-time policies (optional)

### Optional

- CUDA toolkit for `SchedulableTaskCUDA`

---

## 9. Testing

| Directory     | Target                                                                                  | Runs with `make test` |
| ------------- | --------------------------------------------------------------------------------------- | --------------------- |
| `posix/utst/` | `TestSystemCoreScheduler`                                                               | Yes                   |
| `base/utst/`  | `TestSchedulerBase`                                                                     | Yes                   |
| `mcu/utst/`   | `TestMcuScheduler`                                                                      | Yes                   |
| `posix/ptst/` | `SchedulerSingleThread_PTEST`, `SchedulerMultiThread_PTEST`, `SequencingOverhead_PTEST` | No (manual)           |
| `mcu/ptst/`   | `McuScheduler_PTEST`                                                                    | No (manual)           |

List a target's cases with `--gtest_list_tests` and choose among them
with `--gtest_filter`. A parameterized case is one entry to `ctest` and
one run per parameter, so a target registers fewer entries than it
runs.

### Test Organization

| Subject                                                     | Test File                                             |
| ----------------------------------------------------------- | ----------------------------------------------------- |
| Scheduler interface                                         | `base/utst/IScheduler_uTest.cpp`                      |
| MCU scheduler                                               | `mcu/utst/McuScheduler_uTest.cpp`                     |
| Task table structures                                       | `posix/utst/SchedulerData_uTest.cpp`                  |
| Status codes                                                | `posix/utst/SchedulerStatus_uTest.cpp`                |
| Run-instant arithmetic                                      | `posix/utst/TaskCadence_uTest.cpp`                    |
| Rate admission and cadence through dispatch                 | `posix/utst/SchedulerRates_uTest.cpp`                 |
| Dispatch overhead checks                                    | `posix/utst/SchedulerOverhead_uTest.cpp`              |
| Context pool capacity and dropped dispatches                | `posix/utst/SchedulerCtxPool_uTest.cpp`               |
| In-flight boundary for a tick-thread reader                 | `posix/utst/SchedulerCompletionBarrier_uTest.cpp`     |
| Phase order on a tick, refused tasks, a group still running | `posix/utst/SchedulerSequencedDispatch_uTest.cpp`     |
| A table's sequencing columns and worker count               | `posix/utst/SchedulerTableSequencing_uTest.cpp`       |
| Table preflight                                             | `posix/utst/SchedulerPreflight_uTest.cpp`             |
| Requirements and preflight opcodes                          | `posix/utst/SchedulerRequirements_uTest.cpp`          |
| Pre-clock task census                                       | `posix/utst/SchedulerCensus_uTest.cpp`                |
| Per-task runtime stats and loss diagnostics                 | `posix/utst/SchedulerTaskStats_uTest.cpp`             |
| Rebinding a component's entries to a replacement            | `posix/utst/SchedulerReplaceComponentTasks_uTest.cpp` |
| Table reads from another thread                             | `posix/utst/SchedulerTableGuard_uTest.cpp`            |
| Teardown with sequenced tasks waiting                       | `posix/utst/SchedulerShutdown_uTest.cpp`              |

---

## 10. See Also

- `src/system/core/infrastructure/schedulable/` - Task abstractions (SchedulableTask, SchedulableTaskCUDA)
- `src/system/core/infrastructure/system_component/` - SystemComponentBase lifecycle
- `src/system/core/infrastructure/logs/` - SystemLog for logging integration
- `src/system/core/executive/` - ApexExecutive uses scheduler
- `src/utilities/concurrency/` - ThreadPool and Delegate
- `tools/analysis/rust/apex-analysis-tools/` - `sdat_tool` for SDAT file analysis
