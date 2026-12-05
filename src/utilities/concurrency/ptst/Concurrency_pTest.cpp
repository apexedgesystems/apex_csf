/**
 * @file Concurrency_pTest.cpp
 * @brief Performance tests for concurrency primitives.
 *
 * Measures:
 *  - LockFreeQueue push/pop (single-thread and MPMC contention)
 *  - SPSCQueue push/pop (single-thread and producer-consumer)
 *  - RingBuffer push/pop (single-thread, no atomics)
 *  - SpinLock lock/unlock (uncontended and contended, with std::mutex under the
 *    same contention as the reference)
 *  - Semaphore tryAcquire/release (uncontended, and contended with fewer
 *    permits than threads)
 *  - Latch round of four threads and tryWait on a triggered latch
 *  - Barrier phase of four threads
 *  - ThreadPool / ThreadPoolLockFree enqueue cost with busy workers, time
 *    from an enqueue to the task starting on a sleeping worker, drain time
 *    per queued task (one and four workers), and the cost of an enqueue the
 *    full ring refuses
 *  - ThreadPoolLockFree threadsRunning() with parked workers and with task
 *    chains running
 *  - Both pools' cost of a task's whole trip through a queue that stays in
 *    cache, with the producer's share
 *  - Both pools' enqueue cost of one producer among several, the lock-free
 *    pool's drain of failing tasks, the queue's refused push and pop, tryLock,
 *    a semaphore hand-off, countDown, and the harness's own cost per call
 *
 * Every measuring case writes one CSV row. Per-operation times in the summary
 * lines come from the measured call rate. The contention cases run
 * `--threads N` threads, four when the flag is not given; their threads start
 * before the measurement, and their figure is one thread's time per operation.
 *
 * Every case checks that the operations it timed did what its name says: a
 * push was accepted, a refusal refused, a queued task ran. A case that
 * cannot fail that way (a blocking call that returns only when it is done)
 * says so in its comment.
 *
 * Usage:
 *   ./Concurrency_PTEST --csv results.csv
 *   ./Concurrency_PTEST --quick
 *   ./Concurrency_PTEST --profile perf --gtest_filter="*SpinLock*"
 */

#include "src/bench/inc/Perf.hpp"
#include "src/utilities/concurrency/inc/Barrier.hpp"
#include "src/utilities/concurrency/inc/Cache.hpp"
#include "src/utilities/concurrency/inc/Latch.hpp"
#include "src/utilities/concurrency/inc/LockFreeQueue.hpp"
#include "src/utilities/concurrency/inc/RingBuffer.hpp"
#include "src/utilities/concurrency/inc/SPSCQueue.hpp"
#include "src/utilities/concurrency/inc/Semaphore.hpp"
#include "src/utilities/concurrency/inc/SpinLock.hpp"
#include "src/utilities/concurrency/inc/ThreadPool.hpp"
#include "src/utilities/concurrency/inc/ThreadPoolLockFree.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ub = vernier::bench;

using apex::concurrency::Barrier;
using apex::concurrency::DelegateU8;
using apex::concurrency::Latch;
using apex::concurrency::LockFreeQueue;
using apex::concurrency::PoolStatus;
using apex::concurrency::RingBuffer;
using apex::concurrency::Semaphore;
using apex::concurrency::SpinLock;
using apex::concurrency::SPSCQueue;
using apex::concurrency::ThreadPool;
using apex::concurrency::ThreadPoolLockFree;

