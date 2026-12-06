/**
 * @file PoolContract_uTest.cpp
 * @brief What ThreadPool and ThreadPoolLockFree both promise, run against each:
 *        construction, running and refusing work, stopping, in-flight and error
 *        reporting, and the workers' signal mask, configuration and start-up.
 *
 * What only one pool does is in that pool's own test file.
 */

#include "src/utilities/concurrency/inc/ThreadPool.hpp"
#include "src/utilities/concurrency/inc/ThreadPoolLockFree.hpp"
#include "src/utilities/concurrency/utst/support/Crew.hpp"
#include "src/utilities/concurrency/utst/support/PoolTasks.hpp"
#include "src/utilities/concurrency/utst/support/ThreadProbe.hpp"
#include "src/utilities/concurrency/utst/support/ThreadStartFault.hpp"
#include "src/utilities/concurrency/utst/support/Waiting.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>

#include <pthread.h>

using apex::concurrency::PoolConfig;
using apex::concurrency::PoolStatus;
using apex::concurrency::TaskErrors;
using apex::concurrency::ThreadPool;
using apex::concurrency::ThreadPoolLockFree;
using apex::concurrency::test::countRun;
using apex::concurrency::test::Crew;
using apex::concurrency::test::CrewState;
using apex::concurrency::test::drainHeldPool;
using apex::concurrency::test::DrainOutcome;
using apex::concurrency::test::escapesWithin;
using apex::concurrency::test::Gate;
using apex::concurrency::test::NullTaskOutcome;
using apex::concurrency::test::runAroundNullDelegate;
using apex::concurrency::test::settles;
using apex::concurrency::test::ThreadIdentity;
using apex::concurrency::test::threadsAsleepIn;
using apex::concurrency::test::ThreadStartTally;

namespace {

/* ----------------------------- The Pools Under Test ----------------------------- */

/// What differs between the pools for these cases: the name of a pool's first worker and how a
/// pool with a worker configuration is built.
template <class Pool> struct PoolUnderTest;

template <> struct PoolUnderTest<ThreadPool> {
  static constexpr const char* WORKER_PREFIX = "pool_w";
  static ThreadPool configured(std::size_t workers, const PoolConfig& config) {
    return ThreadPool(workers, config);
  }
};

template <> struct PoolUnderTest<ThreadPoolLockFree> {
  static constexpr const char* WORKER_PREFIX = "lf_pool_w";
  static ThreadPoolLockFree configured(std::size_t workers, const PoolConfig& config) {
    return ThreadPoolLockFree(workers, 64, config);
  }
};

/// Names the two instantiations after their pools. GetName is the name gtest calls.
struct PoolNames {
  // NOLINTNEXTLINE(readability-identifier-naming)
  template <class Pool> static std::string GetName(int /*index*/) {
    return std::is_same_v<Pool, ThreadPool> ? "ThreadPool" : "ThreadPoolLockFree";
  }
};

template <class Pool> class PoolContract : public ::testing::Test {};
using Pools = ::testing::Types<ThreadPool, ThreadPoolLockFree>;
TYPED_TEST_SUITE(PoolContract, Pools, PoolNames);

/* ----------------------------- Tasks and Signal Masks ----------------------------- */

/// A task that fails with the code `ctx` points to, a std::uint8_t.
std::uint8_t failWithCode(void* ctx) noexcept { return *static_cast<const std::uint8_t*>(ctx); }

/// Tasks that record the thread they run on and keep it until as many have recorded as there
/// are workers, so each worker runs one. `release` frees them for a case that gives up.
struct HeldIdentities {
  static constexpr int WORKERS = 2;
  std::array<ThreadIdentity, WORKERS> identity;
  std::atomic<int> next{0};
  std::atomic<int> recorded{0};
  std::atomic<bool> release{false};

  static std::uint8_t recordAndHold(void* ctx) noexcept {
    auto* held = static_cast<HeldIdentities*>(ctx);
    held->identity[static_cast<std::size_t>(held->next.fetch_add(1))].recordHere();
    held->recorded.fetch_add(1, std::memory_order_acq_rel);
    while (held->recorded.load(std::memory_order_acquire) < WORKERS &&
           !held->release.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    return 0;
  }
};

/// Whether `sig` is blocked on the calling thread.
bool blockedHere(int sig) {
  sigset_t mask;
  sigemptyset(&mask);
  pthread_sigmask(SIG_BLOCK, nullptr, &mask);
  return sigismember(&mask, sig) == 1;
}

/// Whether any signal of the workers' blocked set, or SIGSEGV, is blocked on the calling thread.
bool workerSetBlockedHere() {
  return blockedHere(SIGINT) || blockedHere(SIGTERM) || blockedHere(SIGQUIT) ||
         blockedHere(SIGHUP) || blockedHere(SIGPIPE) || blockedHere(SIGSEGV);
}

/// Clear the calling thread's mask, so a case starts from a known state whatever earlier cases
/// in this process left behind.
void unblockAllHere() {
  sigset_t none;
  sigemptyset(&none);
  pthread_sigmask(SIG_SETMASK, &none, nullptr);
}

/// Block `sig` on the calling thread.
void blockHere(int sig) {
  sigset_t one;
  sigemptyset(&one);
  sigaddset(&one, sig);
  pthread_sigmask(SIG_BLOCK, &one, nullptr);
}

/// A worker's view of its own mask, written by the task that runs there.
struct WorkerMask {
  std::atomic<bool> done{false};
  bool sigint{false};
  bool sigterm{false};
  bool sigquit{false};
  bool sighup{false};
  bool sigpipe{false};
  bool sigsegv{false};

