/**
 * @file MonteCarloDriver_uTest.cpp
 * @brief Unit tests for monte_carlo::MonteCarloDriver.
 *
 * Notes:
 *  - Tests verify work distribution, result collection, and error handling.
 *  - Thread counts are kept small for test stability.
 */

#include "src/system/core/monte_carlo/inc/MonteCarloDriver.hpp"
#include "src/utilities/concurrency/utst/support/Crew.hpp"
#include "src/utilities/concurrency/utst/support/ThreadProbe.hpp"
#include "src/utilities/concurrency/utst/support/ThreadStartFault.hpp"
#include "src/utilities/concurrency/utst/support/Waiting.hpp"

#include <array>
#include <cmath>
#include <cstdint>

#include <atomic>
#include <chrono>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using apex::monte_carlo::DriverConfig;
using apex::monte_carlo::MonteCarloDriver;

/* ----------------------------- Default Construction ----------------------------- */

/** @test Driver constructs with default config */
TEST(MonteCarloDriverTest, DefaultConstruction) {
  MonteCarloDriver<double, double> driver([](const double& p, std::uint32_t) { return p * 2.0; });

  EXPECT_EQ(driver.config().threadCount, 0U);
  EXPECT_EQ(driver.config().baseSeed, 0U);
}

/** @test Driver constructs with explicit config */
TEST(MonteCarloDriverTest, ExplicitConfig) {
  DriverConfig cfg;
  cfg.threadCount = 4;
  cfg.baseSeed = 42;

  MonteCarloDriver<double, double> driver([](const double& p, std::uint32_t) { return p; }, cfg);

  EXPECT_EQ(driver.config().threadCount, 4U);
  EXPECT_EQ(driver.config().baseSeed, 42U);
}

/** @test A driver whose worker pool cannot start, on its first worker or a later one, refuses to
 * construct: with no workers, execute() would report every run complete with default results
 * and the progress callback would report the total. The seam is pthread_create, interposed by the
 * test binary; a sanitizer runtime that owns that symbol skips the case. The same function and
 * configuration then build and run normally as the control. */
TEST(MonteCarloDriverTest, RejectsPoolThatCouldNotStart) {
  using namespace apex::concurrency::test;
  if (!threadStartFaultAvailable()) {
    GTEST_SKIP() << "pthread_create belongs to the sanitizer runtime in this build";
  }
  std::atomic<std::uint32_t> calls{0};
  const auto RUN = [&calls](const double& p, std::uint32_t) {
    calls.fetch_add(1, std::memory_order_acq_rel);
    return p * 2.0;
  };
  DriverConfig cfg;
  cfg.threadCount = 3;
  for (const unsigned FAIL_AT : {1U, 2U}) {
    SCOPED_TRACE("creation " + std::to_string(FAIL_AT) + " of 3 fails");
    armThreadStartFailure(FAIL_AT);
    EXPECT_THROW((MonteCarloDriver<double, double>(RUN, cfg)), std::runtime_error);
    disarmThreadStartFailure();
    const ThreadStartTally TALLY = threadStartTally();
    EXPECT_EQ(TALLY.started, FAIL_AT - 1);
    EXPECT_EQ(TALLY.finished, FAIL_AT - 1) << "a started worker outlived the refused driver";
  }
  EXPECT_EQ(calls.load(), 0U);

  MonteCarloDriver<double, double> driver(RUN, cfg);
  const std::vector<double> PARAMS{1.0, 2.0, 3.0, 4.0, 5.0};
  const auto RESULTS = driver.execute(PARAMS);
  EXPECT_EQ(RESULTS.totalRuns, 5U);
  EXPECT_EQ(RESULTS.completedRuns, 5U);
  EXPECT_EQ(RESULTS.failedRuns, 0U);
  EXPECT_EQ(calls.load(), 5U);
  EXPECT_DOUBLE_EQ(RESULTS.runs[4], 10.0);
}

/* ----------------------------- Execute Tests ----------------------------- */