namespace {

/// This binary's default for `--threads`: a contention case with one thread
/// has nobody to contend with.
constexpr int DEFAULT_THREADS = 4;

/// Failed tries in a row before a spinning thread offers its core. On cores
/// of their own two threads never get there; it keeps a case moving when
/// threads outnumber cores.
constexpr std::size_t RETRIES_BEFORE_YIELD = 4096;

/// Nanoseconds per operation from a result's call rate. A call that performs
/// several operations passes how many.
double nsPerOp(const ub::PerfResult& result, double opsPerCall = 1.0) {
  const double OPS_PER_SECOND = result.callsPerSecond * opsPerCall;
  return (OPS_PER_SECOND > 0.0) ? 1e9 / OPS_PER_SECOND : 0.0;
}

/// Calls a throughput loop makes to its operation: `cycles()` in each of `repeats()` repeats.
std::size_t timedCalls(const ub::PerfCase& perf) {
  return static_cast<std::size_t>(perf.cycles()) * static_cast<std::size_t>(perf.repeats());
}

/// Waits for `ready()` without sleeping on it. The core is offered between
/// looks, so the wait also ends when threads outnumber cores.
template <class Ready> void spinUntil(Ready ready) {
  while (!ready()) {
    std::this_thread::yield();
  }
}

/* ----------------------------- Contended rounds ----------------------------- */

/// What the crew of a contended case and its measuring thread share. Each word is written once
/// a round, on a line of its own, so none of them rides on a line the operation contends for.
struct ContendedRounds {
  apex::concurrency::cache::AlignCl<std::atomic<std::uint64_t>> opened{0}; ///< Rounds opened.
  apex::concurrency::cache::AlignCl<std::atomic<int>> reported{0};  ///< Threads done this round.
  apex::concurrency::cache::AlignCl<std::atomic<bool>> stop{false}; ///< Ends the crew.
  apex::concurrency::cache::AlignCl<std::atomic<std::uint64_t>> succeeded{0}; ///< Operations.
};

/// A contended case's timing with what its operations did.
struct ContendedResult {
  ub::PerfResult perf;
  std::uint64_t attempted{0}; ///< Operations run, the warmup round included.
  std::uint64_t succeeded{0}; ///< Those of them that returned true.
};

/**
 * @brief Wall time of one thread's operation while `threads()` threads run it at once.
 *
 * The threads start before the measurement and stay until it is over. A round opens for all of
 * them at once; each runs `cycles()` operations and reports in, and the round ends when the last
 * has. A round therefore times the contended operations and no thread start or join. The threads
 * and the measuring thread wait by offering their cores, so no wake is in the figure.
 *
 * The harness divides a round's time by `cycles()`: the result is the time one thread takes for
 * one operation of its own while the others run theirs, and `threads()` operations complete in
 * that time across the crew.
 *
 * `op` returns whether it did what the case times. A thread counts its own successes in a local
 * and adds them to the shared total once a round, after its last operation.
 */
template <class Op> ContendedResult measureContended(ub::PerfCase& perf, Op op, const char* label) {
  const int THREADS = perf.threads();
  const int CYCLES = perf.cycles();
  ContendedRounds rounds;

  std::vector<std::thread> crew;
  crew.reserve(static_cast<std::size_t>(THREADS));
  for (int t = 0; t < THREADS; ++t) {
    crew.emplace_back([&rounds, &op, CYCLES] {
      std::uint64_t seen = 0;
      for (;;) {
        spinUntil([&] {
          return rounds.opened.value.load(std::memory_order_acquire) != seen ||
                 rounds.stop.value.load(std::memory_order_acquire);
        });
        if (rounds.stop.value.load(std::memory_order_acquire)) {
          return;
        }
        ++seen;
        std::uint64_t succeeded = 0;
        for (int i = 0; i < CYCLES; ++i) {
          succeeded += op() ? 1U : 0U;
        }
        rounds.succeeded.value.fetch_add(succeeded, std::memory_order_relaxed);
        rounds.reported.value.fetch_add(1, std::memory_order_release);
      }
    });
  }

  const auto ROUND = [&rounds, THREADS] {
    rounds.reported.value.store(0, std::memory_order_release);
    rounds.opened.value.fetch_add(1, std::memory_order_release);
    spinUntil([&] { return rounds.reported.value.load(std::memory_order_acquire) == THREADS; });
  };

  ROUND(); // warmup
  ContendedResult result;
  result.perf = perf.measured(ROUND, label);

  rounds.stop.value.store(true, std::memory_order_release);
  for (std::thread& member : crew) {
    member.join();
  }
  result.attempted = static_cast<std::uint64_t>(THREADS) * static_cast<std::uint64_t>(CYCLES) *
                     (static_cast<std::uint64_t>(perf.repeats()) + 1);
  result.succeeded = rounds.succeeded.value.load(std::memory_order_acquire);
  return result;
}

/* ----------------------------- Pool drain ----------------------------- */

/// One round's gate. Each worker runs one gate task and stays in it until the
/// round opens.
struct DrainGate {
  std::atomic<bool> open{false};
  std::atomic<int> held{0};                  ///< Workers inside this gate.
  const std::atomic<bool>* abandon{nullptr}; ///< Releases every gate at teardown.
};

std::uint8_t holdAtGate(void* context) noexcept {
  auto* gate = static_cast<DrainGate*>(context);
  gate->held.fetch_add(1, std::memory_order_release);
  spinUntil([gate] {
    return gate->open.load(std::memory_order_acquire) ||
           gate->abandon->load(std::memory_order_acquire);
  });
  return 0;
}

/// Holds a worker for a whole measurement. It parks until the gate opens, so a held worker
/// takes no core from the threads being measured.
std::uint8_t parkAtGate(void* context) noexcept {
  auto* gate = static_cast<DrainGate*>(context);
  gate->held.fetch_add(1, std::memory_order_release);
  gate->open.wait(false, std::memory_order_acquire);
  return 0;
}

/// Opens a gate, for workers that spin at it and for workers parked at it.
void openGate(DrainGate& gate) noexcept {
  gate.open.store(true, std::memory_order_release);
  gate.open.notify_all();
}

std::uint8_t doNothing(void* /*context*/) noexcept { return 0; }

/// Measured rounds plus one warmup round.
std::size_t drainRounds(const ub::PerfCase& perf) {
  return static_cast<std::size_t>(perf.repeats()) + 1;
}

/// Tasks a drain case queues before it measures: every round's work and one
/// gate per worker before each round and after the last.
std::size_t drainTasks(const ub::PerfCase& perf, int workers) {
  const std::size_t ROUNDS = drainRounds(perf);
  return ROUNDS * static_cast<std::size_t>(perf.cycles()) +
         (ROUNDS + 1) * static_cast<std::size_t>(workers);
}

/**
 * @brief Wall time per task for the workers to drain work already queued.
 *
 * Every round's tasks are queued before the measurement, each round behind
 * one gate task per worker. Opening a round's gates lets all workers go at
 * once, and the round ends when every worker is inside the next round's
 * gate, which a worker reaches only after the round's last task returned. A
 * round therefore times the workers taking and running `cycles()` tasks
 * (`work`, a task that does nothing unless the case passes another), and none
 * of the producer's work. Workers and the measuring
 * thread spin at the gates, so no wake is in the figure.
 */
template <class Pool>
void measureDrain(ub::PerfCase& perf, Pool& pool, int workers,
                  DelegateU8 work = DelegateU8{&doNothing, nullptr}) {
  ASSERT_TRUE(pool.isValid());

  const std::size_t ROUNDS = drainRounds(perf);
  std::atomic<bool> abandon{false};
  std::deque<DrainGate> gates(ROUNDS + 1);
  for (DrainGate& gate : gates) {
    gate.abandon = &abandon;
  }

  bool queued = true;
  const auto QUEUE = [&](const char* label, DelegateU8 task) {
    queued = (pool.tryEnqueue(label, task) == PoolStatus::SUCCESS) && queued;
  };
  const auto QUEUE_GATE = [&](DrainGate& gate) {
    for (int w = 0; w < workers; ++w) {
      QUEUE("gate", DelegateU8{&holdAtGate, &gate});
    }
  };

  QUEUE_GATE(gates[0]);
  for (std::size_t round = 0; round < ROUNDS; ++round) {
    for (int i = 0; i < perf.cycles(); ++i) {
      QUEUE("task", work);
    }
    QUEUE_GATE(gates[round + 1]);
  }
  if (!queued) {
    abandon.store(true, std::memory_order_release);
    pool.shutdown();
    FAIL() << "the pool refused part of the drain workload";
  }
  spinUntil([&] { return gates[0].held.load(std::memory_order_acquire) == workers; });

  std::size_t round = 0;
  const auto DRAIN_ROUND = [&] {
    gates[round].open.store(true, std::memory_order_release);
    ++round;
    spinUntil([&] { return gates[round].held.load(std::memory_order_acquire) == workers; });
  };

  DRAIN_ROUND(); // warmup
  const ub::PerfResult RESULT = perf.measured(DRAIN_ROUND, "drain");

  abandon.store(true, std::memory_order_release);
  pool.shutdown();

  std::printf("\n%s drain (%d worker%s): %.0f tasks/s, %.1f ns of wall time per task\n",
              perf.testName().c_str(), workers, (workers == 1) ? "" : "s", RESULT.callsPerSecond,
              nsPerOp(RESULT));
}

/* ----------------------------- Pool producers ----------------------------- */

std::uint8_t countRun(void* context) noexcept {
  static_cast<std::atomic<std::size_t>*>(context)->fetch_add(1, std::memory_order_relaxed);
  return 0;
}

std::uint8_t failAlways(void* /*context*/) noexcept { return 1; }

/// Tasks a producers case offers: every round of every producer.
std::size_t producerTasks(const ub::PerfCase& perf) {
  return drainRounds(perf) * static_cast<std::size_t>(perf.cycles()) *
         static_cast<std::size_t>(perf.threads());
}

/**
 * @brief One producer's cost of an enqueue while `threads()` producers offer tasks at once.
 *
 * The workers are held at a gate for the whole measurement, as in the busy-pool case, so a round
 * times the producers' enqueues against each other and no worker's share. The tasks run when the
 * gate opens at the end and count themselves there: a task the pool refused or lost shows as a
 * count short of what was offered.
 */
template <class Pool>
void measureEnqueueFromProducers(ub::PerfCase& perf, Pool& pool, int workers) {
  ASSERT_TRUE(pool.isValid());

  DrainGate gate;
  bool held = true;
  for (int w = 0; w < workers; ++w) {
    held = (pool.tryEnqueue("gate", DelegateU8{&parkAtGate, &gate}) == PoolStatus::SUCCESS) && held;
  }
  if (!held) {
    openGate(gate);
    pool.shutdown();
    FAIL() << "the pool refused the gate tasks";
  }
  spinUntil([&] { return gate.held.load(std::memory_order_acquire) == workers; });

  std::atomic<std::size_t> ran{0};
  const ContendedResult RESULT = measureContended(
      perf,
      [&] { return pool.tryEnqueue("task", DelegateU8{&countRun, &ran}) == PoolStatus::SUCCESS; },
      "enqueue");

  openGate(gate);
  pool.shutdown();

  EXPECT_EQ(RESULT.succeeded, RESULT.attempted) << "the pool refused an offered task";
  EXPECT_EQ(ran.load(std::memory_order_acquire), producerTasks(perf))
      << "an offered task did not run";
  std::printf("\n%s (%d producers, %d busy workers): %.1f ns per enqueue of one producer\n",
              perf.testName().c_str(), perf.threads(), workers, nsPerOp(RESULT.perf));
}

/* ----------------------------- Pool enqueue ----------------------------- */

/**
 * @brief Producer cost of an enqueue while every worker is busy.
 *
 * The workers are parked at a gate for the whole measurement, so a pass times
 * `cycles()` enqueues and nothing beside them: no worker takes a task, goes
 * idle or uses a core while the producer runs. The queued tasks run when the gate
 * opens at the end. The lock-free pool's ring is sized for all of them, so
 * each cell is written once and not reused. The mutex pool's queue grows
 * through the measurement: with libstdc++ it allocates a block for every 21
 * tasks, and that allocation's share is in its figure.
 */
template <class Pool> void measureEnqueueToBusyPool(ub::PerfCase& perf, Pool& pool, int workers) {
  ASSERT_TRUE(pool.isValid());

  DrainGate gate;
  bool held = true;
  for (int w = 0; w < workers; ++w) {
    held = (pool.tryEnqueue("gate", DelegateU8{&parkAtGate, &gate}) == PoolStatus::SUCCESS) && held;
  }
  if (!held) {
    openGate(gate);
    pool.shutdown();
    FAIL() << "the pool refused the gate tasks";
  }
  spinUntil([&] { return gate.held.load(std::memory_order_acquire) == workers; });

  std::size_t refused = 0;
  const auto PASS = [&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      if (pool.tryEnqueue("task", DelegateU8{&doNothing, nullptr}) != PoolStatus::SUCCESS) {
        ++refused;
      }
    }
  };

