/**
 * @file SchedulerTaskStats_uTest.cpp
 * @brief Unit tests for per-task runtime stats and the loss diagnostics.
 *
 * Coverage:
 *  - Completion path populates lastRuntime/maxRuntime/completions.
 *  - A task still running at re-dispatch counts a per-task deadline
 *    violation (the attribution the field FATALs rely on).
 *  - GET_TASK_STATS returns a populated snapshot row for the task.
 *  - inFlightSummary names an in-flight task and reads "none" idle.
 *  - Tasks that return a failure code are reported by a later tick, in its
 *    status and in the log, however many fail at once.
 */

#include "src/system/core/components/scheduler/posix/inc/SchedulerMultiThread.hpp"
#include "src/system/core/components/scheduler/posix/inc/SchedulerTlm.hpp"
#include "src/system/core/infrastructure/schedulable/inc/SchedulableTask.hpp"
#include "src/utilities/concurrency/inc/Delegate.hpp"

#include <gtest/gtest.h>

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
#include <string>
#include <thread>
#include <vector>

using apex::concurrency::DelegateU8;
using system_core::schedulable::SchedulableTask;
using system_core::scheduler::SchedulerMultiThread;
using system_core::scheduler::SchedulerTaskStatsTlm;
using system_core::scheduler::SchedulerTlmOpcode;
using system_core::scheduler::Status;
using system_core::scheduler::TaskConfig;

