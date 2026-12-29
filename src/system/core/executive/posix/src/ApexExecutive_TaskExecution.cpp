/**
 * @file ApexExecutive_TaskExecution.cpp
 * @brief Implementation of task execution coordination and profiling.
 *
 * Execution Flow:
 *  1. Wait for startup signal
 *  2. Wait for clock synchronization
 *  3. Main loop: wait for tick, execute scheduler, profile, handle pause
 *  4. Exit on shutdown signal or clock stop
 *
 * Profiling Optimization:
 *  Timing points are only captured when profiling is enabled, achieving
 *  zero overhead when disabled (just a branch check per frame).
 *  When enabled, overhead is ~1-2us per sampled frame (0.01-0.02% at 100Hz).
 */

#include "src/system/core/executive/posix/inc/ApexExecutive.hpp"
#include "src/utilities/helpers/inc/Cpu.hpp"
#include "src/system/core/infrastructure/logs/inc/SystemLog.hpp"

#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <thread>
#include <cstring>
#include <vector>

#include <fmt/core.h>

namespace executive {

/* ----------------------------- Timing Helpers ----------------------------- */

/**
 * @struct TimingPoints
 * @brief Simplified timing breakdowns for actionable profiling.
 *
 * Captures timestamps at key execution points:
 *  - t0: Loop start (after wait)
 *  - t1: Before scheduler execution
 *  - t2: After scheduler execution
 *  - t3: After atomic operations (loop end)
 *  - tickNs: Clock tick timestamp (for latency measurement)
 *
 * All times in nanoseconds (high resolution).
 */
struct TimingPoints {
  std::int64_t t0Ns{0};   ///< Loop start (after wake from wait).
  std::int64_t t1Ns{0};   ///< Before scheduler execution.
  std::int64_t t2Ns{0};   ///< After scheduler execution.
  std::int64_t t3Ns{0};   ///< After atomic wrap-up (loop end).
  std::int64_t tickNs{0}; ///< Clock tick timestamp (for latency).
};

inline constexpr double nsToMs(std::int64_t ns) noexcept {
  return static_cast<double>(ns) / 1'000'000.0;
}

inline char* computeProfilingMetrics(const TimingPoints& tp, std::uint16_t tick,
                                     char* outBuf) noexcept {
  const double tickToExecMs = (tp.tickNs > 0) ? nsToMs(tp.t1Ns - tp.tickNs) : -1.0;
  const double execMs = nsToMs(tp.t2Ns - tp.t1Ns);
  const double wrapMs = nsToMs(tp.t3Ns - tp.t2Ns);
  const double loopMs = nsToMs(tp.t3Ns - tp.t0Ns);

  std::snprintf(outBuf, 256, "tick=%u tickToExec=%.3f exec=%.3f wrap=%.3f loop=%.3f ms", tick,
                tickToExecMs, execMs, wrapMs, loopMs);
  return outBuf;
}

/* ----------------------------- Task Execution ----------------------------- */

void ApexExecutive::executeTasks(std::promise<std::uint8_t>&& p) noexcept {
  // A reload command that reaches its handler on this thread is handed
  // to the external I/O thread.
  taskThreadId_.store(std::this_thread::get_id(), std::memory_order_release);

  // Wait for startup signal
  {
    std::unique_lock lock(cvMutex_);
    cvClockTick_.wait(lock, [this]() {
      return controlState_.startupRequested.load(std::memory_order_acquire) ||
             controlState_.shutdownRequested.load(std::memory_order_acquire);
    });

    if (controlState_.shutdownRequested.load(std::memory_order_acquire)) {
      sysLog_->info(label(), "Task execution not started (shutdown before startup)");
      p.set_value(static_cast<uint8_t>(Status::SUCCESS));
      return;
    }
  }

  sysLog_->debug(label(), "Task execution waiting for clock sync", 1);

  // Wait for clock synchronization
  while (!clockState_.isRunning.load(std::memory_order_acquire)) {
    std::unique_lock lock(cvMutex_);
    cvClockTick_.wait(lock, [this]() {
      return clockState_.isRunning.load(std::memory_order_acquire) ||
             controlState_.shutdownRequested.load(std::memory_order_acquire);
    });

    if (controlState_.shutdownRequested.load(std::memory_order_acquire)) {
      sysLog_->info(label(), "Task execution not started (shutdown before clock sync)");
      p.set_value(static_cast<uint8_t>(Status::SUCCESS));
      return;
    }
  }

  // Opt-in pre-clock census: measure every task's cold and steady cost
  // against its period budget before the first tick can be surprised
  // by one.
  if (runTaskCensus_) {
    (void)scheduler_.runTaskCensus(3);
  }

  sysLog_->info(label(), "Task execution started");

  // Main execution loop
  while (clockState_.isRunning.load(std::memory_order_acquire)) {
    // Check shutdown before waiting (early exit)
    if (controlState_.shutdownRequested.load(std::memory_order_acquire)) {
      break;
    }

    // Wait for a clock tick signal OR an outstanding backlog. The
    // backlog term is what makes catch-up real: the pending flag is a
    // boolean, so ticks signaled during a task-thread stall would
    // otherwise collapse into one wake and the deficit would pin
    // forever (observed as a constant, never-decaying lag).
    {
      std::unique_lock lock(cvMutex_);
      cvClockTick_.wait(lock, [this]() {
        return taskState_.stepPending.load(std::memory_order_acquire) ||
               taskState_.cycles.load(std::memory_order_acquire) <
                   clockState_.cycles.load(std::memory_order_acquire) ||
               controlState_.shutdownRequested.load(std::memory_order_acquire) ||
               swapKick_.load(std::memory_order_acquire);
      });
    }

    // A library swap asked for one attempt between cycles. Woken for that
    // alone, with no tick owed, the thread goes back to waiting.
    if (swapKick_.load(std::memory_order_acquire) &&
        swapKick_.exchange(false, std::memory_order_acq_rel)) {
      serviceLibrarySwap();
      const bool TICK_OWED = taskState_.stepPending.load(std::memory_order_acquire) ||
                             taskState_.cycles.load(std::memory_order_acquire) <
                                 clockState_.cycles.load(std::memory_order_acquire);
      if (!TICK_OWED && !controlState_.shutdownRequested.load(std::memory_order_acquire)) {
        continue;
      }
    }

    // Check shutdown after wake (covers both emergency and normal shutdown)
    if (controlState_.shutdownRequested.load(std::memory_order_acquire)) {
      break;
    }

    // Load current task cycle count
    const std::uint64_t taskCycles = taskState_.cycles.load(std::memory_order_acquire);

    // Profiling: Conditional timing capture (zero overhead when disabled)
    TimingPoints tp;
    const bool shouldProfile =
        (profilingState_.sampleEveryN > 0) && ((taskCycles % profilingState_.sampleEveryN) == 0);

    if (shouldProfile) {
      // t0: Loop start (just after wake)
      auto now = std::chrono::steady_clock::now();
      tp.t0Ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();

      // Load clock tick timestamp for latency measurement
      tp.tickNs = clockState_.lastTickNs.load(std::memory_order_acquire);
    }

    // Calculate tick to execute (wraps at clock frequency)
    const std::uint16_t tick = taskCycles % clockFrequency_;

    if (shouldProfile) {
      // t1: Just before scheduler execution
      tp.t1Ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count();
    }

    if (sysLog_->verbosity() >= 3) {
      sysLog_->debug(label(), fmt::format("Executing tasks for tick {}", tick), 3);
    }

    // Pre-tick command drain: commands that arrived since the last cycle
    // reach their components here, on the thread that owns component
    // dispatch. Telemetry is not framed here: the outboxes are drained,
    // framed and produced into the TX pipe by the external I/O thread,
    // which also frames replies, so the encoder scratch and the pipe
    // have one owner.
    if (interface_ && interface_->isInitialized()) {
      // Queued commands stay queued between the hold and the
      // publication of a library swap: one of them may unlock the
      // component or be meant for its replacement.
      if (!replacementPreparing_.load(std::memory_order_acquire)) {
        interface_->drainCommandsToComponents();
      }

      // Deferred RELOAD_EXECUTIVE: the ACK was framed and produced by the
      // external I/O thread on receipt, which also writes the wire. Give
      // that thread time to flush it before execv drops the connection;
      // its poll runs every millisecond, so a few of them is ample.
      if (controlState_.restartPending.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        sysLog_->flush();
        if (auto* sl = fileSystem_.swapLog()) {
          sl->flush();
        }

        // Build argv and exec.
        const std::string EXEC_STR = restartExecTarget_.string();
        std::vector<const char*> argv;
        argv.push_back(EXEC_STR.c_str());
        for (const auto& arg : args_) {
          argv.push_back(arg.c_str());
        }
        argv.push_back(nullptr);
        execv(EXEC_STR.c_str(), const_cast<char* const*>(argv.data()));

        // execv failed -- roll back bank swap and continue.
        const int EXEC_ERRNO = errno;
        sysLog_->warning(
            label(), static_cast<std::uint8_t>(0x01),
            fmt::format("execv failed (errno={}): {} -- system continues with old binary",
                        EXEC_ERRNO, std::strerror(EXEC_ERRNO)));
        if (restartDidSwapBinary_) {
          const std::string FN = restartExecTarget_.filename().string();
          if (fileSystem_.swapBankFile(system_core::filesystem::BIN_DIR, FN)) {
            sysLog_->info(label(), "RELOAD_EXECUTIVE: bank swap rolled back after execv failure");
          } else {
            sysLog_->warning(
                label(), static_cast<std::uint8_t>(0x01),
                "RELOAD_EXECUTIVE: bank swap rollback failed, on-disk state inconsistent");
          }
        }
        controlState_.restartPending.store(false, std::memory_order_release);
      }
    }

    // Execute scheduled tasks (core work). The scheduler takes the full
    // cycle count: a multi-second task's phase is defined on it.
    [[maybe_unused]] auto taskStatus = scheduler_.executeTasksOnCycleMulti(taskCycles);

    // Tick TimeServer first so any PPS edge captured this frame updates the
    // correlation before the action engine reads its time provider.
    timeServer_.tick(static_cast<std::uint32_t>(taskCycles));

    // The action phase runs on this thread and shares its data with the
    // tasks: watchpoints read task outputs and data-writes mutate task
    // inputs, including halt decisions. Dispatch is asynchronous, so the
    // tasks' ownership of that data has to end before the action phase
    // begins. Waiting until nothing is in flight is that boundary, and
    // the completed tasks' writes become visible here through it. A task
    // overrunning from an earlier cycle holds it too: the violation the
    // scheduler records for the overrun does not end its ownership.
    //
    // The wait is bounded by this frame: it may use what is left of the
    // period that began at the tick this cycle answers, less a tenth of
    // the period kept back for the action phase and the loop's tail, so
    // a worker that finishes late still leaves the phase room to run
    // before the next tick. When the loop is already past that point --
    // draining a backlog -- the wait is a single poll. A fixed bound of
    // one period would instead carry every held cycle into the next
    // frame. On expiry the action phase is skipped for this cycle rather
    // than run against data a worker is still writing, and skipped again
    // each cycle until the worker finishes: a long overrun suspends the
    // engine, not the executive. The engine is level- and time-driven,
    // so a skipped cycle resolves on the next one that runs.
    //
    // The tick this cycle answers is the one whose count is taskCycles + 1.
    // Its frame starts at the grid instant it was due, read with its count
    // under the clock's generation: the same even generation before and
    // after both loads means they describe one tick. The grid instant, not
    // the emission stamp: a tick the clock emits late opens the frame it
    // was due to open, so a late cycle has less of it, never a fresh one
    // overlapping the next. A generation in flux after a few tries, or a
    // count past this cycle's, means the clock has moved on and this cycle
    // is behind: an older cycle is not given a newer tick's frame, so its
    // wait is a single poll.
    const std::uint64_t PERIOD_NS =
        (clockFrequency_ > 0U) ? (1000000000ULL / clockFrequency_) : 1000000ULL;
    const std::uint64_t PHASE_RESERVE_NS = PERIOD_NS / 10U;
    std::uint64_t tickCycles = 0U;
    std::int64_t tickStampNs = 0;
    bool coherent = false;
    for (unsigned attempt = 0U; attempt < 8U && !coherent; ++attempt) {
      const std::uint32_t GEN0 = clockState_.tickGeneration.load(std::memory_order_acquire);
      tickCycles = clockState_.cycles.load(std::memory_order_acquire);
      tickStampNs = clockState_.lastTickDeadlineNs.load(std::memory_order_acquire);
      const std::uint32_t GEN1 = clockState_.tickGeneration.load(std::memory_order_acquire);
      coherent = (GEN0 == GEN1) && ((GEN0 & 1U) == 0U);
      if (!coherent) {
        apex::helpers::cpu::relax();
      }
    }
    const bool BACKLOG = !coherent || tickCycles != taskCycles + 1U;
    // The wait's end is an instant on the clock's grid, handed to the
    // scheduler as that instant: whatever holds this thread between here
    // and the wait is taken from the frame, never added to it, and a
    // frame already over is a poll. A cycle behind gets no frame at all.
    std::uint64_t waitEndNs = 0U;
    if (BACKLOG) {
      actionWaitBacklogPolls_.fetch_add(1U, std::memory_order_relaxed);
    } else {
      waitEndNs = static_cast<std::uint64_t>(tickStampNs) + PERIOD_NS - PHASE_RESERVE_NS;
    }
    const std::uint64_t WAIT_END_NS = waitEndNs;
    onWaitDeadlineSelected(taskCycles, WAIT_END_NS);
    // Whether this cycle starts behind is read again here, plainly and
    // apart from the budget logic above, so the wait it is then granted
    // is recorded whatever that logic decided.
    const bool BEHIND_AT_WAIT =
        clockState_.cycles.load(std::memory_order_acquire) > taskCycles + 1U;
    const std::uint64_t WAIT_START_NS = apex::helpers::cpu::getMonotonicNs();
    const bool TASKS_DONE = scheduler_.waitForInFlightTasksUntil(WAIT_END_NS);
    if (BEHIND_AT_WAIT) {
      const std::uint64_t WAITED_NS = apex::helpers::cpu::getMonotonicNs() - WAIT_START_NS;
      if (WAITED_NS > actionWaitBehindMaxNs_.load(std::memory_order_relaxed)) {
        actionWaitBehindMaxNs_.store(WAITED_NS, std::memory_order_release);
      }
    }
    if (TASKS_DONE) {
      // A library swap another thread handed over is published here,
      // with this cycle's tasks finished and none dispatched since.
      if (swapPending_.load(std::memory_order_acquire)) {
        serviceLibrarySwap();
      }

      // Run action engine: evaluate watchpoints, tick sequences, apply
      // data-writes, on the completed tasks' outputs. Not between the
      // hold and the publication of a library swap: an action's write
      // or command for the component would go to the instance about to
      // be retired, and an unlock would have that instance's tasks
      // dispatched beside its replacement's onBusReady(). The engine is
      // level- and time-driven, so a held cycle resolves on the next
      // one that runs.
      if (replacementPreparing_.load(std::memory_order_acquire)) {
        actionPhaseHolds_.fetch_add(1U, std::memory_order_relaxed);
      } else {
        actionComp_.tick(static_cast<std::uint32_t>(taskCycles));
      }
    } else if (!controlState_.shutdownRequested.load(std::memory_order_acquire)) {
      constexpr std::size_t BARRIER_LOG_INTERVAL = 1024U;
      const std::size_t TIMEOUTS = scheduler_.totalInFlightWaitTimeouts();
      if (TIMEOUTS == 1U || (TIMEOUTS % BARRIER_LOG_INTERVAL) == 0U) {
        sysLog_->warning(label(), static_cast<std::uint8_t>(0x01),
                         fmt::format("Action phase skipped at cycle {}: a task is still "
                                     "running at the wait's end{} (total skips: {}) -- "
                                     "in-flight: {}",
                                     taskCycles, BACKLOG ? ", polled while behind the clock" : "",
                                     TIMEOUTS, scheduler_.inFlightSummary(4)));
      }
    }

    if (shouldProfile) {
      // t2: Just after scheduler returns
      tp.t2Ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count();
    }

    // Increment the cycle counter, then clear the step flag only once
    // caught up with the clock: while a backlog remains, the wait
    // predicate falls through immediately and the deficit drains
    // back-to-back. (A tick arriving after the clear re-sets the flag
    // from the clock side, so under-clearing is at worst one benign
    // extra wake.)
    const std::uint64_t DONE = taskState_.cycles.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (DONE >= clockState_.cycles.load(std::memory_order_acquire)) {
      taskState_.stepPending.store(false, std::memory_order_release);
    }

    if (shouldProfile) {
      // t3: After atomic operations (loop end)
      tp.t3Ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count();

      // Compute and log profiling metrics
      const double loopMs = nsToMs(tp.t3Ns - tp.t0Ns);

      // Update min/max/total statistics
      if (loopMs < profilingState_.minLoopTimeMs) {
        profilingState_.minLoopTimeMs = loopMs;
      }
      if (loopMs > profilingState_.maxLoopTimeMs) {
        profilingState_.maxLoopTimeMs = loopMs;
      }
      profilingState_.totalLoopTimeMs += loopMs;
      profilingState_.sampleCount++;

      // Format and log detailed breakdown (stack-allocated buffer)
      char metricsBuf[256];
      computeProfilingMetrics(tp, tick, metricsBuf);
      profLog_->info(label(), metricsBuf);
    }

    // Handle pause (check after completing tick)
    if (controlState_.isPaused.load(std::memory_order_acquire)) {
      sysLog_->info(label(), fmt::format("Task execution paused at cycle {}",
                                         taskState_.cycles.load(std::memory_order_acquire)));

      // Parked until resume or shutdown. A library swap wakes the thread
      // for one attempt and it parks again.
      std::unique_lock lock(cvMutex_);
      for (;;) {
        cvPause_.wait(lock, [this]() {
          return !controlState_.isPaused.load(std::memory_order_acquire) ||
                 controlState_.shutdownRequested.load(std::memory_order_acquire) ||
                 swapKick_.load(std::memory_order_acquire);
        });
        if (!swapKick_.exchange(false, std::memory_order_acq_rel)) {
          break;
        }
        lock.unlock();
        serviceLibrarySwap();
        lock.lock();
      }

      if (controlState_.shutdownRequested.load(std::memory_order_acquire)) {
        break;
      }

      sysLog_->info(label(), "Task execution resumed");
    }
  }

  // No swap is published from here on: a caller waiting for one is told
  // now instead of at the end of its wait.
  {
    std::lock_guard lock(swapMutex_);
    swapClosed_ = true;
  }
  cvSwapDone_.notify_all();

  sysLog_->info(label(), fmt::format("Task execution stopped ({} cycles)",
                                     taskState_.cycles.load(std::memory_order_acquire)));
  p.set_value(static_cast<uint8_t>(Status::SUCCESS));
}

} // namespace executive