/** @test Execute with empty params returns empty results */
TEST(MonteCarloDriverTest, EmptyParamsReturnsEmptyResults) {
  MonteCarloDriver<double, double> driver([](const double& p, std::uint32_t) { return p; });

  std::vector<double> params;
  auto results = driver.execute(params);

  EXPECT_EQ(results.totalRuns, 0U);
  EXPECT_EQ(results.completedRuns, 0U);
  EXPECT_TRUE(results.runs.empty());
}

/** @test Execute runs all parameter sets */
TEST(MonteCarloDriverTest, ExecuteRunsAllParams) {
  DriverConfig cfg;
  cfg.threadCount = 2;

  MonteCarloDriver<double, double> driver([](const double& p, std::uint32_t) { return p * 2.0; },
                                          cfg);

  std::vector<double> params = {1.0, 2.0, 3.0, 4.0, 5.0};
  auto results = driver.execute(params);

  EXPECT_EQ(results.totalRuns, 5U);
  EXPECT_EQ(results.completedRuns, 5U);
  EXPECT_EQ(results.failedRuns, 0U);
  EXPECT_EQ(results.threadCount, 2U);
  ASSERT_EQ(results.runs.size(), 5U);

  for (std::size_t i = 0; i < params.size(); ++i) {
    EXPECT_DOUBLE_EQ(results.runs[i], params[i] * 2.0);
  }
}

/** @test Execute preserves run index ordering */
TEST(MonteCarloDriverTest, RunIndexOrdering) {
  DriverConfig cfg;
  cfg.threadCount = 4;

  MonteCarloDriver<int, int> driver(
      [](const int& p, std::uint32_t idx) { return p + static_cast<int>(idx); }, cfg);

  std::vector<int> params(100, 0);
  auto results = driver.execute(params);

  ASSERT_EQ(results.runs.size(), 100U);
  for (std::uint32_t i = 0; i < 100; ++i) {
    EXPECT_EQ(results.runs[i], static_cast<int>(i));
  }
}

/** @test Execute with single thread works correctly */
TEST(MonteCarloDriverTest, SingleThreadExecution) {
  DriverConfig cfg;
  cfg.threadCount = 1;

  MonteCarloDriver<double, double> driver(
      [](const double& p, std::uint32_t) { return std::sqrt(p); }, cfg);

  std::vector<double> params = {4.0, 9.0, 16.0, 25.0};
  auto results = driver.execute(params);

  EXPECT_EQ(results.completedRuns, 4U);
  EXPECT_EQ(results.threadCount, 1U);
  EXPECT_DOUBLE_EQ(results.runs[0], 2.0);
  EXPECT_DOUBLE_EQ(results.runs[1], 3.0);
  EXPECT_DOUBLE_EQ(results.runs[2], 4.0);
  EXPECT_DOUBLE_EQ(results.runs[3], 5.0);
}

/** @test Large run count completes correctly */
TEST(MonteCarloDriverTest, LargeRunCount) {
  DriverConfig cfg;
  cfg.threadCount = 4;

  std::atomic<std::uint32_t> callCount{0};

  MonteCarloDriver<int, int> driver(
      [&callCount](const int& p, std::uint32_t) {
        callCount.fetch_add(1, std::memory_order_relaxed);
        return p;
      },
      cfg);

  const std::uint32_t COUNT = 10000;
  std::vector<int> params(COUNT, 42);
  auto results = driver.execute(params);

  EXPECT_EQ(results.totalRuns, COUNT);
  EXPECT_EQ(results.completedRuns, COUNT);
  EXPECT_EQ(callCount.load(), COUNT);
  EXPECT_GT(results.wallTimeSeconds, 0.0);
}

/** @test Wall time and throughput are populated */
TEST(MonteCarloDriverTest, TimingMetrics) {
  DriverConfig cfg;
  cfg.threadCount = 2;

  MonteCarloDriver<int, int> driver([](const int& p, std::uint32_t) { return p; }, cfg);

  std::vector<int> params(1000, 1);
  auto results = driver.execute(params);

  EXPECT_GT(results.wallTimeSeconds, 0.0);
  EXPECT_GT(results.runsPerSecond(), 0.0);
}

/* ----------------------------- Error Handling ----------------------------- */

