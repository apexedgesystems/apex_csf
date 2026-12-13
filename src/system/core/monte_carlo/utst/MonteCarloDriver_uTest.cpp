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
#include "src/utilities/concurrency/utst/support/ThreadStartFault.hpp"
#include "src/utilities/concurrency/utst/support/Waiting.hpp"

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

  static DriverConfig threeWorkers() {
    DriverConfig config;
    config.threadCount = 3;
    return config;
  }

  std::atomic<bool> open{false};
  std::atomic<std::uint32_t> inside{0};
  std::atomic<std::uint32_t> runs{0};
  std::atomic<std::uint32_t> completedCalls{0};
  std::atomic<std::uint32_t> refusedCalls{0};
  std::atomic<std::uint32_t> wrongResults{0};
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

  void call() {
    const std::vector<int> PARAMS(RUNS_PER_CALL, 21);
    try {
      const auto RESULTS = driver.execute(PARAMS);
      bool right = RESULTS.completedRuns == RUNS_PER_CALL && RESULTS.threadCount >= 1U;
      for (const int VALUE : RESULTS.runs) {
        right = right && VALUE == 42;
      }
      (right ? completedCalls : wrongResults).fetch_add(1, std::memory_order_acq_rel);
    } catch (const std::runtime_error&) {
      refusedCalls.fetch_add(1, std::memory_order_acq_rel);
    }
  }
};

} // namespace

/** @test Calls that overlap on one driver all return. The pool's ring holds four tasks for three
 * workers. With all three workers held inside a run of the first call, three more calls each
 * offer three tasks: in the order they are started the ring takes all of the second call's, one
 * of the third's and none of the fourth's. A call the pool took at least one task from completes
 * every one of its runs with the workers it got; a call it took none from throws. A refused
 * task that is dropped while the latch still waits for it leaves its call waiting for good,
 * which the bound catches. */
TEST(MonteCarloDriverTest, OverlappingExecutesReturnWhenThePoolRefusesTasks) {
  using apex::concurrency::test::Crew;
  using apex::concurrency::test::settles;
  constexpr std::uint32_t CALLS = 4;
  Crew<OverlappingCalls> crew;
  crew.start([](OverlappingCalls& shared) { shared.call(); });
  ASSERT_TRUE(settles([&]() { return crew->inside.load(std::memory_order_acquire) == 3U; }))
      << "the first call's three workers did not all start a run";
  for (std::uint32_t later = 1; later < CALLS; ++later) {
    crew.start([](OverlappingCalls& shared) { shared.call(); });
    // Long enough for the call to have offered its tasks; it then waits or throws.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  crew->open.store(true, std::memory_order_release);

  ASSERT_TRUE(crew.finish()) << "an execute() call did not return";
  EXPECT_EQ(crew->wrongResults.load(), 0U);
  EXPECT_GE(crew->completedCalls.load(), 1U);
  EXPECT_EQ(crew->completedCalls.load() + crew->refusedCalls.load(), CALLS);
  EXPECT_EQ(crew->runs.load(), crew->completedCalls.load() * OverlappingCalls::RUNS_PER_CALL);
}