namespace {

std::atomic<bool> gHold{false};

std::uint8_t quickTask(void*) noexcept { return 0; }

std::uint8_t failingTask(void*) noexcept { return 7; }

std::uint8_t holdTask(void*) noexcept {
  while (gHold.load(std::memory_order_acquire)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return 0;
}

std::filesystem::path testLogDir() {
  const auto DIR = std::filesystem::temp_directory_path() /
                   ("scheduler_taskstats_utest_" + std::to_string(::getpid()));
  std::filesystem::create_directories(DIR);
  return DIR;
}

void waitForCompletions(SchedulerMultiThread& sched, std::uint32_t want) {
  for (int i = 0; i < 2000; ++i) {
    sched.populateTaskStatsTlm();
    std::vector<std::uint8_t> resp;
    if (sched.handleCommand(static_cast<std::uint16_t>(SchedulerTlmOpcode::GET_TASK_STATS), {},
                            resp) == 0 &&
        resp.size() == sizeof(SchedulerTaskStatsTlm)) {
      SchedulerTaskStatsTlm tlm{};
      std::memcpy(&tlm, resp.data(), sizeof(tlm));
      if (tlm.taskCount > 0 && tlm.rows[0].maxRuntimeUs > 0) {
        return;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    (void)want;
  }
}

} // namespace

/** @test Completion populates runtime counters and the stats snapshot. */
TEST(SchedulerTaskStatsTest, CompletionPopulatesCounters) {
  SchedulerMultiThread sched(100, testLogDir());
  ASSERT_EQ(sched.init(), 0);

  DelegateU8 del{&quickTask, nullptr};
  SchedulableTask task(del, "quick");
  ASSERT_EQ(sched.addTask(task, TaskConfig(100, 1, 0)), Status::SUCCESS);

  (void)sched.executeTasksOnTickMulti(0);
  waitForCompletions(sched, 1);

  std::vector<std::uint8_t> resp;
  ASSERT_EQ(
      sched.handleCommand(static_cast<std::uint16_t>(SchedulerTlmOpcode::GET_TASK_STATS), {}, resp),
      0);
  ASSERT_EQ(resp.size(), sizeof(SchedulerTaskStatsTlm));
  SchedulerTaskStatsTlm tlm{};
  std::memcpy(&tlm, resp.data(), sizeof(tlm));

  EXPECT_EQ(tlm.taskCount, 1U);
  EXPECT_EQ(tlm.truncated, 0U);
  EXPECT_GT(tlm.rows[0].maxRuntimeUs, 0U);
  EXPECT_EQ(tlm.rows[0].violations16, 0U);

  sched.shutdown();
}

/** @test A task still running at re-dispatch counts its own violation. */
TEST(SchedulerTaskStatsTest, StillRunningCountsPerTaskViolation) {
  SchedulerMultiThread sched(100, testLogDir());
  ASSERT_EQ(sched.init(), 0);

  gHold.store(true, std::memory_order_release);
  DelegateU8 del{&holdTask, nullptr};
  SchedulableTask task(del, "holder");
  ASSERT_EQ(sched.addTask(task, TaskConfig(100, 1, 0)), Status::SUCCESS);

  (void)sched.executeTasksOnTickMulti(0);
  std::this_thread::sleep_for(std::chrono::milliseconds(20)); // Let it start and hold.
  (void)sched.executeTasksOnTickMulti(0); // Re-dispatch: still running -> violation.

  std::vector<std::uint8_t> resp;
  ASSERT_EQ(
      sched.handleCommand(static_cast<std::uint16_t>(SchedulerTlmOpcode::GET_TASK_STATS), {}, resp),
      0);
  SchedulerTaskStatsTlm tlm{};
  std::memcpy(&tlm, resp.data(), sizeof(tlm));
  EXPECT_GE(tlm.rows[0].violations16, 1U);

  // The violated task is also what in-flight diagnostics must name.
  EXPECT_NE(sched.inFlightSummary(4).find(":"), std::string::npos);

  gHold.store(false, std::memory_order_release);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  sched.shutdown();
}

/** @test Idle scheduler reports no in-flight tasks. */
TEST(SchedulerTaskStatsTest, InFlightSummaryIdleReadsNone) {
  SchedulerMultiThread sched(100, testLogDir());
  ASSERT_EQ(sched.init(), 0);
  EXPECT_EQ(sched.inFlightSummary(4), "none");
  sched.shutdown();
}

/**
 * @test Tasks that return a failure code are reported by a later tick.
 *
 * Twenty tasks fail at tick 0, more than a pool records by name between two
 * collections. A later tick returns WARN_TASK_NON_SUCCESS_RET, and the log
 * accounts for all twenty: a line for each failure recorded by name and a
 * count of the rest. A worker records a failure after the task has returned,
 * so the ticks that collect go on for a while after the tasks are done.
 */
TEST(SchedulerTaskStatsTest, FailedTasksAreReportedByALaterTick) {
  constexpr std::size_t TASKS = 20;
  const std::filesystem::path DIR = testLogDir() / "failed_tasks";
  std::filesystem::remove_all(DIR);
  std::filesystem::create_directories(DIR);

  std::size_t warned = 0;
  {
    SchedulerMultiThread sched(100, DIR);
    ASSERT_EQ(sched.init(), 0);

    DelegateU8 del{&failingTask, nullptr};
    std::vector<std::unique_ptr<SchedulableTask>> tasks;
    for (std::size_t i = 0; i < TASKS; ++i) {
      tasks.push_back(std::make_unique<SchedulableTask>(del, "failing"));
      ASSERT_EQ(sched.addTask(*tasks.back(), TaskConfig(1, 1, 0)), Status::SUCCESS);
    }

    EXPECT_EQ(sched.executeTasksOnTickMulti(0), Status::SUCCESS);
    ASSERT_TRUE(sched.waitForInFlightTasks(5'000'000'000ULL));
    for (std::uint16_t tick = 1; tick < 100; ++tick) {
      if (sched.executeTasksOnTickMulti(tick) == Status::WARN_TASK_NON_SUCCESS_RET) {
        ++warned;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    sched.shutdown();
  }
  EXPECT_GE(warned, 1U) << "no tick reported the failures";

  std::size_t named = 0;
  std::size_t counted = 0;
  const std::regex REST("([0-9]+) more task failures since the last tick");
  for (const auto& entry : std::filesystem::recursive_directory_iterator(DIR)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    std::ifstream log(entry.path());
    for (std::string line; std::getline(log, line);) {
      if (line.find("Task 'failing' returned error code 7") != std::string::npos) {
        ++named;
      }
      std::smatch rest;
      if (std::regex_search(line, rest, REST)) {
        counted += std::stoul(rest[1].str());
      }
    }
  }
  EXPECT_GE(named, 1U);
  EXPECT_EQ(named + counted, TASKS) << named << " by name, " << counted << " by count";
}