/** @test Failed runs are counted and default-constructed */
TEST(MonteCarloDriverTest, FailedRunsCounted) {
  DriverConfig cfg;
  cfg.threadCount = 2;

  MonteCarloDriver<int, int> driver(
      [](const int& p, std::uint32_t idx) -> int {
        if (idx % 3 == 0) {
          throw std::runtime_error("test failure");
        }
        return p;
      },
      cfg);

  std::vector<int> params(9, 42);
  auto results = driver.execute(params);

  EXPECT_EQ(results.totalRuns, 9U);
  // Runs 0, 3, 6 fail (3 failures)
  EXPECT_EQ(results.failedRuns, 3U);
  EXPECT_EQ(results.completedRuns, 6U);

  // Failed runs get default value
  EXPECT_EQ(results.runs[0], 0);
  EXPECT_EQ(results.runs[3], 0);
  EXPECT_EQ(results.runs[6], 0);

  // Successful runs have correct value
  EXPECT_EQ(results.runs[1], 42);
  EXPECT_EQ(results.runs[2], 42);
}

/* ----------------------------- Single Run ----------------------------- */

/** @test executeSingle runs a single parameter set */
TEST(MonteCarloDriverTest, ExecuteSingle) {
  MonteCarloDriver<double, double> driver(
      [](const double& p, std::uint32_t idx) { return p + static_cast<double>(idx); });

  EXPECT_DOUBLE_EQ(driver.executeSingle(10.0, 5), 15.0);
  EXPECT_DOUBLE_EQ(driver.executeSingle(0.0, 0), 0.0);
}

/* ----------------------------- Struct Types ----------------------------- */

/** @test Works with user-defined struct types */
TEST(MonteCarloDriverTest, StructTypes) {
  struct Params {
    double resistance;
    double capacitance;
  };

  struct Result {
    double tau;
    bool valid;
  };

  DriverConfig cfg;
  cfg.threadCount = 2;

  MonteCarloDriver<Params, Result> driver(
      [](const Params& p, std::uint32_t) -> Result { return {p.resistance * p.capacitance, true}; },
      cfg);

  std::vector<Params> params = {{100.0, 1e-6}, {200.0, 2e-6}, {50.0, 5e-7}};
  auto results = driver.execute(params);

  EXPECT_EQ(results.completedRuns, 3U);
  EXPECT_DOUBLE_EQ(results.runs[0].tau, 100.0 * 1e-6);
  EXPECT_DOUBLE_EQ(results.runs[1].tau, 200.0 * 2e-6);
  EXPECT_TRUE(results.runs[0].valid);
}

/** @test Pool worker count matches config */
TEST(MonteCarloDriverTest, WorkerCountMatchesConfig) {
  DriverConfig cfg;
  cfg.threadCount = 4;

  MonteCarloDriver<int, int> driver([](const int& p, std::uint32_t) { return p; }, cfg);

  EXPECT_EQ(driver.workerCount(), 4U);

  std::vector<int> params = {1, 2, 3};
  auto results = driver.execute(params);

  // All runs complete even with more workers than runs
  EXPECT_EQ(results.completedRuns, 3U);
}

/** @test Multiple execute() calls reuse the pool */
TEST(MonteCarloDriverTest, PoolReusedAcrossExecuteCalls) {
  DriverConfig cfg;
  cfg.threadCount = 2;

  std::atomic<std::uint32_t> totalCalls{0};

  MonteCarloDriver<int, int> driver(
      [&totalCalls](const int& p, std::uint32_t) {
        totalCalls.fetch_add(1, std::memory_order_relaxed);
        return p;
      },
      cfg);

  std::vector<int> params1(100, 1);
  std::vector<int> params2(200, 2);

  auto results1 = driver.execute(params1);
  auto results2 = driver.execute(params2);

  EXPECT_EQ(results1.completedRuns, 100U);
  EXPECT_EQ(results2.completedRuns, 200U);
  EXPECT_EQ(totalCalls.load(), 300U);
}

/* ----------------------------- Overlapping Calls ----------------------------- */

namespace {

/// One driver of three workers and what overlapping execute() calls on it did. The run
/// function holds its worker until the gate opens.
struct OverlappingCalls : apex::concurrency::test::CrewState {
  static constexpr std::uint32_t RUNS_PER_CALL = 8;
  static constexpr std::uint32_t CALLS = 4;