  PASS(); // warmup
  const ub::PerfResult RESULT = perf.measured(PASS, "enqueue");

  openGate(gate);
  pool.shutdown();

  EXPECT_EQ(refused, 0U) << "the pool refused part of the workload";
  std::printf("\n%s (%d busy workers): %.0f enqueues/s (%.1f ns per enqueue)\n",
              perf.testName().c_str(), workers, RESULT.callsPerSecond, nsPerOp(RESULT));
}

/* ----------------------------- Pool round trip ----------------------------- */

/// Slots of the ring the round-trip cases reuse: 4,096 cells of one cache line each are 256 KiB,
/// which stays in the second-level cache of the hosts these cases run on.
constexpr std::size_t ROUND_TRIP_RING = 4096;

/// Tasks one round of a round-trip case sends: the ring, less the gate tasks that follow them.
constexpr int roundTripTasks(int workers) { return static_cast<int>(ROUND_TRIP_RING) - workers; }

/// The harness object of a round-trip case: the run's settings with one round's task count as
/// the cycles, so the harness's per-call figure is per task whatever `--cycles` says.
ub::PerfCase roundTripCase(int workers) {
  ub::PerfConfig cfg = ub::detail::getPerfConfig();
  cfg.cycles = roundTripTasks(workers);
  const ::testing::TestInfo* const INFO = ::testing::UnitTest::GetInstance()->current_test_info();
  return ub::makePerfCaseWithProfiler(std::string(INFO->test_suite_name()) + "." + INFO->name(),
                                      cfg);
}

/**
 * @brief A task's whole trip through a pool whose queue stays in cache.
 *
 * The enqueue cases write each queue slot once, in a queue as large as their whole workload, so
 * every enqueue also pays for memory the producer has not touched; the drain cases walk the same
 * kind of queue. Here the queue is small and reused. A round starts with the workers parked at a
 * gate and the queue empty; the producer sends a queue's worth of tasks, then the workers are let
 * go and the round ends when they have run them all and are parked at the next gate. The slots a
 * round writes are the ones the round before wrote.
 *
 * The harness times the round: its figure is one task's cost from enqueue to completion,
 * across the producer and the workers, with one wake of each worker spread over the round. The
 * producer's share is timed beside it and printed.
 */
template <class Pool> void measureRoundTrip(ub::PerfCase& perf, Pool& pool, int workers) {
  ASSERT_TRUE(pool.isValid());

  const int TASKS = roundTripTasks(workers);
  const std::size_t ROUNDS = drainRounds(perf);
  std::deque<DrainGate> gates(ROUNDS + 1);

  std::size_t refused = 0;
  const auto QUEUE = [&](const char* label, DelegateU8 task) {
    if (pool.tryEnqueue(label, task) != PoolStatus::SUCCESS) {
      ++refused;
    }
  };
  const auto QUEUE_GATE = [&](DrainGate& gate) {
    for (int w = 0; w < workers; ++w) {
      QUEUE("gate", DelegateU8{&parkAtGate, &gate});
    }
  };

  QUEUE_GATE(gates[0]);
  spinUntil([&] { return gates[0].held.load(std::memory_order_acquire) == workers; });

  std::size_t round = 0;
  std::chrono::steady_clock::duration producing{};
  const auto ROUND = [&] {
    const auto START = std::chrono::steady_clock::now();
    for (int i = 0; i < TASKS; ++i) {
      QUEUE("task", DelegateU8{&doNothing, nullptr});
    }
    producing += std::chrono::steady_clock::now() - START;
    QUEUE_GATE(gates[round + 1]);
    openGate(gates[round]);
    ++round;
    spinUntil([&] { return gates[round].held.load(std::memory_order_acquire) == workers; });
  };

  ROUND(); // warmup
  producing = {};
  const ub::PerfResult RESULT = perf.measured(ROUND, "round_trip");

  openGate(gates[round]);
  pool.shutdown();

  EXPECT_EQ(refused, 0U) << "the pool refused part of a round";
  const double PRODUCER_NS =
      static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(producing).count()) /
      (static_cast<double>(perf.repeats()) * TASKS);
  std::printf("\n%s (%d workers, %d tasks a round): %.1f ns per task for the whole trip, "
              "%.1f ns of it the producer's enqueue\n",
              perf.testName().c_str(), workers, TASKS, nsPerOp(RESULT), PRODUCER_NS);
}

/* ----------------------------- Pool in-flight query ----------------------------- */

/**
 * @brief threadsRunning() on a pool whose workers are parked.
 *
 * Nothing writes the pool's task counts while the caller reads them, so the
 * figure is the query's own work: it grows with the worker count where the
 * pool keeps one count per worker.
 */