  static std::uint8_t record(void* ctx) noexcept {
    auto* mask = static_cast<WorkerMask*>(ctx);
    mask->sigint = blockedHere(SIGINT);
    mask->sigterm = blockedHere(SIGTERM);
    mask->sigquit = blockedHere(SIGQUIT);
    mask->sighup = blockedHere(SIGHUP);
    mask->sigpipe = blockedHere(SIGPIPE);
    mask->sigsegv = blockedHere(SIGSEGV);
    mask->done.store(true, std::memory_order_release);
    return 0;
  }
};

} // namespace

/* ----------------------------- Construction and Execution ----------------------------- */

/** @test A constructed pool is valid, has the requested workers, no task in flight and no error. */
TYPED_TEST(PoolContract, ConstructsValidWithItsWorkersIdle) {
  TypeParam pool(4);
  EXPECT_TRUE(pool.isValid());
  EXPECT_EQ(pool.workerCount(), 4U);
  EXPECT_FALSE(pool.threadsRunning());
  EXPECT_FALSE(pool.hasErrors());
  EXPECT_EQ(pool.workerConfigFailures(), 0U);
}

/** @test A hundred tasks offered to four workers by both enqueue calls each run once. */
TYPED_TEST(PoolContract, RunsEveryTaskOfMany) {
  constexpr std::uint32_t TASKS = 100;
  std::atomic<std::uint32_t> ran{0};
  TypeParam pool(4);
  for (std::uint32_t i = 0; i < TASKS / 2; ++i) {
    EXPECT_EQ(pool.tryEnqueue("count", {&countRun, &ran}), PoolStatus::SUCCESS);
    pool.enqueueTask("count", {&countRun, &ran});
  }
  pool.shutdown();
  EXPECT_EQ(ran.load(), TASKS);
}

/* ----------------------------- Stopping ----------------------------- */

/** @test shutdown() runs every task accepted before it, then the pool is stopped for good. Ten
 * tasks wait behind the only worker, which is held until the pool refuses work, so all of them
 * are still queued when the stop begins. After it the pool is not valid, and a second
 * shutdown() returns and leaves it refusing work. */
TYPED_TEST(PoolContract, ShutdownRunsEveryQueuedTaskThenRefusesWork) {
  const DrainOutcome OUT = drainHeldPool<TypeParam>(false, 10U, std::size_t{1});
  ASSERT_TRUE(OUT.workerHeld);
  ASSERT_TRUE(OUT.finished) << "shutdown() did not return";
  EXPECT_EQ(OUT.ranBeforeStop, 0U);
  EXPECT_GE(OUT.accepted, 10U);
  EXPECT_EQ(OUT.ran, OUT.accepted);
  EXPECT_FALSE(OUT.validAfter);
  EXPECT_EQ(OUT.enqueueAfter, PoolStatus::POOL_STOPPED);
}

/** @test Destroying a pool runs every task accepted before it: the same held worker and waiting
 * tasks, stopped by the destructor. */
TYPED_TEST(PoolContract, DestructorRunsEveryQueuedTask) {
  const DrainOutcome OUT = drainHeldPool<TypeParam>(true, 10U, std::size_t{1});
  ASSERT_TRUE(OUT.workerHeld);
  ASSERT_TRUE(OUT.finished) << "the destructor did not return";
  EXPECT_EQ(OUT.ranBeforeStop, 0U);
  EXPECT_GE(OUT.accepted, 10U);
  EXPECT_EQ(OUT.ran, OUT.accepted);
}

/** @test shutdown() wakes workers that are parked with nothing to do. Two idle workers are seen
 * asleep inside the pool, where the host shows a thread's blocked system call, and a shutdown()
 * on a thread the case waits for with a bound returns. Elsewhere a watch interval stands in for
 * seeing them asleep. */
TYPED_TEST(PoolContract, ShutdownWakesIdleWorkers) {
  struct Idle : CrewState {
    TypeParam pool{2};
  };
  Crew<Idle> crew;
  const bool PARKED = settles([&]() {
    const int ASLEEP = threadsAsleepIn(&crew->pool, sizeof(crew->pool));
    if (ASLEEP < 0) {
      std::this_thread::sleep_for(apex::concurrency::test::WATCH);
      return true;
    }
    return ASLEEP == 2;
  });
  EXPECT_TRUE(PARKED) << "the idle workers did not park";

  crew.start([](Idle& state) { state.pool.shutdown(); });
  ASSERT_TRUE(crew.finish()) << "shutdown() did not return with two idle workers";
  EXPECT_FALSE(crew->pool.isValid());
}

/** @test A second shutdown() made while the first is still joining the workers returns at once
 * and leaves the first to finish: one caller joins the workers. The pool's only worker is held
 * inside a task, so no caller that joins can return before the gate opens. */
TYPED_TEST(PoolContract, SecondShutdownReturnsWhileTheFirstStillWaits) {
  struct Stopping : CrewState {
    Gate gate;
    std::atomic<std::uint32_t> probes{0};
    std::atomic<int> returned{0};
    TypeParam pool{1};
  };
  Crew<Stopping> crew;
  ASSERT_EQ(crew->pool.tryEnqueue("gate", {&Gate::hold, &crew->gate}), PoolStatus::SUCCESS);
  const bool HELD = settles([&]() { return crew->gate.holding.load() == 1; });

  const auto STOP = [](Stopping& state) {
    state.pool.shutdown();
    state.returned.fetch_add(1, std::memory_order_acq_rel);
  };
  crew.start(STOP);
  const bool STOPPING = settles([&]() {
    return crew->pool.tryEnqueue("probe", {&countRun, &crew->probes}) == PoolStatus::POOL_STOPPED;
  });
  crew.start(STOP);
  const bool ONE_RETURNED = settles([&]() { return crew->returned.load() == 1; });
  const bool BOTH_RETURNED = escapesWithin([&]() { return crew->returned.load() == 2; });
  const std::size_t WORKERS_MEANWHILE = crew->pool.workerCount();

  crew->gate.open.store(true, std::memory_order_release);
  ASSERT_TRUE(crew.finish()) << "a shutdown() call did not return once the worker was free";
  EXPECT_TRUE(HELD);
  EXPECT_TRUE(STOPPING) << "the pool went on taking work with a shutdown() in progress";
  EXPECT_TRUE(ONE_RETURNED) << "a second shutdown() waited behind the first";
  EXPECT_FALSE(BOTH_RETURNED) << "a shutdown() returned with the worker still inside a task";
  EXPECT_EQ(WORKERS_MEANWHILE, 1U) << "the second shutdown() took the worker";
  EXPECT_EQ(crew->returned.load(), 2);
  EXPECT_EQ(crew->pool.workerCount(), 0U);
}

/** @test isValid() and workerCount() may be read on one thread while another stops the pool:
 * every reading is the worker count or zero, and the two calls touch nothing shutdown() writes
 * without synchronisation, which is what a ThreadSanitizer run of this case checks. */
TYPED_TEST(PoolContract, ValidityAndWorkerCountAreReadableWhileThePoolStops) {
  struct Watched : CrewState {
    std::atomic<bool> stopReading{false};
    std::atomic<std::uint32_t> readings{0};
    std::atomic<std::uint32_t> neitherAllNorNone{0};
    TypeParam pool{2};
  };
  Crew<Watched> crew;
  crew.start([](Watched& state) {
    while (!state.stopReading.load(std::memory_order_acquire) &&
           !state.abandoned.load(std::memory_order_acquire)) {
      const std::size_t COUNT = state.pool.workerCount();
      if ((COUNT != 0 && COUNT != 2) || (state.pool.isValid() && COUNT == 0)) {
        state.neitherAllNorNone.fetch_add(1, std::memory_order_acq_rel);
      }
      state.readings.fetch_add(1, std::memory_order_acq_rel);
    }
  });
  const bool READING = settles([&]() { return crew->readings.load() > 0; });
  crew.start([](Watched& state) { state.pool.shutdown(); });
  const bool STOPPED = settles([&]() { return !crew->pool.isValid(); });
  const std::uint32_t AT_STOP = crew->readings.load();
  const bool READ_AFTER = settles([&]() { return crew->readings.load() > AT_STOP; });
  crew->stopReading.store(true, std::memory_order_release);
  ASSERT_TRUE(crew.finish());
  EXPECT_TRUE(READING);
  EXPECT_TRUE(STOPPED) << "the pool stayed valid after shutdown()";
  EXPECT_TRUE(READ_AFTER);
  EXPECT_EQ(crew->neitherAllNorNone.load(), 0U);
  EXPECT_EQ(crew->pool.workerCount(), 0U);
}

/** @test Every enqueue reported as SUCCESS runs, including those racing shutdown(): a task a
 * producer had accepted as the pool stopped must not be left behind by the workers leaving. Each
 * of two producers goes on until the pool tells it that it has stopped, and gives up after a
 * bound if it never does. */
TYPED_TEST(PoolContract, EverySuccessfulEnqueueRunsAcrossShutdown) {
  constexpr int LIFETIMES = 1000;
  constexpr std::uint32_t TRIES_BETWEEN_CLOCK_READS = 4096;
  for (int lifetime = 0; lifetime < LIFETIMES; ++lifetime) {
    std::atomic<std::uint32_t> executed{0};
    std::atomic<std::uint32_t> accepted{0};
    std::atomic<bool> neverToldStopped{false};
    TypeParam pool = PoolUnderTest<TypeParam>::configured(2, PoolConfig{});
    const auto PRODUCE = [&]() {
      const auto DEADLINE = std::chrono::steady_clock::now() + apex::concurrency::test::BOUND;
      for (std::uint32_t tries = 1;; ++tries) {
        const PoolStatus STATUS = pool.tryEnqueue("count", {&countRun, &executed});
        if (STATUS == PoolStatus::POOL_STOPPED) {
          return;
        }
        if (STATUS == PoolStatus::SUCCESS) {
          accepted.fetch_add(1, std::memory_order_acq_rel);
        }
        if (tries % TRIES_BETWEEN_CLOCK_READS == 0 && std::chrono::steady_clock::now() > DEADLINE) {
          neverToldStopped.store(true, std::memory_order_release);
          return;
        }
      }
    };
    std::thread producerA(PRODUCE);
    std::thread producerB(PRODUCE);
    std::this_thread::yield();
    pool.shutdown();
    producerA.join();
    producerB.join();
    ASSERT_FALSE(neverToldStopped.load(std::memory_order_acquire))
        << "a producer was never refused as stopped, lifetime " << lifetime;
    ASSERT_EQ(executed.load(std::memory_order_acquire), accepted.load(std::memory_order_acquire))
        << "lifetime " << lifetime;
  }
}

/* ----------------------------- In-flight and Error Reporting ----------------------------- */

/** @test threadsRunning() is true while a worker is inside a task and false once the task has
 * returned. The task holds its worker at a gate the case opens; the gate also opens when the
 * case leaves early, so the pool's destructor is never left waiting for it. */
TYPED_TEST(PoolContract, ReportsATaskInFlightWhileItRuns) {
  struct Held {
    ~Held() { gate.open.store(true, std::memory_order_release); }
    Gate gate;
    TypeParam pool{1};
  };
  Held held;
  ASSERT_EQ(held.pool.tryEnqueue("hold", {&Gate::hold, &held.gate}), PoolStatus::SUCCESS);
  ASSERT_TRUE(settles([&]() { return held.gate.holding.load() == 1; }))
      << "the worker did not start the task";
  EXPECT_TRUE(held.pool.threadsRunning());

  held.gate.open.store(true, std::memory_order_release);
  EXPECT_TRUE(settles([&]() { return !held.pool.threadsRunning(); }))
      << "a task still counted in flight after it returned";
}

/** @test Every task that returns a non-zero code is recorded with its label and its code, in the
 * order they failed: the smallest code and the largest on one worker, with a task that succeeds
 * between them. */
TYPED_TEST(PoolContract, CollectsEveryFailedTasksLabelAndCodeInOrder) {
  std::uint8_t smallest = 1;
  std::uint8_t largest = 255;
  std::atomic<std::uint32_t> succeeded{0};
  TypeParam pool(1);
  ASSERT_EQ(pool.tryEnqueue("first-failure", {&failWithCode, &smallest}), PoolStatus::SUCCESS);
  ASSERT_EQ(pool.tryEnqueue("success", {&countRun, &succeeded}), PoolStatus::SUCCESS);
  ASSERT_EQ(pool.tryEnqueue("second-failure", {&failWithCode, &largest}), PoolStatus::SUCCESS);
  pool.shutdown();

  const TaskErrors ERRORS = pool.collectErrors();
  ASSERT_EQ(ERRORS.count, 2U);
  EXPECT_EQ(ERRORS.dropped, 0U);
  EXPECT_STREQ(ERRORS.errors[0].label, "first-failure");
  EXPECT_EQ(ERRORS.errors[0].errorCode, 1);
  EXPECT_STREQ(ERRORS.errors[1].label, "second-failure");
  EXPECT_EQ(ERRORS.errors[1].errorCode, 255);
}

/** @test A pool keeps the first TaskErrors::CAPACITY failures between two collections, in the
 * order they failed, and counts the ones after them. A collection takes all of it: the next
 * failure is the first of the next collection, with none counted as dropped. */
TYPED_TEST(PoolContract, KeepsTheFirstFailuresAndCountsTheRest) {
  constexpr std::size_t EXTRA = 5;
  std::array<std::uint8_t, TaskErrors::CAPACITY + EXTRA> codes{};
  for (std::size_t i = 0; i < codes.size(); ++i) {
    codes[i] = static_cast<std::uint8_t>(i + 1);
  }
  std::uint8_t later = 200;
  // One worker runs the tasks in order, so the counting task has run once every failure queued
  // ahead of it is recorded.
  std::atomic<std::uint32_t> reached{0};
  TypeParam pool(1);
  for (std::uint8_t& code : codes) {
    ASSERT_EQ(pool.tryEnqueue("fail", {&failWithCode, &code}), PoolStatus::SUCCESS);
  }
  ASSERT_EQ(pool.tryEnqueue("reached", {&countRun, &reached}), PoolStatus::SUCCESS);
  ASSERT_TRUE(settles([&]() { return reached.load() == 1; })) << "the tasks did not run";

  const TaskErrors FIRST = pool.collectErrors();
  ASSERT_EQ(FIRST.count, TaskErrors::CAPACITY);
  EXPECT_EQ(FIRST.dropped, EXTRA);
  for (std::size_t i = 0; i < FIRST.count; ++i) {
    EXPECT_EQ(FIRST.errors[i].errorCode, codes[i]) << "entry " << i;
    EXPECT_STREQ(FIRST.errors[i].label, "fail") << "entry " << i;
  }

  ASSERT_EQ(pool.tryEnqueue("later", {&failWithCode, &later}), PoolStatus::SUCCESS);
  ASSERT_EQ(pool.tryEnqueue("reached", {&countRun, &reached}), PoolStatus::SUCCESS);
  ASSERT_TRUE(settles([&]() { return reached.load() == 2; })) << "the later task did not run";

  const TaskErrors SECOND = pool.collectErrors();
  ASSERT_EQ(SECOND.count, 1U);
  EXPECT_EQ(SECOND.dropped, 0U);
  EXPECT_STREQ(SECOND.errors[0].label, "later");
  EXPECT_EQ(SECOND.errors[0].errorCode, 200);
}

/** @test Recording a failure allocates nothing on the worker, however many fail, and neither
 * does collecting them. The worker's own tasks start and stop the count of its allocations
 * around forty failures; the collection is counted on this thread. Skipped where a sanitizer
 * runtime owns the allocation functions. */
TYPED_TEST(PoolContract, FailuresAndTheirCollectionAllocateNothing) {
  using namespace apex::concurrency::test;
  if (!threadStartFaultAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  struct WorkerCount {
    std::size_t allocations{1};
    std::atomic<bool> taken{false};

    static std::uint8_t begin(void* /*ctx*/) noexcept {
      countAllocations();
      return 1;
    }
    static std::uint8_t end(void* ctx) noexcept {
      auto* count = static_cast<WorkerCount*>(ctx);
      count->allocations = disarmAllocationFailure();
      count->taken.store(true, std::memory_order_release);
      return 0;
    }
  };
  constexpr std::size_t FAILURES = 40;
  std::uint8_t code = 9;
  WorkerCount worker;
  TypeParam pool(1);
  ASSERT_EQ(pool.tryEnqueue("begin", {&WorkerCount::begin, nullptr}), PoolStatus::SUCCESS);
  for (std::size_t i = 0; i < FAILURES; ++i) {
    ASSERT_EQ(pool.tryEnqueue("fail", {&failWithCode, &code}), PoolStatus::SUCCESS);
  }
  ASSERT_EQ(pool.tryEnqueue("end", {&WorkerCount::end, &worker}), PoolStatus::SUCCESS);
  ASSERT_TRUE(settles([&]() { return worker.taken.load(std::memory_order_acquire); }))
      << "the tasks did not run";

  countAllocations();
  const TaskErrors ERRORS = pool.collectErrors();
  const std::size_t COLLECTING = disarmAllocationFailure();

  EXPECT_EQ(worker.allocations, 0U) << "the worker allocated while it recorded failures";
  EXPECT_EQ(COLLECTING, 0U) << "the collection allocated";
  EXPECT_EQ(ERRORS.count + ERRORS.dropped, FAILURES + 1);
}

/** @test hasErrors() follows the record: false on a new pool, true once a task has failed,
 * false again after collectErrors() has taken the errors, which a second collection finds gone. */
TYPED_TEST(PoolContract, HasErrorsFollowsFailuresAndCollection) {
  std::uint8_t code = 42;
  TypeParam pool(1);
  EXPECT_FALSE(pool.hasErrors());

  ASSERT_EQ(pool.tryEnqueue("fail", {&failWithCode, &code}), PoolStatus::SUCCESS);
  pool.shutdown();
  EXPECT_TRUE(pool.hasErrors());

  EXPECT_EQ(pool.collectErrors().count, 1U);
  EXPECT_FALSE(pool.hasErrors());
  EXPECT_EQ(pool.collectErrors().count, 0U);
}

/** @test A null delegate queued between two tasks is a no-op: both tasks run and no error is
 * recorded for it. */
TYPED_TEST(PoolContract, NullDelegateBetweenTasksIsANoOp) {
  const NullTaskOutcome OUT = runAroundNullDelegate<TypeParam>(std::size_t{1});
  ASSERT_TRUE(OUT.finished) << "shutdown() did not return";
  EXPECT_EQ(OUT.accepted, 3U);
  EXPECT_EQ(OUT.ran, 2U);
  EXPECT_FALSE(OUT.hasErrors);
  EXPECT_EQ(OUT.errors, 0U);
}

/* ----------------------------- Signal Masks ----------------------------- */

/** @test Constructing and destroying a pool leaves the constructing thread's signal mask as it
 * was: the workers inherit the blocked set, and the caller neither keeps it nor loses a signal of
 * that set it had blocked for itself, as a thread that takes SIGTERM with sigwait() has. */
TYPED_TEST(PoolContract, ConstructorRestoresCallerSignalMask) {
  bool blockedWhileAlive = false;
  bool blockedAfter = false;
  bool ownBlockKeptWhileAlive = false;
  bool ownBlockKeptAfter = false;
  bool othersBlockedAfter = true;
  std::thread caller([&]() {
    unblockAllHere();
    {
      TypeParam pool(2);
      blockedWhileAlive = workerSetBlockedHere();
    }
    blockedAfter = workerSetBlockedHere();

    blockHere(SIGTERM);
    {
      TypeParam pool(2);
      ownBlockKeptWhileAlive = blockedHere(SIGTERM);
    }
    ownBlockKeptAfter = blockedHere(SIGTERM);
    othersBlockedAfter = blockedHere(SIGINT) || blockedHere(SIGQUIT) || blockedHere(SIGHUP) ||
                         blockedHere(SIGPIPE) || blockedHere(SIGSEGV);
  });
  caller.join();
  EXPECT_FALSE(blockedWhileAlive) << "the pool's worker set leaked onto the constructing thread";
  EXPECT_FALSE(blockedAfter) << "the constructing thread's mask stayed changed after the pool";
  EXPECT_TRUE(ownBlockKeptWhileAlive) << "constructing a pool unblocked the caller's own SIGTERM";
  EXPECT_TRUE(ownBlockKeptAfter) << "destroying a pool unblocked the caller's own SIGTERM";
  EXPECT_FALSE(othersBlockedAfter) << "the rest of the worker set stayed blocked on the caller";
}

/** @test The workers block the process signals (SIGINT, SIGTERM, SIGQUIT, SIGHUP, SIGPIPE) so
 * those stay with the thread that owns them, and do not block SIGSEGV, a synchronous fault whose
 * handler must run. */
TYPED_TEST(PoolContract, WorkersBlockProcessSignalsOnly) {
  WorkerMask mask;
  PoolStatus accepted = PoolStatus::POOL_STOPPED;
  bool recorded = false;
  std::thread caller([&]() {
    unblockAllHere();
    TypeParam pool(1);
    accepted = pool.tryEnqueue("mask", {&WorkerMask::record, &mask});
    recorded = settles([&]() { return mask.done.load(std::memory_order_acquire); });
  });
  caller.join();
  ASSERT_EQ(accepted, PoolStatus::SUCCESS);
  ASSERT_TRUE(recorded) << "the worker did not run the task";
  EXPECT_TRUE(mask.sigint);
  EXPECT_TRUE(mask.sigterm);
  EXPECT_TRUE(mask.sigquit);
  EXPECT_TRUE(mask.sighup);
  EXPECT_TRUE(mask.sigpipe);
  EXPECT_FALSE(mask.sigsegv) << "a blocked SIGSEGV only bypasses an installed crash handler";
}

/** @test The workers are created with those signals already blocked: the constructing thread
 * blocks them before it starts a thread and the worker inherits the mask, so no worker runs an
 * instruction with one of them deliverable. Seen at the thread-launch seam, which reads the
 * creating thread's mask at each creation; skipped where a sanitizer runtime owns that seam. */
TYPED_TEST(PoolContract, WorkersAreCreatedWithTheirSignalsBlocked) {
  using namespace apex::concurrency::test;
  if (!threadStartFaultAvailable()) {
    GTEST_SKIP() << "pthread_create belongs to the sanitizer runtime in this build";
  }
  ThreadStartTally tally;
  std::thread caller([&]() {
    unblockAllHere();
    tallyThreadStarts();
    {
      TypeParam pool(3);
    }
    disarmThreadStartFailure();
    tally = threadStartTally();
  });
  caller.join();
  EXPECT_EQ(tally.attempted, 3U);
  EXPECT_EQ(tally.createdBlocked, 3U);
}

/* ----------------------------- Worker Configuration and Start-up ----------------------------- */

/** @test A worker whose configuration cannot be applied is counted, so the owner can tell the
 * pool is not running as configured. The affinity names a CPU this host cannot have, which the
 * kernel refuses for every user (a requested RT policy would fail only without CAP_SYS_NICE);
 * skipped on a host where every CPU number a configuration can name exists. */
TYPED_TEST(PoolContract, ReportsWorkerConfigFailure) {
  const std::optional<std::uint8_t> ABSENT_CPU = apex::concurrency::test::nameableAbsentCpu();
  if (!ABSENT_CPU) {
    GTEST_SKIP() << "no CPU number below 256 is absent on this host";
  }
  PoolConfig refused;
  refused.affinity = {*ABSENT_CPU};
  TypeParam unconfigured = PoolUnderTest<TypeParam>::configured(2, refused);
  EXPECT_EQ(unconfigured.workerCount(), 2U);
  EXPECT_EQ(unconfigured.workerConfigFailures(), 2U);
}

/** @test Each worker takes the affinity its pool was configured with and a name of its own. Two
 * tasks, each keeping its worker until both have started, find their threads limited to exactly
 * the configured CPUs, two where the host allows two, and named for the pool with the indices 0
 * and 1. The tasks are let go when the case leaves early, so the pool's destructor is never left
 * waiting for them. */
TYPED_TEST(PoolContract, WorkersRunWithTheConfiguredAffinityAndTheirOwnNames) {
  struct Scene {
    explicit Scene(const PoolConfig& config)
        : pool(PoolUnderTest<TypeParam>::configured(HeldIdentities::WORKERS, config)) {}
    ~Scene() { held.release.store(true, std::memory_order_release); }
    HeldIdentities held;
    TypeParam pool;
  };
  PoolConfig config;
  config.affinity = apex::concurrency::test::nameableAllowedCpus(2);
  Scene scene(config);
  EXPECT_EQ(scene.pool.workerConfigFailures(), 0U);

  for (int task = 0; task < HeldIdentities::WORKERS; ++task) {
    ASSERT_EQ(scene.pool.tryEnqueue("identity", {&HeldIdentities::recordAndHold, &scene.held}),
              PoolStatus::SUCCESS);
  }
  ASSERT_TRUE(settles([&]() { return scene.held.recorded.load() == HeldIdentities::WORKERS; }))
      << "two tasks were not taken by two workers";
  std::array<std::string, HeldIdentities::WORKERS> names{scene.held.identity[0].name.data(),
                                                         scene.held.identity[1].name.data()};
  std::sort(names.begin(), names.end());
  const std::string PREFIX = PoolUnderTest<TypeParam>::WORKER_PREFIX;
  EXPECT_EQ(names[0], PREFIX + "0");
  EXPECT_EQ(names[1], PREFIX + "1");
  if (config.affinity.empty()) {
    GTEST_SKIP() << "no allowed CPU below 256: the affinity half did not run";
  }
  for (const ThreadIdentity& worker : scene.held.identity) {
    EXPECT_TRUE(worker.runsOnExactly(config.affinity))
        << "asked for " << config.affinity.size() << " CPUs, allowed " << worker.allowedCpus;
  }
}

/** @test A worker that cannot start, the first or one after others, leaves an invalid pool: the
 * workers that did start ran to their end and were joined before the constructor returned, the
 * pool has no workers, and the caller's own mask is as it was. The pool is built and destroyed
 * on a thread the case waits for with a bound, so a constructor that never returns fails the
 * case. The seam is pthread_create, interposed by the test binary; a sanitizer runtime that
 * owns that symbol skips the case. */
TYPED_TEST(PoolContract, WorkerStartFailureLeavesPoolInvalid) {
  using namespace apex::concurrency::test;
  if (!threadStartFaultAvailable()) {
    GTEST_SKIP() << "pthread_create belongs to the sanitizer runtime in this build";
  }
  struct Attempt : CrewState {
    explicit Attempt(unsigned at) : failAt(at) {}
    unsigned failAt;
    bool valid{true};
    std::size_t workers{99};
    PoolStatus offered{PoolStatus::SUCCESS};
    std::atomic<std::uint32_t> ran{0};
    ThreadStartTally tally;
    bool ownMaskKept{false};
    bool workerSetLeaked{true};
  };
  for (const unsigned FAIL_AT : {1U, 2U, 3U}) {
    SCOPED_TRACE("creation " + std::to_string(FAIL_AT) + " of 3 fails");
    Crew<Attempt> crew(FAIL_AT);
    crew.start([](Attempt& attempt) {
      unblockAllHere();
      blockHere(SIGUSR1); // the caller's own mask, to find intact afterwards
      armThreadStartFailure(attempt.failAt);
      {
        TypeParam pool(3);
        attempt.valid = pool.isValid();
        attempt.workers = pool.workerCount();
        attempt.offered = pool.tryEnqueue("orphan", {&countRun, &attempt.ran});
      }
      disarmThreadStartFailure();
      attempt.tally = threadStartTally();
      attempt.ownMaskKept = blockedHere(SIGUSR1);
      attempt.workerSetLeaked = workerSetBlockedHere();
    });
    if (!crew.finish()) {
      disarmThreadStartFailure();
      FAIL() << "construction or destruction did not return";
    }
    EXPECT_FALSE(crew->valid);
    EXPECT_EQ(crew->workers, 0U);
    EXPECT_EQ(crew->offered, PoolStatus::POOL_STOPPED) << "the pool took a task no worker will run";
    EXPECT_EQ(crew->ran.load(), 0U);
    EXPECT_EQ(crew->tally.attempted, FAIL_AT) << "creation went on past the failure";
    EXPECT_EQ(crew->tally.started, FAIL_AT - 1);
    EXPECT_EQ(crew->tally.finished, FAIL_AT - 1)
        << "a started worker had not run to its end when the constructor returned";
    EXPECT_TRUE(crew->ownMaskKept) << "the caller's own mask was not restored";
    EXPECT_FALSE(crew->workerSetLeaked) << "the worker set leaked onto the caller";
  }
}

/** @test An allocation that fails while the pool is being built, whichever one it is, ends in an
 * exception with no worker left running or in an invalid pool whose constructor returned. The
 * allocations of a construction that succeeds are counted first and each is failed in turn, the
 * ones a worker's start makes included. A start that unwinds past a running worker ends the
 * test binary or never returns; the bound catches the second. Skipped where a sanitizer runtime
 * owns the allocation functions. */
TYPED_TEST(PoolContract, AllocationFailureDuringStartUpLeavesNoWorkerRunning) {
  using namespace apex::concurrency::test;
  if (!threadStartFaultAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  enum class Outcome : std::uint8_t { NOT_RUN, VALID, INVALID, THREW };
  struct Attempt : CrewState {
    explicit Attempt(std::size_t at) : failAt(at) {}
    std::size_t failAt;
    Outcome outcome{Outcome::NOT_RUN};
    std::size_t made{0};
  };
  Crew<Attempt> counted(0U);
  counted.start([](Attempt& attempt) {
    countAllocations();
    {
      TypeParam pool(3);
    }
    attempt.made = disarmAllocationFailure();
  });
  ASSERT_TRUE(counted.finish());
  const std::size_t TOTAL = counted->made;
  ASSERT_GE(TOTAL, 3U) << "each worker's start allocates what the thread carries";

  for (std::size_t failAt = 1; failAt <= TOTAL; ++failAt) {
    SCOPED_TRACE("allocation " + std::to_string(failAt) + " of " + std::to_string(TOTAL) +
                 " fails");
    Crew<Attempt> crew(failAt);
    crew.start([](Attempt& attempt) {
      armAllocationFailure(attempt.failAt);
      try {
        TypeParam pool(3);
        attempt.outcome = pool.isValid() ? Outcome::VALID : Outcome::INVALID;
      } catch (const std::bad_alloc&) {
        attempt.outcome = Outcome::THREW;
      }
      attempt.made = disarmAllocationFailure();
    });
    ASSERT_TRUE(crew.finish()) << "construction or destruction did not return";
    EXPECT_TRUE(crew->outcome == Outcome::INVALID || crew->outcome == Outcome::THREW)
        << "outcome " << static_cast<int>(crew->outcome);
  }
}

/** @test A pool given no workers is invalid and refuses work: a task it accepted would never
 * run. */
TYPED_TEST(PoolContract, PoolWithNoWorkersIsInvalidAndRefusesWork) {
  std::atomic<std::uint32_t> executed{0};
  TypeParam pool(0);
  EXPECT_FALSE(pool.isValid());
  EXPECT_EQ(pool.workerCount(), 0U);
  EXPECT_EQ(pool.tryEnqueue("orphan", {&countRun, &executed}), PoolStatus::POOL_STOPPED);
  pool.shutdown();
  EXPECT_EQ(executed.load(), 0U);
}