  static DriverConfig threeWorkers() {
    DriverConfig config;
    config.threadCount = 3;
    return config;
  }

  std::atomic<bool> open{false};
  std::atomic<std::uint32_t> inside{0};
  std::atomic<std::uint32_t> runs{0};
  std::atomic<std::uint32_t> refusedCalls{0};
  std::atomic<std::uint32_t> wrongResults{0};
  /// The worker tasks the pool took from each call that returned its results.
  std::array<std::atomic<std::uint32_t>, CALLS> tasksTaken{};
  std::array<std::atomic<long>, CALLS> threadIds{};
  std::array<std::uintptr_t, CALLS> lastWord{}; ///< The watching thread's own notes.
  MonteCarloDriver<int, int> driver{[this](const int& p, std::uint32_t) {
                                      inside.fetch_add(1, std::memory_order_acq_rel);
                                      while (!open.load(std::memory_order_acquire) &&
                                             !abandoned.load(std::memory_order_acquire)) {
                                        std::this_thread::yield();
                                      }
                                      runs.fetch_add(1, std::memory_order_acq_rel);
                                      return p * 2;
                                    },
                                    threeWorkers()};

  void call(std::uint32_t index) {
    threadIds[index].store(apex::concurrency::test::threadIdHere(), std::memory_order_release);
    const std::vector<int> PARAMS(RUNS_PER_CALL, 21);
    try {
      const auto RESULTS = driver.execute(PARAMS);
      bool right = RESULTS.completedRuns == RUNS_PER_CALL;
      for (const int VALUE : RESULTS.runs) {
        right = right && VALUE == 42;
      }
      if (!right) {
        wrongResults.fetch_add(1, std::memory_order_acq_rel);
      }
      tasksTaken[index].store(RESULTS.threadCount, std::memory_order_release);
    } catch (const std::runtime_error&) {
      refusedCalls.fetch_add(1, std::memory_order_acq_rel);
    }
  }

  /// Whether call `index` has been asleep on one futex word since the last look. Inside
  /// execute() the one thing a call sleeps on is its latch, which it waits on only after it
  /// has offered every one of its tasks. Called by the watching thread alone.
  [[nodiscard]] bool waitsOnItsLatch(std::uint32_t index) {
    const long THREAD = threadIds[index].load(std::memory_order_acquire);
    const std::uintptr_t WORD = (THREAD == 0) ? 0 : apex::concurrency::test::futexWordOf(THREAD);
    const bool STAYED = WORD != 0 && WORD == lastWord[index];
    lastWord[index] = WORD;
    return STAYED;
  }
};

} // namespace

/** @test Calls that overlap on one driver all return, each with what the pool took from it. The
 * pool's ring holds four tasks for three workers. With all three workers held inside a run of
 * the first call, the second call's three tasks fill three of the four slots, the third call
 * gets the last slot and is refused twice, and the fourth is refused three times. Each later
 * call is started only once the one before it is seen asleep on its latch, so the order of the
 * offers is the order of the calls. A call the pool took a task from completes every one of its
 * runs with the workers it got; the call it took none from throws and makes no run. A refused
 * task that is dropped while the latch still waits for it leaves the third call waiting for
 * good, which the bound catches. */