template <class Pool> void measureInFlightQueryIdle(ub::PerfCase& perf, Pool& pool, int workers) {
  ASSERT_TRUE(pool.isValid());
  constexpr auto PARK_SETTLE = std::chrono::milliseconds(20);
  std::this_thread::sleep_for(PARK_SETTLE);

  std::size_t busy = 0;
  const auto QUERY = [&] { busy += pool.threadsRunning() ? 1U : 0U; };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      QUERY();
    }
  });
  const ub::PerfResult RESULT = perf.throughputLoop(QUERY, "query");
  pool.shutdown();

  EXPECT_EQ(busy, 0U) << "an idle pool reported a task in flight";
  std::printf("\n%s (%d parked worker%s): %.1f ns per query\n", perf.testName().c_str(), workers,
              (workers == 1) ? "" : "s", nsPerOp(RESULT));
}

/// A task that puts itself back on its pool until told to stop: one queued
/// task is a chain that keeps the pool starting and finishing tasks for as
/// long as a case needs. A bounded pool answers QUEUE_FULL while a worker
/// descheduled inside a dequeue holds the ring cell the producers have come
/// round to; the task counts that once and tries again until the pool takes
/// it, so the chain outlives the refusal. Any other refusal ends the chain
/// and is counted. Neither count is written while the chains run unrefused.
template <class Pool> struct Recirculating {
  Pool* pool{nullptr};
  std::atomic<bool> stop{false};
  std::atomic<std::size_t> retried{0};
  std::atomic<std::size_t> lost{0};

  static std::uint8_t run(void* context) noexcept {
    auto* self = static_cast<Recirculating*>(context);
    bool refused = false;
    while (!self->stop.load(std::memory_order_acquire)) {
      const PoolStatus STATUS =
          self->pool->tryEnqueue("again", DelegateU8{&Recirculating::run, self});
      if (STATUS == PoolStatus::SUCCESS) {
        break;
      }
      if (STATUS != PoolStatus::QUEUE_FULL) {
        self->lost.fetch_add(1, std::memory_order_relaxed);
        break;
      }
      if (!refused) {
        refused = true;
        self->retried.fetch_add(1, std::memory_order_relaxed);
      }
    }
    return 0;
  }
};

/**
 * @brief threadsRunning() while the pool starts and finishes tasks.
 *
 * One task chain per worker keeps putting itself back on the pool, so the
 * pool's task counts are written as fast as it can run the chains while the
 * caller reads them. A chain may move between workers: the case keeps as
 * many chains alive as there are workers and does not establish that every
 * worker takes part at every moment. A chain whose re-enqueue the pool
 * refuses as full tries again, and the case reports how many did. The figure
 * is the query with the cache traffic that costs it. The answer may be
 * either value: between two tasks a pool has none in flight.
 */
template <class Pool> void measureInFlightQueryBusy(ub::PerfCase& perf, Pool& pool, int workers) {
  ASSERT_TRUE(pool.isValid());

  Recirculating<Pool> task;
  task.pool = &pool;
  bool queued = true;
  for (int w = 0; w < workers; ++w) {
    queued = (pool.tryEnqueue("again", DelegateU8{&Recirculating<Pool>::run, &task}) ==
              PoolStatus::SUCCESS) &&
             queued;
  }

  std::size_t busy = 0;
  const auto QUERY = [&] { busy += pool.threadsRunning() ? 1U : 0U; };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      QUERY();
    }
  });
  busy = 0;
  const ub::PerfResult RESULT = perf.throughputLoop(QUERY, "query");

  // Read before the stop: a chain that looked before it and re-enqueues
  // after the pool closes is refused by design.
  const std::size_t LOST = task.lost.load(std::memory_order_relaxed);
  const std::size_t RETRIED = task.retried.load(std::memory_order_relaxed);
  task.stop.store(true, std::memory_order_release);
  pool.shutdown();

  EXPECT_TRUE(queued) << "the pool refused the recirculating tasks";
  EXPECT_EQ(LOST, 0U) << "a task chain ended during the measurement";
  const std::size_t QUERIES = timedCalls(perf);
  std::printf("\n%s (%d task chains on %d workers): %.1f ns per query, %zu of %zu saw a task "
              "in flight, %zu re-enqueues refused as full and retried\n",
              perf.testName().c_str(), workers, workers, nsPerOp(RESULT), busy, QUERIES, RETRIED);
}

/// When a wake-latency sample's task started, written by the worker.
struct WakeSample {
  std::atomic<bool> started{false};
  std::chrono::steady_clock::time_point at;

  static std::uint8_t stamp(void* context) noexcept {
    auto* sample = static_cast<WakeSample*>(context);
    sample->at = std::chrono::steady_clock::now();
    sample->started.store(true, std::memory_order_release);
    return 0;
  }
};

/**
 * @brief Time from an enqueue to the task starting on a worker that was asleep.
 *
 * Each sample enqueues one task to a one-worker pool that has had nothing
 * to do for WAKE_SETTLE, long enough for the worker to be parked, and takes
 * the time from just before the enqueue to the task's first instruction.
 * The pause between samples is not measured, which the harness's own loops
 * cannot leave out, so the case times itself: a repeat is the median of its
 * samples, and the row is built from the repeats like any other.
 */
template <class Pool> void measureWakeLatency(ub::PerfCase& perf, Pool& pool) {
  ASSERT_TRUE(pool.isValid());
  constexpr auto WAKE_SETTLE = std::chrono::microseconds(200);
  const int SAMPLES = std::min(perf.cycles(), 1000);

  std::vector<double> repeatMediansUs;
  repeatMediansUs.reserve(static_cast<std::size_t>(perf.repeats()));
  std::vector<double> samplesUs(static_cast<std::size_t>(SAMPLES));
  WakeSample sample;

  for (int repeat = -1; repeat < perf.repeats(); ++repeat) { // repeat -1 is the warmup
    for (double& latencyUs : samplesUs) {
      std::this_thread::sleep_for(WAKE_SETTLE);
      sample.started.store(false, std::memory_order_release);
      const auto BEFORE = std::chrono::steady_clock::now();
      if (pool.tryEnqueue("wake", DelegateU8{&WakeSample::stamp, &sample}) != PoolStatus::SUCCESS) {
        pool.shutdown();
        FAIL() << "the pool refused a task";
      }
      spinUntil([&] { return sample.started.load(std::memory_order_acquire); });
      latencyUs = std::chrono::duration<double, std::micro>(sample.at - BEFORE).count();
    }
    if (repeat >= 0) {
      std::sort(samplesUs.begin(), samplesUs.end());
      repeatMediansUs.push_back(samplesUs[samplesUs.size() / 2]);
    }
  }
  pool.shutdown();

  const ub::Stats STATS = ub::summarize(repeatMediansUs);
  const double PER_SECOND = (STATS.median > 0.0) ? 1e6 / STATS.median : 0.0;
  ub::PerfRegistry::instance().set(
      ub::buildPerfRow(perf.testName(), perf.config(), 1, 1, STATS, PER_SECOND));

  std::printf("\n%s: %.2f us from enqueue to task start (median of %d repeats of %d samples; "
              "repeats from %.2f to %.2f us)\n",
              perf.testName().c_str(), STATS.median, perf.repeats(), SAMPLES, STATS.min, STATS.max);
}

} // namespace

/* ----------------------------- Harness Reference ----------------------------- */

/**
 * @brief The harness's own cost per call: an operation that only writes a local.
 *
 * Every throughput case pays this for the call through the harness's function object. A case
 * whose figure is a few nanoseconds is read against it.
 */
