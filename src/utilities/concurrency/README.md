# Concurrency

**Namespace:** `apex::concurrency`
**Platform:** Linux. Standard C++ and POSIX threads; built and tested on Linux only
**C++ Standard:** C++20 for the built library; declared in `lib.manifest` as `posix_cpp 20 23`. The build compiles the manifest's probe (`probe/Probe.cpp`, the API in use) and one generated TU per public header, each header first and alone, at C++20 and C++23 with `-Werror`. The `mcu/` subset keeps its own C++17 contract.

Thread pools, bounded queues and synchronization primitives for real-time and embedded systems.

---

## Table of Contents

1. [Quick Start](#1-quick-start)
2. [Key Features](#2-key-features)
3. [Module Selection Guide](#3-module-selection-guide)
4. [Module Reference](#4-module-reference)
5. [Common Patterns](#5-common-patterns)
6. [Performance](#6-performance)
7. [Real-Time Considerations](#7-real-time-considerations)
8. [Building](#8-building)
9. [Testing](#9-testing)
10. [See Also](#10-see-also)

---

## 1. Quick Start

```cpp
#include "src/utilities/concurrency/inc/LockFreeQueue.hpp"
#include "src/utilities/concurrency/inc/ThreadPool.hpp"

#include <cstdint>

using namespace apex::concurrency;

// A task is a function pointer and a context pointer. Zero is success.
std::uint8_t doubleValue(void* ctx) noexcept {
  *static_cast<int*>(ctx) *= 2;
  return 0;
}

int main() {
  int value = 21;

  ThreadPool pool(4); // four workers
  if (!pool.isValid()) {
    return 1; // a worker could not start
  }
  pool.enqueueTask("double-value", DelegateU8{doubleValue, &value});
  pool.shutdown(); // runs what is queued and joins the workers: value is 42

  // A bounded queue for any number of producers and consumers
  LockFreeQueue<int> queue(1024);
  if (!queue.tryPush(value)) {
    return 1; // full
  }
  int result = 0;
  if (!queue.tryPop(result)) {
    return 1; // empty
  }
  return result == 42 ? 0 : 1;
}
```

Every header is included by its repository path, as above. The others are
`ThreadPoolLockFree.hpp`, `SPSCQueue.hpp`, `RingBuffer.hpp`, `Semaphore.hpp`,
`SpinLock.hpp`, `Latch.hpp`, `Barrier.hpp`, `ThreadConfig.hpp`, `Delegate.hpp`
and `Cache.hpp`.

---

## 2. Key Features

### Zero-Allocation Task Dispatch

- `DelegateU8` callable wrapper avoids heap allocation
- Function pointer + context pattern for RT-safe dispatch
- No `std::function`: a task is two pointers, with nothing to allocate, copy or destroy

### Bounded Queues

- **LockFreeQueue** - Bounded MPMC queue without locks (Vyukov algorithm)
- **SPSCQueue** - Single-producer/single-consumer queue; neither side loops or waits
- **RingBuffer** - Single-thread queue with no atomics
- Non-blocking `tryPush`/`tryPop` API; storage is allocated once, at construction

### Synchronization Primitives

- **Semaphore** - Counting semaphore with timed acquire
- **SpinLock** - Busy-wait lock with platform-optimized PAUSE hints
- **Latch** - One-shot countdown synchronization (`std::latch`'s shape)
- **Barrier** - Reusable multi-phase synchronization (`std::barrier`'s phase semantics)

### Thread Pools

Two thread pool implementations for different use cases:

- **ThreadPool** - Mutex-based with unbounded queue
  - Condition-variable wake (no busy spin)
  - Growable queue, handles bursts
  - Best for variable workloads
- **ThreadPoolLockFree** - Bounded queue, no lock on the enqueue path
  - LockFreeQueue with futex-parked workers
  - Bounded queue with QUEUE_FULL feedback
  - Best for predictable workloads, backpressure-aware systems

### Thread Settings

- `ThreadConfig` - a thread's scheduling policy, priority and CPU affinity
- `applyThreadConfig()` applies one to the calling thread; both pools apply
  one to every worker at start-up, so no task pays for those system calls

### False Sharing Prevention

- `cache::AlignCl<T>` wrapper for 64-byte alignment
- Hot atomics isolated to separate cache lines

---

## 3. Module Selection Guide

Choose the right module based on your use case, threading model, and target hardware.

### Queue Selection

| Question                                        | Answer | Use               |
| ----------------------------------------------- | ------ | ----------------- |
| Is only one thread accessing the queue?         | Yes    | **RingBuffer**    |
| Is there exactly one producer and one consumer? | Yes    | **SPSCQueue**     |
| Are there multiple producers and/or consumers?  | Yes    | **LockFreeQueue** |

### Queue Comparison

| Queue             | Threading               | Best For                                     |
| ----------------- | ----------------------- | -------------------------------------------- |
| **RingBuffer**    | Single-thread only      | Processing pipelines, event buffers, parsing |
| **SPSCQueue**     | 1 producer, 1 consumer  | Audio/video streaming, sensor data           |
| **LockFreeQueue** | Multi-producer/consumer | Task queues, work distribution, general MPMC |

Measured costs are in [Performance](#6-performance).

### Synchronization Selection

| Need                                                             | Use                    | Why                               |
| ---------------------------------------------------------------- | ---------------------- | --------------------------------- |
| Protect a few instructions, holders never descheduled            | **SpinLock**           | No system call on either side     |
| Protect a longer section, or one whose holder may be descheduled | `std::mutex`           | Waiters sleep instead of spinning |
| Limit concurrent resource access                                 | **Semaphore**          | Counting permits                  |
| Wait for N threads to complete                                   | **Latch**              | One-shot countdown                |
| Sync threads at phase boundaries                                 | **Barrier**            | Reusable synchronization          |
| Dispatch tasks, handle bursts                                    | **ThreadPool**         | CV-based, unbounded queue         |
| Dispatch tasks, need backpressure                                | **ThreadPoolLockFree** | No lock on enqueue, bounded queue |
| Give a thread its policy, priority and affinity                  | **applyThreadConfig**  | One call at thread start          |

### Target Considerations

#### Real-time paths

- **RingBuffer** within one thread, **SPSCQueue** between two: loads and
  stores only, no retry loop
- **SpinLock::tryLock** and **Semaphore::tryAcquire**, never `lock()` or
  `acquire()`: a `try` call returns instead of waiting
- **ThreadPoolLockFree::tryEnqueue**, not the mutex pool's: no lock and no
  allocation, and a full queue is reported instead of grown
- Construct pools and queues before the real-time loop starts: construction
  allocates and starts threads, and the queues allocate nothing afterwards

#### AArch64 without LSE (Cortex-A53 and A72: Raspberry Pi 3 and 4)

Every atomic read-modify-write is a retry loop there (see
[Atomic updates](#atomic-updates)), so the calls labelled RT-DEPENDS on the
target have no per-caller bound while other threads write the same word.
`RingBuffer` and `SPSCQueue` make no such update.

#### Threads that outnumber or share cores

A `SpinLock` waiter spins for as long as the holder is descheduled. Where
threads outnumber the cores they may run on, or a CPU quota throttles them,
use `std::mutex` or a `Semaphore` unless the holders cannot be preempted.

### Application Examples

| Application              | Recommended Modules        | Rationale                                         |
| ------------------------ | -------------------------- | ------------------------------------------------- |
| Audio DSP pipeline       | RingBuffer                 | Single-thread block processing                    |
| Video encoder            | SPSCQueue per stage        | Pipeline stages are producer/consumer pairs       |
| Game engine job system   | LockFreeQueue + ThreadPool | Many workers, dynamic task submission             |
| Network packet processor | SPSCQueue + Barrier        | Per-core queues, a barrier at each epoch boundary |
| Database connection pool | Semaphore                  | Limit concurrent connections                      |
| Map-reduce framework     | Barrier + LockFreeQueue    | Phase sync + work distribution                    |
| Sensor data logger       | RingBuffer                 | Single thread reads and writes                    |
| Message broker           | LockFreeQueue              | Multiple publishers and subscribers               |

### Sanitizer-Enforced RT Contracts

`SpinLock`'s methods are tagged with the `APEX_NONBLOCKING` shim
(`compat_rt_attrs.hpp`), which expands to `[[clang::nonblocking]]` under Clang
and to nothing elsewhere. A `-fsanitize=realtime` build (`make rtsan`) then
verifies at runtime that nothing reached from those methods allocates, locks, or
makes a blocking syscall -- so a regression that sneaks a blocking call into a
spin path fails a test rather than a deadline. The annotation is part of the
method's type under Clang, and `SpinLock` is the one class of this library
that carries it.

---

## 4. Module Reference

### ThreadPool

**Header:** `ThreadPool.hpp`
**Purpose:** Thread pool with an unbounded task queue behind a mutex.

#### Key Types

```cpp
enum class PoolStatus : std::uint8_t {
  SUCCESS = 0,      ///< Operation completed successfully.
  POOL_STOPPED = 2, ///< Pool is shutting down, task rejected.
  QUEUE_FULL = 3    ///< Queue is full, task rejected (lock-free pool only).
};

struct TaskError {
  const char* label;      ///< Task identifier (non-owning).
  std::uint8_t errorCode; ///< The task's non-zero return code.
};

struct TaskErrors {
  static constexpr std::size_t CAPACITY = 16;

  std::array<TaskError, CAPACITY> errors{}; ///< The first `count` failures, in the order recorded.
  std::size_t count{0};                     ///< Entries of `errors` that hold a failure.
  std::size_t dropped{0};                   ///< Failures after those: counted, not kept.
};

class ThreadPool : public PoolBase {
public:
  using TaskFn = DelegateU8;

  explicit ThreadPool(std::size_t numThreads, const PoolConfig& config = {});
  ~ThreadPool() noexcept;

  void enqueueTask(const char* label, TaskFn task);
  [[nodiscard]] PoolStatus tryEnqueue(const char* label, TaskFn task);
  void shutdown() noexcept;

  // From PoolBase, the same for both pools:
  [[nodiscard]] bool isValid() const noexcept;
  [[nodiscard]] std::size_t workerCount() const noexcept;
  [[nodiscard]] std::size_t workerConfigFailures() const noexcept;
  [[nodiscard]] bool threadsRunning() const noexcept;
  [[nodiscard]] bool hasErrors() const noexcept;
  [[nodiscard]] TaskErrors collectErrors();
};
```

`PoolConfig` is `ThreadConfig` (see [ThreadConfig](#threadconfig)): one
configuration that every worker applies to itself, so all workers of a pool
share one policy, priority and affinity set. Workers are named `pool_w<i>`
(`lf_pool_w<i>` in the lock-free pool). `enqueueTask()` is `tryEnqueue()`
with the status dropped: use it where a refused task needs no handling.

A task's `label` is kept as a pointer, in the queue and in any `TaskError`
it produces: it must outlive both, as a string literal does. A task that
returns non-zero is recorded for `collectErrors()`, which hands over the
record made so far and starts the pool's record again. The record is a
fixed part of the pool: it keeps the first sixteen failures since the last
collection with their label and code and counts the ones after them, so a
failing task allocates nothing and a pool nobody collects from does not
grow. A caller reads `dropped` as well as `errors`: of a failure past the
sixteenth only the count is left, and no later collection brings back its
label or code. Collecting more often keeps a slow run of failures whole; it
does not keep a burst of more than sixteen between two collections.

#### Start-up

The constructor returns once every worker has applied its configuration,
or with an invalid pool (`isValid()` false, `workerCount()` 0) when a worker
could not start: the workers that had started are joined first, and the
thread-start failure is reported through invalid state, whatever exception
the start raised. A pool given no workers is invalid too. An invalid pool
refuses every task with `POOL_STOPPED`. An allocation that fails before any
worker has started (the worker list, the tallies) leaves the constructor as
`std::bad_alloc` with nothing running.
`workerConfigFailures()` counts the workers for which a requested setting
(name, affinity, policy with priority) did not apply; the settings are
applied one by one and a failure leaves the others as they are, so a counted
worker may run with part of its configuration, and the count does not say
which setting failed. The constructing thread's signal mask is as it was
when the constructor returns; the workers block SIGINT, SIGTERM, SIGQUIT,
SIGHUP and SIGPIPE, and are created with them blocked (`WorkerSignalScope`,
which any code starting a worker-like thread can hold around the creation).

#### Shutdown

`shutdown()` stops the pool taking work, runs every task still queued and
joins the workers; the destructor is a `shutdown()` call. A second
`shutdown()` call returns at once, whether or not the first has finished:
only the first caller may take its return as the workers having stopped.
`isValid()` and `workerCount()` may be read from another thread while the
pool stops; they turn false and 0 once the workers are joined.

#### RT-Safety

| Method                   | RT-Safe | Reason                         |
| ------------------------ | ------- | ------------------------------ |
| `ThreadPool()`           | No      | Spawns threads                 |
| `~ThreadPool()`          | No      | Joins threads                  |
| `isValid()`              | Yes     | Atomic load                    |
| `workerCount()`          | Yes     | Atomic load                    |
| `workerConfigFailures()` | Yes     | Atomic load                    |
| `enqueueTask()`          | No      | Mutex lock, queue may allocate |
| `tryEnqueue()`           | No      | Mutex lock, queue may allocate |
| `threadsRunning()`       | Yes     | Two atomic loads per worker    |
| `hasErrors()`            | Yes     | Atomic load                    |
| `shutdown()`             | No      | Joins threads                  |
| `collectErrors()`        | No      | Error mutex, no allocation     |

---

### ThreadPoolLockFree

**Header:** `ThreadPoolLockFree.hpp`
**Purpose:** Thread pool with a bounded task queue, no lock on the enqueue path, and backpressure.

Uses `LockFreeQueue` for task storage; a worker that finds the ring empty parks on a futex until a producer publishes. Provides immediate `QUEUE_FULL` feedback when the bounded queue is at capacity. `QUEUE_FULL` is also the answer while a worker descheduled inside a dequeue holds the ring cell the producers have come round to (see `LockFreeQueue`): a caller that must not drop the task tries again.

#### Key Types

```cpp
class ThreadPoolLockFree : public PoolBase {
public:
  using TaskFn = DelegateU8;

  static constexpr std::size_t MAX_QUEUE_CAPACITY = std::size_t{1} << 30;

  explicit ThreadPoolLockFree(std::size_t numThreads, std::size_t queueCapacity = 1024,
                              const PoolConfig& config = {});
  ~ThreadPoolLockFree() noexcept;

  [[nodiscard]] std::size_t capacity() const noexcept;
  [[nodiscard]] PoolStatus tryEnqueue(const char* label, TaskFn task) noexcept;
  void enqueueTask(const char* label, TaskFn task) noexcept;
  void shutdown() noexcept;

  // From PoolBase: isValid(), workerCount(), workerConfigFailures(),
  // threadsRunning(), hasErrors(), collectErrors().
};
```

Start-up is as for `ThreadPool` above: the constructor waits for the
workers' configuration, returns an invalid pool instead of throwing when a
worker cannot start, and `workerConfigFailures()` counts the workers with a
setting that did not apply. `queueCapacity` is rounded up to a power of two,
never below two and never above `MAX_QUEUE_CAPACITY`; `capacity()` reports
the result. The ring is allocated in the constructor, which throws as
`LockFreeQueue`'s does when it cannot be.

#### Shutdown

The ring's claim step is the pool's admission: the producers are not
counted. `shutdown()` has two stages. It closes the ring
(`LockFreeQueue::close()`), so `tryEnqueue()` returns `POOL_STOPPED`, while
a producer that claimed its cell before the close still stores its task.
Then it marks the pool quiescent and wakes the workers. A worker exits only
once the ring is drained, that is once every cell claimed before the close
has been taken, so every task reported as `SUCCESS` has run when
`shutdown()` returns. A worker that finds a claimed cell not stored yet
sleeps 50 microseconds and looks again.

A second `shutdown()` call returns at once, whether or not the first has
finished: only the first caller may take its return as the workers having
stopped. The destructor is a `shutdown()` call.

The pool must outlive every `tryEnqueue()` call. A producer reads the
pool's wake word after its task is published, and `shutdown()` waits for
tasks, not for producers to have returned: stop or join the producers
before the pool is destroyed.

#### Worker wake

A producer publishes its task and then reads the count of idle workers;
only when one is parked or about to park does it advance the wake
generation and issue a futex wake. With every worker busy an enqueue writes
no word the producers share except the ring's cursor. A worker drains the
ring until a pop fails, reads the generation, announces itself idle, looks
at the ring once more and parks only if the generation has not moved. The
publication, the announcement and the two reads are sequentially
consistent, so either the producer sees the announcement or the worker's
last look finds the task. A pop can fail while a producer ahead of a
published task is still publishing its own cell; that producer's signal
brings a worker back to drain both. The generation is not a count of tasks:
nothing is stored per task, so a worker that wakes to an empty ring parks
again after two failed pops however many tasks it delivered before.

The word a worker waits on carries the quiescent mark in a bit of its own,
beside a 31-bit counter of the publications made while a worker was idle. `shutdown()` sets the mark once and the
counter never touches it, so the word after shutdown differs from every
value a worker saved before it, a full turn of the counter included.

Before shutdown, a worker delayed across a full turn of the counter (2^31
advances) parks against a counter that moved, which is harmless while some
other worker's view is current. One is, while the ring's capacity plus the
`tryEnqueue()` calls in progress stay below 2^31: the ring is capped at 2^30
cells (`MAX_QUEUE_CAPACITY`), so the condition is fewer than 2^30 producer
calls in progress at once.

#### RT-Safety

| Method                   | RT-Safe | Reason                                                                                            |
| ------------------------ | ------- | ------------------------------------------------------------------------------------------------- |
| `ThreadPoolLockFree()`   | No      | Spawns threads, allocates queue                                                                   |
| `~ThreadPoolLockFree()`  | No      | Joins threads                                                                                     |
| `isValid()`              | Yes     | Atomic load                                                                                       |
| `workerCount()`          | Yes     | Atomic load                                                                                       |
| `capacity()`             | Yes     | Returns queue capacity                                                                            |
| `workerConfigFailures()` | Yes     | Atomic load                                                                                       |
| `tryEnqueue()`           | Depends | No allocation or pool mutex; may issue a futex wake for an idle worker; no per-caller retry bound |
| `enqueueTask()`          | Depends | As `tryEnqueue()`                                                                                 |
| `threadsRunning()`       | Yes     | Two atomic loads per worker                                                                       |
| `hasErrors()`            | Yes     | Atomic load                                                                                       |
| `shutdown()`             | No      | Joins threads; a worker sleeps between looks at a cell a producer has not stored                  |
| `collectErrors()`        | No      | Error mutex, no allocation                                                                        |

#### ThreadPool vs ThreadPoolLockFree

| Aspect       | ThreadPool                 | ThreadPoolLockFree           |
| ------------ | -------------------------- | ---------------------------- |
| Queue type   | `std::queue` (unbounded)   | `LockFreeQueue` (bounded)    |
| Enqueue path | Mutex lock; may allocate   | No lock; may wake a worker   |
| Backpressure | No (queue grows)           | Yes (QUEUE_FULL status)      |
| Memory       | Grows with load            | Fixed at construction        |
| Best for     | Variable workloads, bursts | Predictable load, RT systems |

The relative cost of the two enqueue paths depends on the task body, the
placement of producer and workers and the host; the module's `ptst/`
fixtures measure it for a given build. No figure here is a budget.

---

### LockFreeQueue

**Header:** `LockFreeQueue.hpp`
**Purpose:** Bounded MPMC queue without locks, using Vyukov's algorithm.

#### Key Types

```cpp
template <class T>
class LockFreeQueue {
public:
  explicit LockFreeQueue(std::size_t capacity);
  ~LockFreeQueue();

  [[nodiscard]] bool tryPush(const T& value) noexcept;
  [[nodiscard]] bool tryPush(T&& value) noexcept;
  [[nodiscard]] bool tryPushOrdered(T&& value) noexcept;
  [[nodiscard]] bool tryPop(T& out) noexcept;
  [[nodiscard]] bool tryPopSoleConsumer(T& out) noexcept;
  bool close() noexcept;
  [[nodiscard]] bool closed() const noexcept;
  [[nodiscard]] bool drained() const noexcept;
  [[nodiscard]] std::size_t sizeApprox() const noexcept;
  [[nodiscard]] std::size_t capacity() const noexcept;
};
```

#### RT-Safety

| Method                 | RT-Safe | Reason                                                                           |
| ---------------------- | ------- | -------------------------------------------------------------------------------- |
| `LockFreeQueue()`      | No      | Allocates buffer                                                                 |
| `~LockFreeQueue()`     | No      | Deallocates buffer                                                               |
| `tryPush()`            | Depends | No allocation, lock or syscall; no per-caller retry bound; runs `T`'s assignment |
| `tryPop()`             | Depends | No allocation, lock or syscall; no per-caller retry bound; runs `T`'s assignment |
| `tryPushOrdered()`     | Depends | As `tryPush()`, the publication sequentially consistent                          |
| `tryPopSoleConsumer()` | Yes     | No loop and no exchange; runs `T`'s move assignment                              |
| `close()`              | Depends | Two atomic read-modify-writes, no loop in the source                             |
| `closed()`             | Yes     | Atomic load                                                                      |
| `drained()`            | Yes     | Two atomic loads                                                                 |
| `sizeApprox()`         | Yes     | Atomic loads                                                                     |
| `capacity()`           | Yes     | Returns stored value                                                             |

#### Requirements

- `T` must be default-constructible and move-assignable: every slot holds a `T` from
  construction, and a push assigns into it
- The constructor throws when the ring cannot be built: `std::bad_array_new_length` for a
  capacity whose storage does not fit the address space, `std::bad_alloc` when the allocation
  fails, and whatever `T`'s default constructor throws. Nothing is left allocated
- The capacity is the request rounded up to a power of two, and at least two. Each cell is
  64-byte aligned and a whole number of cache lines: one line for a `T` of up to 56 bytes
  aligned to 8 or less
- `sizeApprox()` may be read from any thread and never exceeds `capacity()`. It is the
  distance between the two cursors, which counts pushes and pops in flight: the element count
  when the queue is quiescent, and no promise that a pop succeeds
- A call holds its cell from claiming it until releasing it. `tryPush()` returns false at a cell a
  consumer still holds, however few elements are unread, and `tryPop()` returns false at a cell a
  producer still holds, whatever is published behind it, until the holding thread runs again. The
  calls never wait, but a thread descheduled inside one can stop the others at its cell, so the
  queue is not lock-free in the strict sense. A caller that must not lose an element on a false
  return tries again
- `close()` ends the producers' side in one step on the producer cursor: a push that claimed its
  cell first stores its element, any other is refused from then on, and the elements already
  pushed stay for the consumers. `drained()` turns true when the consumers have claimed every
  cell claimed before the close, so an owner that must hand over everything accepted needs no
  count of producers in flight. The first `close()` call returns true; a queue is not reopened
- `tryPopSoleConsumer()` is `tryPop()` for a queue that one thread at a time consumes: with no
  rival it needs no exchange on the consumer cursor, so it has no retry loop. Any number of
  threads may still push. Two consumers at once, of which one uses this call, can take the same
  element
- `tryPushOrdered()` is for a producer that publishes and then reads another atomic to decide
  whether a consumer needs waking: with the consumer's announcement and its `tryPop()` in the
  same order, one of the two sides sees the other

---

### SPSCQueue

**Header:** `SPSCQueue.hpp`
**Purpose:** Single-producer/single-consumer queue in which neither side loops or waits.

#### Key Types

```cpp
template <class T>
class SPSCQueue {
public:
  explicit SPSCQueue(std::size_t capacity);
  ~SPSCQueue();

  [[nodiscard]] bool tryPush(const T& value) noexcept;
  [[nodiscard]] bool tryPush(T&& value) noexcept;
  [[nodiscard]] bool tryPop(T& out) noexcept;
  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] std::size_t sizeApprox() const noexcept;
  [[nodiscard]] std::size_t capacity() const noexcept;
};
```

#### RT-Safety

| Method         | RT-Safe | Reason                 |
| -------------- | ------- | ---------------------- |
| `SPSCQueue()`  | No      | Allocates buffer       |
| `~SPSCQueue()` | No      | Deallocates buffer     |
| `tryPush()`    | Yes\*   | Single-producer atomic |
| `tryPop()`     | Yes\*   | Single-consumer atomic |
| `empty()`      | Yes     | Atomic loads           |
| `sizeApprox()` | Yes     | Atomic loads           |
| `capacity()`   | Yes     | Returns stored value   |

\*When `T`'s assignment is: it runs inside the call.

#### Requirements

- Single producer thread, single consumer thread only
- `T` must be default-constructible and move-assignable: every slot holds a `T` from
  construction, and a push assigns into it
- The constructor throws when the ring cannot be built: `std::bad_array_new_length` for a
  capacity whose storage does not fit the address space, `std::bad_alloc` when the allocation
  fails, and whatever `T`'s default constructor throws. Nothing is left allocated
- Elements are stored at `alignof(T)`, over-aligned types included
- The capacity is the request rounded up to a power of two, and at least two
- `sizeApprox()` may be read from any thread and never exceeds `capacity()`

Each side keeps its last view of the other side's index beside its own and
reads the real one only when that view says the queue is full (producer) or
empty (consumer). With a backlog in the queue neither side touches the
other's cache line.

---

### RingBuffer

**Header:** `RingBuffer.hpp`
**Purpose:** Single-thread bounded queue with no atomics.

#### Key Types

```cpp
template <class T>
class RingBuffer {
public:
  explicit RingBuffer(std::size_t capacity);
  ~RingBuffer();

  [[nodiscard]] bool tryPush(const T& value) noexcept;
  [[nodiscard]] bool tryPush(T&& value) noexcept;
  [[nodiscard]] bool tryPop(T& out) noexcept;
  [[nodiscard]] bool tryPeek(T& out) const noexcept;
  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] bool full() const noexcept;
  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] std::size_t capacity() const noexcept;
  void clear() noexcept;
};
```

#### RT-Safety

| Method          | RT-Safe | Reason               |
| --------------- | ------- | -------------------- |
| `RingBuffer()`  | No      | Allocates buffer     |
| `~RingBuffer()` | No      | Deallocates buffer   |
| `tryPush()`     | Yes\*   | No atomics, O(1)     |
| `tryPop()`      | Yes\*   | No atomics, O(1)     |
| `tryPeek()`     | Yes\*   | No atomics, O(1)     |
| `empty()`       | Yes     | Simple comparison    |
| `full()`        | Yes     | Simple comparison    |
| `size()`        | Yes     | Simple arithmetic    |
| `capacity()`    | Yes     | Returns stored value |
| `clear()`       | Yes     | Resets pointers      |

\*When `T`'s assignment is: it runs inside the call.

#### Requirements

- **NOT thread-safe** - Single-thread access only
- `T` must be default-constructible and move-assignable: every slot holds a `T` from
  construction, and a push assigns into it
- The constructor throws when the ring cannot be built: `std::bad_array_new_length` for a
  capacity whose storage does not fit the address space, `std::bad_alloc` when the allocation
  fails, and whatever `T`'s default constructor throws. Nothing is left allocated
- Elements are stored at `alignof(T)`, over-aligned types included
- One slot of the ring stays empty, so the capacity is one less than a power of two: the
  smallest such value that holds the request and is at least three. A request of 1023 gives
  1023; a request of 1024 gives 2047

#### When to Use

- Single-threaded data processing pipelines
- Event buffering within a single thread
- Parsing/decoding buffers
- Any queue where only one thread accesses the data

---

### Semaphore

**Header:** `Semaphore.hpp`
**Purpose:** Counting semaphore for resource limiting and signaling.

#### Key Types

```cpp
class Semaphore {
public:
  explicit Semaphore(std::size_t initial = 0) noexcept;

  void acquire();
  [[nodiscard]] bool tryAcquire();
  template <class Rep, class Period>
  [[nodiscard]] bool tryAcquireFor(const std::chrono::duration<Rep, Period>& timeout);
  void release(std::size_t count = 1);
  [[nodiscard]] std::size_t count() const;
};
```

#### RT-Safety

| Method            | RT-Safe | Reason                                                           |
| ----------------- | ------- | ---------------------------------------------------------------- |
| `Semaphore()`     | Yes     | No allocation                                                    |
| `acquire()`       | No      | May block: bounded looks at the count, then a futex wait         |
| `tryAcquire()`    | Depends | Compare-and-swap loop, no per-caller retry bound                 |
| `tryAcquireFor()` | No      | Timed wait                                                       |
| `release()`       | Depends | One atomic add and a load; a futex wake while a thread is parked |
| `count()`         | Yes     | Atomic load                                                      |

#### Requirements

- The count is 32 bits and the caller keeps it in range: the initial count and
  each `release()` argument are at most `UINT32_MAX`
- No release may take the permits outstanding above `UINT32_MAX`, counting
  releases made at the same time on other threads; `count()` followed by
  `release()` is not an atomic check
- Nothing is checked or clamped: a value or total above the bound wraps the count

---

### SpinLock

**Header:** `SpinLock.hpp`
**Purpose:** Busy-wait lock with platform-optimized PAUSE hints.

#### Key Types

```cpp
class SpinLock {
public:
  constexpr SpinLock() noexcept = default;

  void lock() noexcept APEX_NONBLOCKING;
  [[nodiscard]] bool tryLock() noexcept APEX_NONBLOCKING;
  void unlock() noexcept APEX_NONBLOCKING;
  [[nodiscard]] bool isLocked() const noexcept APEX_NONBLOCKING;
};
```

The class meets BasicLockable, so `std::lock_guard<SpinLock>` holds it.
`isLocked()` is a reading for diagnostics: the answer can be stale when it
returns.

#### RT-Safety

| Method       | RT-Safe | Reason                                                         |
| ------------ | ------- | -------------------------------------------------------------- |
| `SpinLock()` | Yes     | No allocation                                                  |
| `lock()`     | Depends | Busy-wait with no bound of its own (see below)                 |
| `tryLock()`  | Depends | One exchange; bounded where the target bounds an atomic update |
| `unlock()`   | Yes     | Atomic store                                                   |
| `isLocked()` | Yes     | Atomic load                                                    |

`lock()` makes no system call and allocates nothing, but nothing bounds its
wait. A holder that is descheduled keeps every waiter spinning until it runs
again, and the lock is not fair: with two or more threads asking, a waiter can
lose any number of releases to the others. On a real-time path use
`tryLock()`, or `lock()` only where every holder stays on its CPU for the
whole hold.

#### Platform Optimizations

- **x86/x64**: Uses the `pause` instruction (`__builtin_ia32_pause()`)
- **ARM64**: Uses `yield` instruction
- **Other**: Falls back to spin-only loop

---

### Latch

**Header:** `Latch.hpp`
**Purpose:** One-shot countdown synchronization with `std::latch`'s shape.

#### Key Types

```cpp
class Latch {
public:
  explicit Latch(std::size_t count) noexcept;

  void countDown(std::size_t n = 1);
  [[nodiscard]] bool tryWait() const noexcept;
  void wait();
  template <class Rep, class Period>
  [[nodiscard]] bool waitFor(const std::chrono::duration<Rep, Period>& timeout);
  void arriveAndWait(std::size_t n = 1);
  [[nodiscard]] std::size_t count() const noexcept;
};
```

`wait()`, `waitFor()` and a true `tryWait()` return after taking the mutex
the final `countDown()` notifies under, so the final `countDown()` is done
with the latch when they return. A waiter that is the last to use the latch
may then destroy it; destruction is not ordered after other waiters or
later callers, which must be known to be finished.

#### RT-Safety

| Method            | RT-Safe | Reason                                                                      |
| ----------------- | ------- | --------------------------------------------------------------------------- |
| `Latch()`         | Depends | Member initialisation: no allocation or system call with libstdc++ on glibc |
| `countDown()`     | No      | Mutex lock, CV notify                                                       |
| `tryWait()`       | Depends | One atomic load while the count is nonzero; a true result takes the mutex   |
| `wait()`          | No      | May block on CV                                                             |
| `waitFor()`       | No      | Mutex lock, timed wait                                                      |
| `arriveAndWait()` | No      | Mutex lock, may block                                                       |
| `count()`         | Yes     | Single atomic load                                                          |

The not-ready path of `tryWait()` is one atomic load. The mutex a true result
takes is shared with every other call on the latch, and acquiring it may block
for as long as any holder is scheduled out; a true `tryWait()` is not RT-safe.

---

### Barrier

**Header:** `Barrier.hpp`
**Purpose:** Reusable multi-phase synchronization barrier with `std::barrier`'s phase semantics.

#### Key Types

```cpp
class Barrier {
public:
  explicit Barrier(std::size_t expected) noexcept;

  void arriveAndWait();
  template <class Rep, class Period>
  [[nodiscard]] bool arriveAndWaitFor(const std::chrono::duration<Rep, Period>& timeout);
  void arriveAndDrop();
  [[nodiscard]] std::size_t expected() const;
  [[nodiscard]] std::size_t generation() const;
};
```

Phase semantics follow `std::barrier`: a phase of E participants
completes after E arrivals whether they wait or drop; `arriveAndDrop()`
lowers the participant count from the next phase on, and `expected()`
reports that next-phase count. A timed-out `arriveAndWaitFor()` withdraws
its arrival, so the barrier stays usable and a retry is one new arrival.

Destroy a barrier only once every arrival call on it has returned: the
arrival that completes a phase wakes the others after it has released the
mutex, so a participant that has returned, or a reader of `generation()`,
is not the last thread inside it. Join the participants first. A `Latch`
is the primitive whose waiter may destroy it on return.

The timed waits of `Semaphore`, `Latch` and `Barrier` take their deadline
from `deadlineAfter()` (`Deadline.hpp`): a timeout too long to add to the
steady clock, a duration's largest value for instance, waits until the
clock's last instant instead of overflowing into the past.

#### RT-Safety

| Method               | RT-Safe | Reason                                                                      |
| -------------------- | ------- | --------------------------------------------------------------------------- |
| `Barrier()`          | Depends | Member initialisation: no allocation or system call with libstdc++ on glibc |
| `arriveAndWait()`    | No      | Mutex lock, may block                                                       |
| `arriveAndWaitFor()` | No      | Timed wait                                                                  |
| `arriveAndDrop()`    | No      | Mutex lock; wakes the waiters when it completes a phase                     |
| `expected()`         | Yes     | Atomic load                                                                 |
| `generation()`       | Yes     | Atomic load                                                                 |

---

### ThreadConfig

**Header:** `ThreadConfig.hpp`
**Purpose:** A thread's scheduling policy, priority and CPU affinity, applied once at its start.

#### Key Types

```cpp
struct ThreadConfig {
  std::int8_t policy{0};                ///< SCHED_OTHER (0), SCHED_FIFO (1) or SCHED_RR (2).
  std::int8_t priority{0};              ///< 0 for SCHED_OTHER, 1 to 99 for the real-time policies.
  std::vector<std::uint8_t> affinity{}; ///< CPUs the thread may run on; empty leaves it unpinned.
};

bool applyThreadConfig(const ThreadConfig& config, const char* threadName = nullptr) noexcept;
long setThreadTimerSlackNs(unsigned long slackNs) noexcept;

class WorkerSignalScope {
public:
  WorkerSignalScope() noexcept;
  ~WorkerSignalScope() noexcept;
};
```

`applyThreadConfig()` acts on the calling thread: it sets the name, then
the affinity, then the policy with its priority, and returns false when any
of them was refused. Each is applied on its own, so a false return leaves
the others in force. A real-time policy needs `CAP_SYS_NICE`; a name is at
most 15 characters on Linux; a default configuration (policy and priority
zero, no affinity, no name) makes no system call.

`setThreadTimerSlackNs()` sets how far the kernel may delay the calling
thread's timed wakes to group them with others: 50 microseconds by default
under an ordinary policy, nothing under a real-time one. One nanosecond is
the smallest value; zero restores the default. It returns the previous
value, or -1 where the platform has no such control (anything but Linux).

A `WorkerSignalScope` blocks SIGINT, SIGTERM, SIGQUIT, SIGHUP and SIGPIPE
on the calling thread while it lives and restores the earlier mask when it
ends. A thread created inside the scope inherits the blocked set, so it
never takes a shutdown signal the process handles elsewhere. Both pools
create their workers this way.

#### RT-Safety

| Function                  | RT-Safe | Reason                                   |
| ------------------------- | ------- | ---------------------------------------- |
| `applyThreadConfig()`     | No      | One system call per setting it applies   |
| `setThreadTimerSlackNs()` | No      | Two system calls                         |
| `WorkerSignalScope`       | No      | One system call to block, one to restore |

---

### Shared parts

These headers hold what the pools and the queues have in common. They are
installed with the library and included by the headers above; a user of a
pool or a queue does not include them directly.

| Header            | Holds                                                                                                                                                                                                                                                                                                  |
| ----------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `PoolBase.hpp`    | `PoolStatus`, `TaskError`, `TaskErrors`, `PoolConfig` (the workers' `ThreadConfig`) and `PoolBase`: worker start-up and joining, the record of failed tasks, queries; `WorkerTally` (one worker's started and finished counts) and `anyTaskInFlight()` (the sweep over them behind `threadsRunning()`) |
| `RingIndex.hpp`   | `nextPowerOfTwo()`, `ringSlots()` (slot count for a requested capacity) and `ringOccupancy()` (bounded distance between two free-running cursors)                                                                                                                                                      |
| `Deadline.hpp`    | `deadlineAfter()`: the steady-clock instant a timed wait ends at, saturating where the timeout does not fit the clock                                                                                                                                                                                  |
| `RingStorage.hpp` | `RingStorage<Slot>`: the queues' slot array at the slot type's alignment, slots built up front and destroyed with it                                                                                                                                                                                   |

`threadsRunning()` sums every worker's finished count and then every
started count, and reports a task in flight when the sums differ. A task
that runs from before the first read to after the last is reported once its
start is visible to the caller, however work hands over between workers
during the call; a task queued and not yet taken by a worker is not in
flight. It is an activity reading, not a completion handshake: closing
the pool and joining the workers is what ends a pool's work.

---

### DelegateU8 / Delegate<Ret, Args...>

**Header:** `Delegate.hpp` (forwarder; the types live in `mcu/inc/Delegate.hpp`)
**Purpose:** Allocation-free callables for task dispatch and providers.

```cpp
struct DelegateU8 {
  using Fn = uint8_t (*)(void*) noexcept;

  Fn fn{nullptr};     ///< Function pointer.
  void* ctx{nullptr}; ///< Opaque context.

  constexpr uint8_t operator()() const noexcept;
  constexpr explicit operator bool() const noexcept;
};

template <typename Ret, typename... Args> struct Delegate; // Ret(void*, Args...)
// + void specialization and makeDelegate(fn, ctx)
```

**RT-Safety:** RT-safe to hold, copy and test: no allocation, constexpr-compatible.
A call is one indirect call, RT-safe when the function it points to is.

**MCU subset:** the delegate types are the concurrency library's freestanding
core, shipped as the `utilities_concurrency_mcu` interface library
(`BAREMETAL`) so firmware callbacks and MCU-clean libraries (math substrate,
frames edge providers) use the same callable shape as the hosted components
without pulling the POSIX concurrency lib. The hosted lib depends on the
subset, and the historical include path keeps working via the forwarder.

---

### AlignCl

**Header:** `Cache.hpp`
**Purpose:** Cacheline-alignment wrapper to prevent false sharing.

```cpp
namespace cache {

constexpr std::size_t CACHE_LINE_SIZE = 64;

template <class T>
struct alignas(CACHE_LINE_SIZE) AlignCl {
  T value;
};

} // namespace cache
```

**RT-Safety:** Fully RT-safe. Compile-time alignment only.

---

## 5. Common Patterns

Each block compiles as shown after the library's headers and
`using namespace apex::concurrency;`.

### Task with Context

```cpp
struct WorkItem {
  int input;
  int output;
};

std::uint8_t processWork(void* ctx) noexcept {
  auto* item = static_cast<WorkItem*>(ctx);
  item->output = item->input * 2;
  return 0;
}

int doubled(int input) {
  WorkItem work{input, 0}; // outlives the task: the pool keeps only the pointer
  ThreadPool pool(2);
  pool.enqueueTask("process", DelegateU8{processWork, &work});
  pool.shutdown(); // every queued task has run
  return work.output;
}
```

### Producer-Consumer with SPSCQueue

```cpp
struct Message {
  int id{0};
};

SPSCQueue<Message> queue(256);
std::atomic<bool> running{true};

// Producer thread (one only)
void produce(const Message& msg) {
  while (!queue.tryPush(msg)) {
    // Full: retry, drop or count, as the producer's deadline allows
  }
}

// Consumer thread (one only)
void consume(void (*process)(const Message&)) {
  Message msg;
  while (running.load(std::memory_order_relaxed)) {
    if (queue.tryPop(msg)) {
      process(msg);
    }
  }
}
```

### Resource Pool with Semaphore

```cpp
Semaphore permits(4); // four resources

void useResource() {
  permits.acquire(); // blocks until one is free
  // ... use the resource ...
  permits.release();
}

bool useResourceWithin(std::chrono::milliseconds limit) {
  if (!permits.tryAcquireFor(limit)) {
    return false; // none came free in time
  }
  // ... use the resource ...
  permits.release();
  return true;
}
```

### Worker Coordination with Latch

```cpp
void runWorkers() {
  Latch start(1); // opened once, by this thread
  Latch done(4);  // counted down once by each worker

  std::vector<std::thread> workers;
  for (int i = 0; i < 4; ++i) {
    workers.emplace_back([&start, &done]() {
      start.wait();
      // ... do work ...
      done.countDown();
    });
  }

  start.countDown(); // release the workers together
  done.wait();       // all four have finished their work
  for (auto& worker : workers) {
    worker.join();
  }
}
```

### Phased Computation with Barrier

```cpp
constexpr int WORKERS = 4;
constexpr int PHASES = 3;

void runPhases(std::array<int, WORKERS>& data) {
  Barrier barrier(WORKERS);

  std::vector<std::thread> workers;
  for (int id = 0; id < WORKERS; ++id) {
    workers.emplace_back([&barrier, &data, id]() {
      for (int phase = 0; phase < PHASES; ++phase) {
        data[id] += phase;       // write this worker's own element
        barrier.arriveAndWait(); // every element is written

        const int SUM = data[(id + 1) % WORKERS] + data[(id + 3) % WORKERS];
        static_cast<void>(SUM);  // read the neighbours: nobody writes now
        barrier.arriveAndWait(); // every worker has read
      }
    });
  }
  for (auto& worker : workers) {
    worker.join(); // before the barrier is destroyed
  }
}
```

### Protecting Shared State with SpinLock

```cpp
SpinLock lock;
int counter = 0;

void incrementCounter() {
  const std::lock_guard<SpinLock> GUARD(lock);
  ++counter;
}
```

### Lock-Free Pool with Backpressure

```cpp
std::uint8_t countOne(void* ctx) noexcept {
  static_cast<std::atomic<int>*>(ctx)->fetch_add(1, std::memory_order_relaxed);
  return 0;
}

int runCounted(int tasks) {
  std::atomic<int> counter{0};
  ThreadPoolLockFree pool(4, 256); // four workers, 256 queued tasks at most

  for (int i = 0; i < tasks; ++i) {
    // QUEUE_FULL is the backpressure signal. This producer yields and tries
    // again; one with a deadline drops the task and counts the drop instead.
    while (pool.tryEnqueue("count", DelegateU8{countOne, &counter}) == PoolStatus::QUEUE_FULL) {
      std::this_thread::yield();
    }
  }

  pool.shutdown(); // every accepted task has run
  return counter.load();
}
```

### Real-Time Workers

```cpp
bool startControlPool() {
  PoolConfig config;
  config.policy = SCHED_FIFO;
  config.priority = 80;
  config.affinity = {2, 3}; // every worker may run on CPUs 2 and 3

  ThreadPoolLockFree pool(2, 256, config);
  if (!pool.isValid()) {
    return false; // a worker could not start
  }
  // A refused setting does not stop a worker: it runs with the settings that
  // did apply. SCHED_FIFO is refused without CAP_SYS_NICE.
  return pool.workerConfigFailures() == 0;
}
```

### Error Collection

```cpp
std::uint8_t failWithSeven(void*) noexcept { return 7; }

void reportErrors() {
  ThreadPool pool(4);
  pool.enqueueTask("sensor-read", DelegateU8{failWithSeven, nullptr});
  pool.shutdown(); // every task has run, so every failure is recorded

  const TaskErrors ERRORS = pool.collectErrors();
  for (std::size_t i = 0; i < ERRORS.count; ++i) {
    const TaskError& ERR = ERRORS.errors[i];
    fmt::print("Task '{}' failed with code {}\n", ERR.label, ERR.errorCode);
  }
  if (ERRORS.dropped != 0) {
    fmt::print("{} more tasks failed\n", ERRORS.dropped);
  }
}
```

---

## 6. Performance

Figures from the module's benchmark on two aarch64 hosts, measured
2026-12-19 with the GCC 13 release build and glibc's allocator. They
describe those hosts and that build. No figure here is a budget.

- **Thor**: a Jetson AGX Thor, 14 cores, Linux 6.8, cores pinned and
  clocks locked. Each figure is the median of six runs of 15 repeats.
- **Pi 4**: a Raspberry Pi 4, four Cortex-A72 cores, Linux 6.18, as it
  boots: the `ondemand` governor and nothing pinned. Each figure is the
  median of five runs of 15 repeats.

Two questions have no row. No case times an enqueue while the workers are
free to take tasks at their own pace: the pool cases time an enqueue to
workers held busy, an enqueue the pool refuses, a task's whole trip, a
wake and a drain. No case times a read of a barrier's generation: the
barrier case times whole phases.

### One thread

| Operation                               | Thor    | Thor rate | Thor CV | Pi 4    |
| --------------------------------------- | ------- | --------- | ------- | ------- |
| `RingBuffer` push and pop               | 3.1 ns  | 323M/s    | 0.1%    | 10.6 ns |
| `SPSCQueue` push and pop                | 8.5 ns  | 118M/s    | < 0.1%  | 42.9 ns |
| `LockFreeQueue` push and pop            | 27.2 ns | 37M/s     | 0.1%    | 84.8 ns |
| `SpinLock` lock and unlock              | 10.7 ns | 93M/s     | < 0.1%  | 42.5 ns |
| `Semaphore` tryAcquire and release      | 19.6 ns | 51M/s     | < 0.1%  | 58.1 ns |
| `Latch::tryWait()` on a triggered latch | 8.3 ns  | 120M/s    | 0.1%    | 66.6 ns |

CV is the variation within a run. Each figure includes the benchmark's own
call, 1.0 ns on the Thor and 3.7 ns on the Pi. `Latch::tryWait()` on a
triggered latch takes the mutex; on a latch that is still counting it is
one atomic load.

### Between threads

| Operation                                                     | Thor    | Thor, lowest and highest run | Pi 4    | Pi 4, lowest and highest run |
| ------------------------------------------------------------- | ------- | ---------------------------- | ------- | ---------------------------- |
| `SPSCQueue`, per item, a producer and a consumer              | 11.6 ns | 10.7 to 12.7 ns              | 40.1 ns | 39.8 to 41.2 ns              |
| `LockFreeQueue` push and pop, four threads                    | 1.08 us | 993 ns to 1.13 us            | 304 ns  | 303 to 304 ns                |
| `SpinLock` lock and unlock, four threads                      | 163 ns  | 151 to 169 ns                | 335 ns  | 306 to 372 ns                |
| `std::mutex` lock and unlock, four threads                    | 652 ns  | 549 to 681 ns                | 494 ns  | 401 to 515 ns                |
| `Semaphore` tryAcquire and release, two permits, four threads | 61.8 ns | 49.7 to 80.1 ns              | 123 ns  | 115 to 128 ns                |
| `Semaphore` hand-off, there and back between two threads      | 524 ns  | 409 to 558 ns                | 296 ns  | 292 to 299 ns                |
| `Latch`, a round of four threads arriving and released        | 8.8 us  | 8.5 to 8.9 us                | 10.3 us | 10.2 to 10.5 us              |
| `Barrier`, a phase of four threads arriving and released      | 6.8 us  | 6.6 to 7.2 us                | 10.0 us | 9.6 to 10.3 us               |

The four-thread rows are one thread's time per operation while all the
threads run it without pause; the threads are running before the
measurement starts. On the Pi, which has four cores, the first four of
those rows ran three threads, and the `Semaphore` row one permit; the
`Latch` and `Barrier` rows ran four on both hosts. The `SPSCQueue` row is
the time per item with the items back to back, a rate and not the delay of
one item. The `Semaphore` row with permits is the time per try: a try that
finds no permit returns at once. The `std::mutex` row is the lock a caller
would use in the `SpinLock`'s place, around the same single increment.
These rows move more from run to run than within one, so the table gives
the runs' range.

The hand-off's waiting thread looks at the count a bounded number of times
before it sleeps. The row is elapsed time per hand-off (about 4,350
instructions on the Thor); the benchmark does not count sleeps. A separate
probe of the same hand-off, pinned, saw no futex wait in six passes on the
Pi and seven on the Thor.

### Task dispatch

| Measure                                                   | Thor, ThreadPool | Thor, ThreadPoolLockFree | Pi 4, ThreadPool | Pi 4, ThreadPoolLockFree |
| --------------------------------------------------------- | ---------------- | ------------------------ | ---------------- | ------------------------ |
| Enqueue, every worker busy                                | 30 ns            | 16 ns                    | 126 ns           | 66 ns                    |
| Enqueue, one of four producers, every worker busy         | 959 ns           | 597 ns                   | 944 ns           | 285 ns                   |
| Enqueue the full ring refuses                             | n/a              | 3.5 ns                   | n/a              | 19 ns                    |
| Enqueue to the task's first instruction, worker asleep    | 4.7 us           | 4.0 us                   | 16.5 us          | 14.6 us                  |
| Wall time per queued task, one worker                     | 26 ns            | 15 ns                    | 95 ns            | 124 ns                   |
| Wall time per queued task, four workers sharing the queue | 213 ns           | 81 ns                    | 244 ns           | 97 ns                    |

The tasks do nothing, so the last two rows are the pool's own cost per
task, in wall time from the first task taken to the last one finished.
Four workers draining empty tasks contend for the queue and, the lock-free
pool on the Pi excepted, move fewer tasks per second than one; with tasks
that do work, the queue is a small share of each. The producers row ran
three producers on the Pi.
The mutex pool's enqueue figures include its queue growing through the
measurement: with libstdc++ the queue allocates a block for every 21
tasks. The lock-free pool's enqueue neither allocates nor waits for a
lock.

| `threadsRunning()`                                 | Thor                  | Pi 4                 |
| -------------------------------------------------- | --------------------- | -------------------- |
| Workers parked: one, four, sixteen workers         | 2.3 ns, 4.6 ns, 14 ns | 12 ns, 39 ns, 141 ns |
| Four task chains running on four workers meanwhile | 11 ns (11 to 14 ns)   | 76 ns (76 to 85 ns)  |

The query reads two counts per worker, so its cost grows with the worker
count; that is the price of each task no longer writing a line all workers
share. A caller pays it once per look, not per task.

### Footprint

| Object               | Size                                                                                                |
| -------------------- | --------------------------------------------------------------------------------------------------- |
| `RingBuffer<T>`      | 48 bytes, 16-byte aligned, and one `T` per slot                                                     |
| `SPSCQueue<T>`       | Three cache lines (192 bytes) and one `T` per slot                                                  |
| `LockFreeQueue<T>`   | Three cache lines and one 64-byte cell per slot (for `T` up to 56 bytes aligned to 8 or less)       |
| `ThreadPool`         | 640 bytes, 72 bytes and a thread stack per worker, and its `std::queue` as it grows                 |
| `ThreadPoolLockFree` | 704 bytes, 72 bytes and a thread stack per worker, and 64 bytes per slot of its ring                |
| `SpinLock`           | 1 byte                                                                                              |
| `Semaphore`          | 8 bytes                                                                                             |
| `Latch`, `Barrier`   | 96 and 112 bytes on x86-64, 104 and 120 on aarch64 (a mutex, a condition variable and their counts) |

Slot counts are the requested capacity rounded up to a power of two;
`RingBuffer` rounds up one more than the request, because it keeps one slot
empty. Object sizes are for x86-64 and aarch64 Linux with glibc and
libstdc++, and are the same on both except where the row says otherwise.

---

## 7. Real-Time Considerations

### Labels

Every function's header comment carries one of these labels:

| Label           | Meaning                                                                                             |
| --------------- | --------------------------------------------------------------------------------------------------- |
| **RT-safe**     | No allocation, lock or system call, and a bound on its work that other threads cannot stretch       |
| **RT-CAUTION**  | May make a system call on first use                                                                 |
| **RT-DEPENDS**  | Bounded only under the condition the label states: the target, the build, the path or other threads |
| **NOT RT-safe** | Allocates, blocks or makes a system call on its ordinary path                                       |

"RT-safe when X is" marks a call that adds nothing unbounded of its own and
runs X inside it: the element type's assignment in a queue, the function a
delegate points to.

### Atomic updates

Several RT-DEPENDS labels say a call is as bounded as the target makes an
atomic update. Such a call's own work is an atomic read-modify-write: an
exchange (`SpinLock`), an add (`Semaphore::release()`, the lock-free pool's
wake word) or a compare-exchange (`LockFreeQueue`,
`Semaphore::tryAcquire()`). On x86-64, and on AArch64 with the LSE
instructions (Armv8.1 and later), each is one instruction. On AArch64 without
LSE, the Raspberry Pi 4 among them, each is an exclusive load and store
repeated until the store succeeds, with no per-caller bound on the repeats
while other threads write the same word. A build that does not fix the
instruction set calls a helper that chooses between the two forms on the
running CPU.

### RT-Safe Components

- **RingBuffer::tryPush/tryPop/tryPeek** - No atomics, O(1) operations, when `T`'s assignment is RT-safe
- **SPSCQueue::tryPush/tryPop** - One atomic load and store, no read-modify-write, when `T`'s assignment is RT-safe
- **LockFreeQueue::tryPopSoleConsumer** - Loads and stores only, when `T`'s move assignment is RT-safe
- **SpinLock::unlock/isLocked** - One atomic store or load
- **Semaphore::count** - Atomic load only
- **Latch::count** - Atomic load only
- **Barrier::expected/generation** - Atomic load only
- **DelegateU8 / Delegate** - No allocation; a call is one indirect call, RT-safe when its function is
- **cache::AlignCl** - Compile-time alignment only
- **ThreadPool / ThreadPoolLockFree::isValid/workerCount/workerConfigFailures/hasErrors** - Single atomic load
- **ThreadPool / ThreadPoolLockFree::threadsRunning** - Two atomic loads per worker, no lock

### RT-Dependent Components

- **LockFreeQueue::tryPush/tryPop** - No allocation, lock or syscall, and no wait on another thread. The compare-and-swap loop has no per-caller retry bound: a competing producer or consumer, or a spurious failure of the weak exchange, sends the call round again. The call runs `T`'s assignment and needs a lock-free `std::atomic<std::size_t>`
- **LockFreeQueue::close** - Two atomic updates, no loop in the source
- **Semaphore::tryAcquire** - Compare-and-swap loop with no per-caller retry bound while other threads take or return permits
- **Semaphore::release** - One atomic add and a load; a futex wake, a system call, while a thread is parked in `acquire()`
- **SpinLock::lock** - No system call or allocation, and no bound of its own on the wait: not fair, and a descheduled holder keeps every waiter spinning
- **SpinLock::tryLock** - One exchange, no loop in the source
- **Latch::tryWait** - One atomic load while the count is nonzero; a true result takes the mutex
- **Latch / Barrier construction** - Member initialisation only where the standard library builds its mutex and condition variable in place, as libstdc++ does on glibc
- **ThreadPoolLockFree::tryEnqueue/enqueueTask** - No allocation and no pool mutex: a `LockFreeQueue` push and one atomic load while every worker is busy. For an idle worker the call also advances the wake generation and issues a futex syscall. The push has no per-caller retry bound

### NOT RT-Safe Components

- **ThreadPool construction/destruction/shutdown** - Thread creation/joining
- **ThreadPool::enqueueTask/tryEnqueue** - Mutex lock, std::queue allocation
- **ThreadPoolLockFree construction/destruction/shutdown** - Thread creation and joining, queue allocation
- **ThreadPool / ThreadPoolLockFree::collectErrors** - Error mutex (a worker holds it while it records a failure); no allocation
- **RingBuffer/LockFreeQueue/SPSCQueue construction/destruction** - Buffer allocation
- **Semaphore::acquire/tryAcquireFor** - May block
- **Latch::countDown/wait/waitFor/arriveAndWait** - Mutex lock; the waits block, and the last count-down wakes the waiters
- **Barrier::arriveAndWait/arriveAndWaitFor/arriveAndDrop** - Mutex lock; the waits block, and the arrival that completes a phase wakes the waiters
- **applyThreadConfig / setThreadTimerSlackNs / WorkerSignalScope** - System calls

### Recommendations

1. **Pre-allocate at startup** - Create pools and queues before RT loop
2. **Use RingBuffer for single-threaded RT paths** - Zero synchronization overhead
3. **Use SPSCQueue for dedicated producer/consumer** - Minimal atomic overhead
4. **Use ThreadPoolLockFree for RT task dispatch** - No lock or allocation on enqueue, bounded queue; see its RT-safety table for the wake syscall
5. **Use the queues' `tryPush`/`tryPop` on RT paths** - They never block
6. **SpinLock for very short critical sections** - Only where every holder stays on its CPU for the whole hold; `tryLock()` on a real-time path
7. **Size the bounded queues for the worst burst** - A full queue refuses the push; nothing grows after construction
8. **Profile under load** - Measure latency distributions

---

## 8. Building

```bash
# The library is built with the rest of the tree
docker compose run --rm -T dev-cuda make debug
```

A consumer names `utilities_concurrency` among its target's dependencies and
includes the headers by repository path
(`src/utilities/concurrency/inc/<Header>.hpp`). Code that must also build
for a microcontroller and needs only the delegates depends on
`utilities_concurrency_mcu` instead.

---

## 9. Testing

```bash
# Build first
docker compose run --rm -T dev-cuda make debug

# Run concurrency tests
docker compose run --rm -T dev-cuda ctest --test-dir build/hosted-x86_64-debug -L concurrency

# Benchmarks are not part of ctest: build release, then run the binary
docker compose run --rm -T dev-cuda make release
docker compose run --rm -T dev-cuda ./build/hosted-x86_64-release/bin/ptests/Concurrency_PTEST --repeats 15 --csv results.csv
```

### Test Organization

| Module               | Test File                      | Tests | Coverage                                            |
| -------------------- | ------------------------------ | ----- | --------------------------------------------------- |
| Both pools           | `PoolContract_uTest.cpp`       | 44    | Lifecycle, task execution, errors, worker identity  |
| PoolBase             | `PoolBase_uTest.cpp`           | 4     | In-flight sweep, one tally per worker, error record |
| ThreadPoolLockFree   | `ThreadPoolLockFree_uTest.cpp` | 12    | Capacity, producers, close, sleep, wake, shutdown   |
| ThreadConfig         | `ThreadConfig_uTest.cpp`       | 5     | Affinity, name, refused settings, timer slack       |
| LockFreeQueue        | `LockFreeQueue_uTest.cpp`      | 30    | Push/pop, capacity, index wrap, close, MPMC         |
| SPSCQueue            | `SPSCQueue_uTest.cpp`          | 12    | Push/pop, capacity, index wrap, size, copy and move |
| RingBuffer           | `RingBuffer_uTest.cpp`         | 12    | Push/pop, peek, clear, wraparound, copy and move    |
| ringOccupancy        | `RingIndex_uTest.cpp`          | 3     | Cursor distance across index wrap, split snapshots  |
| RingStorage          | `RingStorage_uTest.cpp`        | 6     | Slot construction and destruction order, alignment  |
| deadlineAfter        | `Deadline_uTest.cpp`           | 4     | Ordinary, zero and negative timeouts, saturation    |
| Semaphore            | `Semaphore_uTest.cpp`          | 16    | Acquire/release, timeout, sleep, wake-all, bound    |
| SpinLock             | `SpinLock_uTest.cpp`           | 6     | Lock/unlock, mutual exclusion, std::lock_guard      |
| Latch                | `Latch_uTest.cpp`              | 21    | Countdown, wait, arrive-and-wait, lifetime          |
| Barrier              | `Barrier_uTest.cpp`            | 10    | Phases, generations, drop, blocking until the last  |
| DelegateU8, Delegate | `Delegate_uTest.cpp`           | 6     | Construction, invocation, null and void forms       |
| AlignCl              | `Cache_uTest.cpp`              | 1     | Alignment verification                              |

The 192 cases include each `PoolContract` case once per pool. Nine of them
interpose `pthread_create` or the allocation functions, which a sanitizer
runtime owns, and are skipped under the sanitizer presets.

Threaded cases share helpers under `utst/support/`: bounded waits
(`Waiting.hpp`), a thread owner that ends a case in bounded time (`Crew.hpp`),
thread identity and sleep checks (`ThreadProbe.hpp`), task bodies for the
pools (`PoolTasks.hpp`), a staged thread-start or allocation failure
(`ThreadStartFault.hpp`), a count of the process's `sched_yield` calls
(`YieldCount.hpp`), and the queues' probes: a producer held between
claiming a cell and storing into it (`QueueAccess.hpp`), a third thread
reading the size (`SizeReader.hpp`), an element that counts its copies and
moves (`MoveTracking.hpp`) and one that checks its alignment
(`AlignProbe.hpp`).

The benchmark's contended cases run through `ptst/support/Contended.hpp`:
the threads start before the measurement, the figure is one thread's time
per operation, and each thread reports how many of its operations succeeded.
The interface library's benchmark uses the same header.

---

## 10. See Also

- **Benchmarking Library** ([Vernier](https://github.com/apexedgesystems/vernier)) - Performance measurement
- **Diagnostics Library** (`utilities/diagnostics`) - System monitoring
- **Helpers Library** (`utilities/helpers`) - Utility functions