TEST(MonteCarloDriverTest, OverlappingExecutesReturnWhenThePoolRefusesTasks) {
  using apex::concurrency::test::Crew;
  using apex::concurrency::test::settles;
  int probe = 0;
  if (apex::concurrency::test::threadsAsleepIn(&probe, sizeof(probe)) < 0) {
    GTEST_SKIP() << "this host does not show what its threads sleep on";
  }
  Crew<OverlappingCalls> crew;
  crew.start([](OverlappingCalls& shared) { shared.call(0); });
  ASSERT_TRUE(settles([&]() { return crew->inside.load(std::memory_order_acquire) == 3U; }))
      << "the first call's three workers did not all start a run";
  for (const std::uint32_t WAITER : {1U, 2U}) {
    crew.start([WAITER](OverlappingCalls& shared) { shared.call(WAITER); });
    ASSERT_TRUE(settles([&]() { return crew->waitsOnItsLatch(WAITER); }))
        << "call " << WAITER << " did not come to wait on its latch";
  }
  crew.start([](OverlappingCalls& shared) { shared.call(3); });
  ASSERT_TRUE(settles([&]() { return crew->refusedCalls.load(std::memory_order_acquire) == 1U; }))
      << "the fourth call was not refused with the ring full";
  EXPECT_EQ(crew->runs.load(), 0U) << "a run finished with the gate shut";
  crew->open.store(true, std::memory_order_release);

  ASSERT_TRUE(crew.finish()) << "an execute() call did not return";
  EXPECT_EQ(crew->wrongResults.load(), 0U);
  EXPECT_EQ(crew->refusedCalls.load(), 1U);
  EXPECT_EQ(crew->tasksTaken[0].load(), 3U);
  EXPECT_EQ(crew->tasksTaken[1].load(), 3U);
  EXPECT_EQ(crew->tasksTaken[2].load(), 1U) << "the third call was not the partly taken one";
  EXPECT_EQ(crew->tasksTaken[3].load(), 0U);
  EXPECT_EQ(crew->runs.load(), 3U * OverlappingCalls::RUNS_PER_CALL)
      << "the three calls that returned results did not make exactly their own runs";
}

/* ----------------------------- Progress Callback ----------------------------- */

namespace {

/// One driver of two workers that reports progress every run, and one execute() call on it.
/// Run 0 of a call, or every run, holds its worker until the gate opens.
struct ReportedCall : apex::concurrency::test::CrewState {
  explicit ReportedCall(std::uint32_t runs, bool holdsEveryRun, std::uint32_t throwCount)
      : runCount(runs), holdEveryRun(holdsEveryRun), throwsLeft(throwCount) {}

  static constexpr std::uint32_t WORKERS = 2;