PERF_TEST(Harness, EmptyOperation) {
  UB_PERF_GUARD(perf);

  volatile int sink = 0;
  auto result = perf.throughputLoop([&] { sink = 42; }, "empty");

  std::printf("\nHarness empty operation: %.1f ns per call\n", nsPerOp(result));
}

/* ----------------------------- LockFreeQueue Tests ----------------------------- */

/**
 * @brief Single-threaded LockFreeQueue throughput.
 *
 * A push and a pop on one thread: the queue's cost with no other thread on its lines.
 */
PERF_TEST(LockFreeQueue, SingleThreadThroughput) {
  UB_PERF_GUARD(perf);

  LockFreeQueue<int> queue(1024);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      (void)queue.tryPush(i);
      int out = 0;
      (void)queue.tryPop(out);
    }
  });

  volatile int sink = 0;
  std::size_t pairs = 0;
  auto result = perf.throughputLoop(
      [&] {
        const bool PUSHED = queue.tryPush(42);
        int out = 0;
        const bool POPPED = queue.tryPop(out);
        pairs += static_cast<std::size_t>(PUSHED & POPPED);
        sink = out;
      },
      "push_pop");

  EXPECT_EQ(pairs, timedCalls(perf)) << "a push or a pop was refused";
  std::printf("\nLockFreeQueue single-thread: %.0f push+pop pairs/s (%.1f ns per pair)\n",
              result.callsPerSecond, nsPerOp(result));
}

/**
 * @brief Multi-producer multi-consumer LockFreeQueue throughput.
 *
 * Every thread pushes and pops on one queue. The threads share nothing else:
 * a counter of their own would put a second contended line beside the queue's
 * cursors and the case would time both.
 *
 * A thread that pushed pops until it gets an element, its own or another's: a pop can fail
 * while the producer ahead of it is still storing, and an element left behind each time would
 * fill the ring over a long run and turn the case into one that times refused pushes. A push is
 * refused only at a cell a consumer still holds; the case prints how many were.
 */
PERF_TEST(LockFreeQueue, MPMCContention) {
  UB_PERF_GUARD(perf);

  LockFreeQueue<int> queue(4096);

  const ContendedResult RESULT = measureContended(
      perf,
      [&] {
        if (!queue.tryPush(42)) {
          return false;
        }
        int out = 0;
        std::size_t misses = 0;
        while (!queue.tryPop(out)) {
          if (++misses == RETRIES_BEFORE_YIELD) {
            std::this_thread::yield();
            misses = 0;
          }
        }
        return true;
      },
      "mpmc");

  std::printf("\nLockFreeQueue MPMC (%d threads): %.1f ns per push+pop of one thread, "
              "%.0f pairs/s across the threads\n",
              perf.threads(), nsPerOp(RESULT.perf), RESULT.perf.callsPerSecond * perf.threads());
  std::printf("%llu of %llu pushes accepted, each followed by a pop\n",
              static_cast<unsigned long long>(RESULT.succeeded),
              static_cast<unsigned long long>(RESULT.attempted));
  EXPECT_GT(RESULT.succeeded, 0U);
  EXPECT_EQ(queue.sizeApprox(), 0U) << "an element was pushed and never popped";
}

/**
 * @brief A push the full ring refuses.
 */
PERF_TEST(LockFreeQueue, RefusedPushWhenFull) {
  UB_PERF_GUARD(perf);

  LockFreeQueue<int> queue(16);
  while (queue.tryPush(1)) {
  }

  std::size_t accepted = 0;
  auto result = perf.throughputLoop(
      [&] {
        if (queue.tryPush(42)) {
          ++accepted;
        }
      },
      "refused_push");

  EXPECT_EQ(accepted, 0U);
  std::printf("\nLockFreeQueue refused push (full): %.1f ns per call\n", nsPerOp(result));
}

/**
 * @brief A pop the empty ring refuses.
 */
PERF_TEST(LockFreeQueue, RefusedPopWhenEmpty) {
  UB_PERF_GUARD(perf);

  LockFreeQueue<int> queue(16);

  std::size_t popped = 0;
  auto result = perf.throughputLoop(
      [&] {
        int out = 0;
        if (queue.tryPop(out)) {
          ++popped;
        }
      },
      "refused_pop");

  EXPECT_EQ(popped, 0U);
  std::printf("\nLockFreeQueue refused pop (empty): %.1f ns per call\n", nsPerOp(result));
}

/* ----------------------------- SPSCQueue Tests ----------------------------- */

/**
 * @brief Single-threaded SPSCQueue throughput.
 *
 * Measures the fast path where producer and consumer are the same thread.
 */
PERF_TEST(SPSCQueue, SingleThreadThroughput) {
  UB_PERF_GUARD(perf);

  SPSCQueue<int> queue(1024);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      (void)queue.tryPush(i);
      int out = 0;
      (void)queue.tryPop(out);
    }
  });

  volatile int sink = 0;
  std::size_t pairs = 0;
  auto result = perf.throughputLoop(
      [&] {
        const bool PUSHED = queue.tryPush(42);
        int out = 0;
        const bool POPPED = queue.tryPop(out);
        pairs += static_cast<std::size_t>(PUSHED & POPPED);
        sink = out;
      },
      "push_pop");

  EXPECT_EQ(pairs, timedCalls(perf)) << "a push or a pop was refused";
  std::printf("\nSPSCQueue single-thread: %.0f push+pop pairs/s (%.1f ns per pair)\n",
              result.callsPerSecond, nsPerOp(result));
}

/**
 * @brief SPSCQueue transfer between two threads: the intended use.
 *
 * A consumer thread pops for the whole case. One pass pushes `cycles()`
 * items and ends when the consumer has taken the last of them, so the
 * figure is the time per item moved from one thread to the other. Neither
 * side sleeps or enters the kernel while the other makes progress: the
 * producer retries a full queue and the consumer an empty one. The consumer
 * publishes its count with a plain store to a line of its own.
 */
PERF_TEST(SPSCQueue, ProducerConsumer) {
  UB_PERF_GUARD(perf);

  SPSCQueue<int> queue(4096);
  std::atomic<bool> done{false};
  apex::concurrency::cache::AlignCl<std::atomic<std::size_t>> consumed{0};

  std::thread consumer([&] {
    int value = 0;
    std::size_t taken = 0;
    std::size_t misses = 0;
    while (!done.load(std::memory_order_relaxed)) {
      if (queue.tryPop(value)) {
        consumed.value.store(++taken, std::memory_order_release);
        misses = 0;
      } else if (++misses == RETRIES_BEFORE_YIELD) {
        std::this_thread::yield();
        misses = 0;
      }
    }
  });

  std::size_t pushed = 0;
  const auto PASS = [&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      std::size_t misses = 0;
      while (!queue.tryPush(i)) {
        if (++misses == RETRIES_BEFORE_YIELD) {
          std::this_thread::yield();
          misses = 0;
        }
      }
    }
    pushed += static_cast<std::size_t>(perf.cycles());
    spinUntil([&] { return consumed.value.load(std::memory_order_acquire) == pushed; });
  };

  perf.warmup(PASS);
  auto result = perf.measured(PASS, "transfer");

  done.store(true);
  consumer.join();

  std::printf("\nSPSCQueue producer-consumer: %.0f items/s (%.1f ns per item)\n",
              result.callsPerSecond, nsPerOp(result));
}

/* ----------------------------- RingBuffer Tests ----------------------------- */

/**
 * @brief Single-threaded RingBuffer throughput.
 *
 * A push and a pop on the queue that has no atomics.
 */
PERF_TEST(RingBuffer, SingleThreadThroughput) {
  UB_PERF_GUARD(perf);

  RingBuffer<int> buffer(1024);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      (void)buffer.tryPush(i);
      int out = 0;
      (void)buffer.tryPop(out);
    }
  });

  volatile int sink = 0;
  std::size_t pairs = 0;
  auto result = perf.throughputLoop(
      [&] {
        const bool PUSHED = buffer.tryPush(42);
        int out = 0;
        const bool POPPED = buffer.tryPop(out);
        pairs += static_cast<std::size_t>(PUSHED & POPPED);
        sink = out;
      },
      "push_pop");

  EXPECT_EQ(pairs, timedCalls(perf)) << "a push or a pop was refused";
  std::printf("\nRingBuffer single-thread: %.0f push+pop pairs/s (%.1f ns per pair)\n",
              result.callsPerSecond, nsPerOp(result));
}

/* ----------------------------- SpinLock Tests ----------------------------- */

/**
 * @brief Uncontended SpinLock throughput.
 *
 * Measures lock/unlock cycle without contention. lock() returns only with the lock held, so
 * the case has no refusal to count: it checks that every call ran its critical section and
 * left the lock free. That the lock excludes is the contended case's check.
 */
PERF_TEST(SpinLock, Uncontended) {
  UB_PERF_GUARD(perf);

  SpinLock lock;

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      lock.lock();
      lock.unlock();
    }
  });

  volatile std::size_t sink = 0;
  auto result = perf.throughputLoop(
      [&] {
        lock.lock();
        sink = sink + 1;
        lock.unlock();
      },
      "lock_unlock");

  EXPECT_EQ(sink, timedCalls(perf));
  EXPECT_FALSE(lock.isLocked());
  std::printf("\nSpinLock uncontended: %.0f lock+unlock pairs/s (%.1f ns per pair)\n",
              result.callsPerSecond, nsPerOp(result));
}

/**
 * @brief Contended SpinLock throughput.
 *
 * Threads compete for the lock around one plain increment: the protected work
 * is as small as a critical section gets, and it is the lock that orders it.
 */
PERF_TEST(SpinLock, Contended) {
  UB_PERF_GUARD(perf);

  SpinLock lock;
  long long counter = 0;

  const ContendedResult RESULT = measureContended(
      perf,
      [&] {
        lock.lock();
        ++counter;
        lock.unlock();
        return true;
      },
      "contended");

  EXPECT_EQ(static_cast<std::uint64_t>(counter), RESULT.attempted) << "an increment was lost";
  std::printf("\nSpinLock contended (%d threads): %.1f ns per lock+unlock of one thread, "
              "%lld increments under the lock\n",
              perf.threads(), nsPerOp(RESULT.perf), counter);
}

/**
 * @brief std::mutex around the same increment, under the same contention.
 *
 * The figure SpinLock.Contended is read against: the lock a caller would use instead.
 */
PERF_TEST(SpinLock, StdMutexReference) {
  UB_PERF_GUARD(perf);

  std::mutex mutex;
  long long counter = 0;

  const ContendedResult RESULT = measureContended(
      perf,
      [&] {
        const std::lock_guard<std::mutex> GUARD(mutex);
        ++counter;
        return true;
      },
      "mutex");

  EXPECT_EQ(static_cast<std::uint64_t>(counter), RESULT.attempted) << "an increment was lost";
  std::printf("\nstd::mutex contended (%d threads): %.1f ns per lock+unlock of one thread, "
              "%lld increments under the lock\n",
              perf.threads(), nsPerOp(RESULT.perf), counter);
}

/**
 * @brief Uncontended tryLock and unlock, the form a caller that must not wait uses.
 */
PERF_TEST(SpinLock, TryLockUncontended) {
  UB_PERF_GUARD(perf);

  SpinLock lock;
  std::size_t refused = 0;

  auto result = perf.throughputLoop(
      [&] {
        if (lock.tryLock()) {
          lock.unlock();
        } else {
          ++refused;
        }
      },
      "try_lock_unlock");

  EXPECT_EQ(refused, 0U);
  std::printf("\nSpinLock tryLock uncontended: %.1f ns per tryLock+unlock\n", nsPerOp(result));
}

/**
 * @brief tryLock under contention: a thread that does not get the lock goes on without it.
 */
PERF_TEST(SpinLock, TryLockContended) {
  UB_PERF_GUARD(perf);

  SpinLock lock;
  long long counter = 0;

  const ContendedResult RESULT = measureContended(
      perf,
      [&] {
        if (!lock.tryLock()) {
          return false;
        }
        ++counter;
        lock.unlock();
        return true;
      },
      "try_lock");

  EXPECT_GT(RESULT.succeeded, 0U);
  EXPECT_EQ(static_cast<std::uint64_t>(counter), RESULT.succeeded)
      << "the increments under the lock are not the tries that got it";
  std::printf("\nSpinLock tryLock contended (%d threads): %.1f ns per try of one thread, "
              "%llu of %llu tries got the lock\n",
              perf.threads(), nsPerOp(RESULT.perf),
              static_cast<unsigned long long>(RESULT.succeeded),
              static_cast<unsigned long long>(RESULT.attempted));
}

/* ----------------------------- Semaphore Tests ----------------------------- */

/**
 * @brief Uncontended Semaphore tryAcquire and release: the path with no wait in it.
 */
PERF_TEST(Semaphore, Uncontended) {
  UB_PERF_GUARD(perf);

  Semaphore sem(1000);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      (void)sem.tryAcquire();
      sem.release();
    }
  });

  std::size_t refused = 0;
  auto result = perf.throughputLoop(
      [&] {
        if (sem.tryAcquire()) {
          sem.release();
        } else {
          ++refused;
        }
      },
      "acquire_release");

  EXPECT_EQ(refused, 0U);
  EXPECT_EQ(sem.count(), 1000U);
  std::printf("\nSemaphore uncontended: %.0f acquire+release pairs/s (%.1f ns per pair)\n",
              result.callsPerSecond, nsPerOp(result));
}

/**
 * @brief Semaphore tryAcquire and release with fewer permits than threads.
 *
 * Half as many permits as threads, so a try finds the semaphore empty part of the time and the
 * case covers both outcomes of the exchange. No thread parks: tryAcquire does not wait. The
 * threads share nothing but the semaphore.
 */