  DriverConfig reportingEveryRun() {
    DriverConfig config;
    config.threadCount = WORKERS;
    config.progressInterval = 1;
    config.pollIntervalMs = 1;
    config.onProgress = [this](std::uint32_t started, std::uint32_t total, double) {
      std::uint32_t most = mostStarted.load(std::memory_order_acquire);
      while (started > most && !mostStarted.compare_exchange_weak(most, started)) {
      }
      totalReported.store(total, std::memory_order_release);
      // A throw waits for both workers to be inside a run: a report can arrive with one run
      // handed out, or with the second handed out and not yet entered, and a throw then would
      // leave the other worker no run to be held in.
      std::uint32_t left = throwsLeft.load(std::memory_order_acquire);
      if (left > 0 && started >= WORKERS) {
        while (inside.load(std::memory_order_acquire) < WORKERS &&
               !abandoned.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        if (throwsLeft.compare_exchange_strong(left, left - 1)) {
          threw.store(true, std::memory_order_release);
          throw std::runtime_error("progress callback");
        }
      }
    };
    return config;
  }

  void call() {
    const std::vector<int> PARAMS(runCount, 21);
    try {
      const auto RESULTS = driver.execute(PARAMS);
      completedRuns.store(RESULTS.completedRuns, std::memory_order_release);
    } catch (const std::runtime_error& failure) {
      finishedAtCatch.store(finished.load(std::memory_order_acquire), std::memory_order_release);
      message = failure.what();
      caught.store(true, std::memory_order_release);
    }
  }

  const std::uint32_t runCount;
  const bool holdEveryRun;
  std::atomic<std::uint32_t> throwsLeft;
  std::atomic<bool> open{false};
  std::atomic<std::uint32_t> inside{0};
  std::atomic<std::uint32_t> finished{0};
  std::atomic<std::uint32_t> mostStarted{0};
  std::atomic<std::uint32_t> totalReported{0};
  std::atomic<std::uint32_t> completedRuns{0};
  std::atomic<bool> threw{false};
  std::atomic<bool> caught{false};
  std::atomic<std::uint32_t> finishedAtCatch{0};
  std::string message; ///< Written by the calling thread before `caught`.
  MonteCarloDriver<int, int> driver{[this](const int& p, std::uint32_t index) {
                                      inside.fetch_add(1, std::memory_order_acq_rel);
                                      while ((holdEveryRun || index == 0) &&
                                             !open.load(std::memory_order_acquire) &&
                                             !abandoned.load(std::memory_order_acquire)) {
                                        std::this_thread::yield();
                                      }
                                      finished.fetch_add(1, std::memory_order_acq_rel);
                                      return p * 2;
                                    },
                                    reportingEveryRun()};
};

} // namespace

/** @test An exception from the progress callback leaves execute() only once no worker is in a
 * run of the call. Both workers are held inside a run when the callback throws: the call must
 * still be inside execute() while they are, the two runs in progress finish before the
 * exception arrives, and the six runs not yet started are not made. The driver then runs a
 * whole call. Workers left running would write through the latch, the counters and the results
 * of a frame the exception has already unwound. */
TEST(MonteCarloDriverTest, ProgressExceptionLeavesAfterTheRunsInProgress) {
  using apex::concurrency::test::Crew;
  using apex::concurrency::test::escapesWithin;
  using apex::concurrency::test::settles;
  constexpr std::uint32_t RUNS = 8;
  Crew<ReportedCall> crew(RUNS, true, 1U);
  crew.start([](ReportedCall& shared) { shared.call(); });
  ASSERT_TRUE(settles([&]() { return crew->inside.load(std::memory_order_acquire) == 2U; }))
      << "the two workers did not both start a run";
  ASSERT_TRUE(settles([&]() { return crew->threw.load(std::memory_order_acquire); }))
      << "the progress callback was not called with two runs started";
  EXPECT_FALSE(escapesWithin([&]() { return crew->caught.load(std::memory_order_acquire); }))
      << "the exception left execute() with both workers inside the call's runs";
  crew->open.store(true, std::memory_order_release);

  ASSERT_TRUE(crew.finish()) << "execute() did not return";
  EXPECT_TRUE(crew->caught.load());
  EXPECT_EQ(crew->message, "progress callback");
  EXPECT_EQ(crew->finishedAtCatch.load(), 2U) << "the runs in progress had not both finished";
  EXPECT_EQ(crew->finished.load(), 2U) << "a run was started after the callback threw";

  // The callback threw its one exception; the next call on the same driver is whole.
  const std::vector<int> PARAMS(RUNS, 21);
  const auto RESULTS = crew->driver.execute(PARAMS);
  EXPECT_EQ(RESULTS.completedRuns, RUNS);
  EXPECT_EQ(RESULTS.threadCount, 2U);
  for (const int VALUE : RESULTS.runs) {
    EXPECT_EQ(VALUE, 42);
  }
}

/** @test The progress callback never reports more runs started than the call has. A call of two
 * runs: one worker is held in run 0, the other makes run 1 and then counts once more to find
 * that none is left, which takes the count of runs handed out to three. */
TEST(MonteCarloDriverTest, ProgressNeverReportsMoreRunsThanTheCallHas) {
  using apex::concurrency::test::Crew;
  using apex::concurrency::test::escapesWithin;
  using apex::concurrency::test::settles;
  constexpr std::uint32_t RUNS = 2;
  Crew<ReportedCall> crew(RUNS, false, 0U);
  crew.start([](ReportedCall& shared) { shared.call(); });
  ASSERT_TRUE(settles([&]() {
    return crew->inside.load(std::memory_order_acquire) == 2U &&
           crew->finished.load(std::memory_order_acquire) == 1U &&
           crew->mostStarted.load(std::memory_order_acquire) == RUNS;
  })) << "run 1 did not finish and get reported with run 0 held";
  EXPECT_FALSE(escapesWithin([&]() {
    return crew->mostStarted.load(std::memory_order_acquire) > RUNS;
  })) << "the callback was told of more runs than the call has";
  crew->open.store(true, std::memory_order_release);

  ASSERT_TRUE(crew.finish()) << "execute() did not return";
  EXPECT_EQ(crew->completedRuns.load(), RUNS);
  EXPECT_EQ(crew->mostStarted.load(), RUNS);
  EXPECT_EQ(crew->totalReported.load(), RUNS);
}