PERF_TEST(Semaphore, Contended) {
  UB_PERF_GUARD(perf);

  const int PERMITS = std::max(1, perf.threads() / 2);
  Semaphore sem(static_cast<std::size_t>(PERMITS));

  const ContendedResult RESULT = measureContended(
      perf,
      [&] {
        if (!sem.tryAcquire()) {
          return false;
        }
        sem.release();
        return true;
      },
      "try_release");

  std::printf("\nSemaphore contended (%d threads, %d permits): %.1f ns per try of one thread, "
              "%llu of %llu tries got a permit\n",
              perf.threads(), PERMITS, nsPerOp(RESULT.perf),
              static_cast<unsigned long long>(RESULT.succeeded),
              static_cast<unsigned long long>(RESULT.attempted));
  EXPECT_GT(RESULT.succeeded, 0U);
  EXPECT_EQ(sem.count(), static_cast<std::size_t>(PERMITS));
}

/**
 * @brief Semaphore hand-off between two threads.
 *
 * The measuring thread releases one semaphore and blocks on the other; its partner does the
 * mirror image. A call is one round trip: two releases and two blocking acquires, each side
 * waiting until the other releases. This is the path with the wait and the wake in it, which the
 * try cases do not reach. acquire() returns only with a permit, so a trip that returned was
 * handed over; both counts are zero again at the end.
 */
PERF_TEST(Semaphore, HandOff) {
  UB_PERF_GUARD(perf);

  Semaphore toPartner(0);
  Semaphore toCaller(0);
  std::atomic<bool> stop{false};

  std::thread partner([&] {
    for (;;) {
      toPartner.acquire();
      if (stop.load(std::memory_order_acquire)) {
        return;
      }
      toCaller.release();
    }
  });

  const auto TRIP = [&] {
    toPartner.release();
    toCaller.acquire();
  };

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      TRIP();
    }
  });
  auto result = perf.throughputLoop(TRIP, "hand_off");

  stop.store(true, std::memory_order_release);
  toPartner.release();
  partner.join();

  EXPECT_EQ(toPartner.count(), 0U);
  EXPECT_EQ(toCaller.count(), 0U);
  std::printf("\nSemaphore hand-off: %.1f ns per round trip of two threads\n", nsPerOp(result));
}

/* ----------------------------- Latch Tests ----------------------------- */

/**
 * @brief Latch round: four threads arrive at a fresh latch and all continue.
 *
 * Three helper threads live across the rounds and enter each round's latch
 * once it is published, so a round times the four arrivals and the wakes
 * and no thread creation. A latch is single use: every round has its own,
 * built before the measurement. The figure is the time per round with the
 * rounds back to back, not the delay from the last arrival to a waiter
 * running. arriveAndWait() returns only once all four have arrived; every
 * latch is checked to have triggered.
 */
PERF_TEST(Latch, Round) {
  UB_PERF_GUARD(perf);

  constexpr int PARTIES = 4;
  const std::size_t PASSES = static_cast<std::size_t>(perf.repeats()) + 1; // one warmup pass
  const std::size_t ROUNDS = PASSES * static_cast<std::size_t>(perf.cycles());

  std::deque<Latch> latches;
  for (std::size_t round = 0; round < ROUNDS; ++round) {
    latches.emplace_back(PARTIES);
  }

  std::atomic<std::size_t> published{0}; // Rounds the helpers may enter.
  std::vector<std::thread> helpers;
  helpers.reserve(PARTIES - 1);
  for (int t = 0; t < PARTIES - 1; ++t) {
    helpers.emplace_back([&] {
      for (std::size_t round = 0; round < ROUNDS; ++round) {
        spinUntil([&] { return published.load(std::memory_order_acquire) > round; });
        latches[round].arriveAndWait();
      }
    });
  }

  std::size_t next = 0;
  const auto PASS = [&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      published.store(next + 1, std::memory_order_release);
      latches[next].arriveAndWait();
      ++next;
    }
  };

  PASS(); // warmup
  auto result = perf.measured(PASS, "round");

  for (auto& helper : helpers) {
    helper.join();
  }

  EXPECT_EQ(next, ROUNDS);
  EXPECT_TRUE(std::all_of(latches.begin(), latches.end(),
                          [](const Latch& latch) { return latch.count() == 0; }));
  std::printf("\nLatch round (%d threads): %.0f rounds/s (%.1f us per round)\n", PARTIES,
              result.callsPerSecond, nsPerOp(result) / 1000.0);
}

/**
 * @brief Latch tryWait polling on a triggered latch: the true result, one
 *        atomic load and a mutex round trip. The nonzero-count path is the
 *        load alone.
 */
PERF_TEST(Latch, TryWaitThroughput) {
  UB_PERF_GUARD(perf);

  Latch latch(0); // Already triggered

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      volatile bool ready = latch.tryWait();
      (void)ready;
    }
  });

  std::size_t notReady = 0;
  auto result = perf.throughputLoop([&] { notReady += latch.tryWait() ? 0U : 1U; }, "tryWait");

  EXPECT_EQ(notReady, 0U);
  std::printf("\nLatch tryWait (triggered, mutex round trip): %.0f ops/s (%.1f ns/op)\n",
              result.callsPerSecond, nsPerOp(result));
}

/**
 * @brief countDown() on a latch nobody waits on: the mutex round trip and the store.
 */
PERF_TEST(Latch, CountDown) {
  UB_PERF_GUARD(perf);

  Latch latch(std::numeric_limits<std::size_t>::max());

  auto result = perf.throughputLoop([&] { latch.countDown(); }, "count_down");

  EXPECT_FALSE(latch.tryWait());
  std::printf("\nLatch countDown (no waiter): %.1f ns per call\n", nsPerOp(result));
}

/* ----------------------------- Barrier Tests ----------------------------- */

/**
 * @brief Barrier phase: four threads arrive and all continue.
 *
 * Three helper threads arrive phase after phase; the measuring thread is the
 * fourth party, so one call is one phase. The helpers leave after the phase
 * whose number the measuring thread writes before it arrives for it, which
 * no helper can pass without that arrival. The barrier's generation at the
 * end is the number of phases the measuring thread arrived for.
 */
PERF_TEST(Barrier, PhaseThroughput) {
  UB_PERF_GUARD(perf);

  constexpr int PARTIES = 4;
  Barrier barrier(PARTIES);
  std::atomic<std::size_t> lastPhase{std::numeric_limits<std::size_t>::max()};

  std::vector<std::thread> helpers;
  helpers.reserve(PARTIES - 1);
  for (int t = 0; t < PARTIES - 1; ++t) {
    helpers.emplace_back([&] {
      for (std::size_t phase = 1;; ++phase) {
        barrier.arriveAndWait();
        if (phase == lastPhase.load(std::memory_order_acquire)) {
          return;
        }
      }
    });
  }

  std::size_t phases = 0;
  const auto PHASE = [&] {
    barrier.arriveAndWait();
    ++phases;
  };

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      PHASE();
    }
  });
  auto result = perf.throughputLoop(PHASE, "phase");

  lastPhase.store(phases + 1, std::memory_order_release);
  barrier.arriveAndWait();
  for (auto& helper : helpers) {
    helper.join();
  }
  EXPECT_EQ(barrier.generation(), phases + 1);

  std::printf("\nBarrier phase (%d threads): %.0f phases/s (%.1f us per phase)\n", PARTIES,
              result.callsPerSecond, nsPerOp(result) / 1000.0);
}

/* ----------------------------- ThreadPool Tests ----------------------------- */

/** @brief ThreadPool enqueue cost for the producer while its four workers are busy. */
PERF_TEST(ThreadPool, EnqueueToBusyPool) {
  UB_PERF_GUARD(perf);
  ThreadPool pool(4);
  measureEnqueueToBusyPool(perf, pool, 4);
}

/** @brief ThreadPool time from an enqueue to the task starting on a sleeping worker. */
PERF_TEST(ThreadPool, WakeLatency) {
  UB_PERF_GUARD(perf);
  ThreadPool pool(1);
  measureWakeLatency(perf, pool);
}

/** @brief ThreadPool worker cost per queued task, one worker. */
PERF_TEST(ThreadPool, DrainOneWorker) {
  UB_PERF_GUARD(perf);
  ThreadPool pool(1);
  measureDrain(perf, pool, 1);
}

/** @brief ThreadPool worker cost per queued task, four workers sharing the queue. */
PERF_TEST(ThreadPool, DrainFourWorkers) {
  UB_PERF_GUARD(perf);
  ThreadPool pool(4);
  measureDrain(perf, pool, 4);
}

/** @brief ThreadPool enqueue cost of one producer while four offer tasks to busy workers. */
PERF_TEST(ThreadPool, EnqueueFromProducers) {
  UB_PERF_GUARD(perf);
  ThreadPool pool(4);
  measureEnqueueFromProducers(perf, pool, 4);
}

/** @brief ThreadPool: a task's whole trip, four workers, a backlog that stays in cache. */
PERF_TEST(ThreadPool, TaskRoundTrip) {
  ub::PerfCase perf = roundTripCase(4);
  ThreadPool pool(4);
  measureRoundTrip(perf, pool, 4);
}

/* ----------------------------- ThreadPoolLockFree Tests ----------------------------- */

/** @brief ThreadPoolLockFree enqueue cost for the producer while its four workers are busy. */
PERF_TEST(ThreadPoolLockFree, EnqueueToBusyPool) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(4, drainTasks(perf, 4));
  measureEnqueueToBusyPool(perf, pool, 4);
}

/** @brief ThreadPoolLockFree time from an enqueue to the task starting on a sleeping worker. */
PERF_TEST(ThreadPoolLockFree, WakeLatency) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(1);
  measureWakeLatency(perf, pool);
}

/** @brief ThreadPoolLockFree worker cost per queued task, one worker. */
PERF_TEST(ThreadPoolLockFree, DrainOneWorker) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(1, drainTasks(perf, 1));
  measureDrain(perf, pool, 1);
}

/** @brief ThreadPoolLockFree worker cost per queued task, four workers sharing the ring. */
PERF_TEST(ThreadPoolLockFree, DrainFourWorkers) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(4, drainTasks(perf, 4));
  measureDrain(perf, pool, 4);
}

/** @brief ThreadPoolLockFree threadsRunning() with one parked worker. */
PERF_TEST(ThreadPoolLockFree, InFlightQueryIdleOneWorker) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(1);
  measureInFlightQueryIdle(perf, pool, 1);
}

/** @brief ThreadPoolLockFree threadsRunning() with four parked workers. */
PERF_TEST(ThreadPoolLockFree, InFlightQueryIdleFourWorkers) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(4);
  measureInFlightQueryIdle(perf, pool, 4);
}

/** @brief ThreadPoolLockFree threadsRunning() with sixteen parked workers. */
PERF_TEST(ThreadPoolLockFree, InFlightQueryIdleSixteenWorkers) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(16);
  measureInFlightQueryIdle(perf, pool, 16);
}

/** @brief ThreadPoolLockFree threadsRunning() while four task chains run on four workers. */
PERF_TEST(ThreadPoolLockFree, InFlightQueryBusyFourWorkers) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(4);
  measureInFlightQueryBusy(perf, pool, 4);
}

/**
 * @brief Cost of an enqueue the full ring refuses.
 *
 * One worker is held at a gate and the ring behind it is filled, so every measured call takes
 * the refusal path: it finds the ring full and reads that the ring is not closed. Nothing is
 * queued and no worker is signalled. Every call's status is checked.
 */
PERF_TEST(ThreadPoolLockFree, RefusedEnqueue) {
  UB_PERF_GUARD(perf);

  ThreadPoolLockFree pool(1, 16);
  ASSERT_TRUE(pool.isValid());

  DrainGate gate;
  if (pool.tryEnqueue("gate", DelegateU8{&parkAtGate, &gate}) != PoolStatus::SUCCESS) {
    FAIL() << "the pool refused the gate task";
  }
  spinUntil([&] { return gate.held.load(std::memory_order_acquire) == 1; });

  std::size_t filled = 0;
  while (pool.tryEnqueue("fill", DelegateU8{&doNothing, nullptr}) == PoolStatus::SUCCESS) {
    ++filled;
  }

  std::size_t notRefused = 0;
  const auto PASS = [&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      if (pool.tryEnqueue("task", DelegateU8{&doNothing, nullptr}) != PoolStatus::QUEUE_FULL) {
        ++notRefused;
      }
    }
  };

  PASS(); // warmup
  const ub::PerfResult RESULT = perf.measured(PASS, "refused");

  openGate(gate);
  pool.shutdown();

  EXPECT_EQ(filled, pool.capacity()) << "the ring took a different number of tasks than it holds";
  EXPECT_EQ(notRefused, 0U) << "a measured enqueue was not refused";
  std::printf("\n%s (ring of %zu, full): %.1f ns per refused enqueue\n", perf.testName().c_str(),
              pool.capacity(), nsPerOp(RESULT));
}

/** @brief ThreadPoolLockFree enqueue cost of one producer while four offer tasks to busy workers.
 */
PERF_TEST(ThreadPoolLockFree, EnqueueFromProducers) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(4, producerTasks(perf) + 4);
  measureEnqueueFromProducers(perf, pool, 4);
}

/** @brief ThreadPoolLockFree: a task's whole trip, four workers, a ring that stays in cache. */
PERF_TEST(ThreadPoolLockFree, TaskRoundTrip) {
  ub::PerfCase perf = roundTripCase(4);
  ThreadPoolLockFree pool(4, ROUND_TRIP_RING);
  measureRoundTrip(perf, pool, 4);
}

/**
 * @brief Drain of tasks that all fail: the worker's cost of recording an error.
 *
 * The same rounds as DrainOneWorker with a task that returns a failure code, so the difference
 * between the two figures is the error path: the error mutex and the push onto the error queue.
 * Every failure is collected afterwards and counted.
 */
PERF_TEST(ThreadPoolLockFree, DrainFailingTasks) {
  UB_PERF_GUARD(perf);
  ThreadPoolLockFree pool(1, drainTasks(perf, 1));
  measureDrain(perf, pool, 1, DelegateU8{&failAlways, nullptr});

  EXPECT_EQ(pool.collectErrors().size(),
            drainRounds(perf) * static_cast<std::size_t>(perf.cycles()));
}

namespace {

/// Sets this binary's thread default before PERF_MAIN()'s main() parses the
/// flags, so `--threads` overrides it and the CSV rows carry the thread
/// count the contention cases ran with.
const bool THREAD_DEFAULT_SET = []() noexcept {
  ub::detail::perfConfigSingleton().threads = DEFAULT_THREADS;
  return true;
}();

} // namespace

PERF_MAIN()
