/**
 * @file SequenceGroup_uTest.cpp
 * @brief Unit tests for SequenceGroup phase sequencing.
 *
 * Coverage:
 *  - Registry lookup (addTask/getSeqInfo)
 *  - Counter lifecycle (initial value, reset, wrap at maxPhase)
 *  - Cross-thread phase ordering (waitForPhase/advancePhase)
 *  - A waiter whose phase is late gives its CPU up: the spin before the
 *    park is bounded in time
 *  - The frame contract at its boundary: a tail-phase waiter that loses
 *    the counter to a wrap completes in the following cycle -- delayed,
 *    never corrupt
 *
 * The cross-thread tests are the TSan witnesses for the phase hand-off;
 * run them under ThreadSanitizer pinned to one CPU with --gtest_repeat
 * to force thin interleavings.
 */

#include "src/system/core/infrastructure/schedulable/inc/SequenceGroup.hpp"
#include "src/system/core/infrastructure/schedulable/inc/SchedulableTask.hpp"
#include "src/utilities/concurrency/inc/Delegate.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <thread>

#include <time.h>

using apex::concurrency::DelegateU8;
using system_core::schedulable::advancePhase;
using system_core::schedulable::SchedulableTask;
using system_core::schedulable::SequenceGroup;
using system_core::schedulable::waitForPhase;
using system_core::schedulable::wakeWaiters;

namespace {

std::uint8_t noopTask(void*) noexcept { return 0; }

SchedulableTask makeTask(std::string_view label) {
  return SchedulableTask(DelegateU8{&noopTask, nullptr}, label);
}

} // namespace

/* ----------------------------- Registry Tests ----------------------------- */

/** @test Registered tasks resolve to their phase and maxPhase. */
TEST(SequenceGroupTest, RegistryLookupReturnsSeqInfo) {
  SequenceGroup seq(3);
  SchedulableTask a = makeTask("a");
  SchedulableTask b = makeTask("b");

  seq.addTask(a, 1);
  seq.addTask(b, 3);

  const auto* infoA = seq.getSeqInfo(&a);
  ASSERT_NE(infoA, nullptr);
  EXPECT_EQ(infoA->phase, 1);
  EXPECT_EQ(infoA->maxPhase, 3);

  const auto* infoB = seq.getSeqInfo(&b);
  ASSERT_NE(infoB, nullptr);
  EXPECT_EQ(infoB->phase, 3);
}

/** @test Unregistered tasks resolve to nullptr. */
TEST(SequenceGroupTest, UnregisteredTaskHasNoSeqInfo) {
  SequenceGroup seq(2);
  SchedulableTask stranger = makeTask("stranger");

  EXPECT_EQ(seq.getSeqInfo(&stranger), nullptr);
}

/* ----------------------------- Counter Tests ----------------------------- */

/** @test Counter starts at phase 1 and reset restores it. */
TEST(SequenceGroupTest, CounterStartsAtOneAndResets) {
  SequenceGroup seq(3);

  EXPECT_EQ(seq.counter()->load(), 1);

  advancePhase(*seq.counter(), seq.maxPhase());
  EXPECT_EQ(seq.counter()->load(), 2);

  seq.reset();
  EXPECT_EQ(seq.counter()->load(), 1);
}

/** @test The final advance of a cycle wraps the counter to phase 1. */
TEST(SequenceGroupTest, AdvanceWrapsAtMaxPhase) {
  SequenceGroup seq(3);

  advancePhase(*seq.counter(), seq.maxPhase()); // 1 -> 2
  advancePhase(*seq.counter(), seq.maxPhase()); // 2 -> 3
  EXPECT_EQ(seq.counter()->load(), 3);

  advancePhase(*seq.counter(), seq.maxPhase()); // 3 -> wrap
  EXPECT_EQ(seq.counter()->load(), 1);
}

/* ----------------------------- Cross-Thread Ordering ----------------------------- */

/**
 * @test Three phases on three threads execute in phase order.
 *
 * Each thread waits for its phase, stamps its slot in the execution
 * log, and advances. The log must come out in phase order regardless
 * of thread start order.
 */
TEST(SequenceGroupTest, ChainExecutesInPhaseOrder) {
  SequenceGroup seq(3);

  std::atomic<int> logIdx{0};
  std::array<int, 3> order{-1, -1, -1};

  auto worker = [&seq, &logIdx, &order](int phase) {
    EXPECT_TRUE(waitForPhase(*seq.counter(), phase));
    order[logIdx.fetch_add(1, std::memory_order_acq_rel)] = phase;
    advancePhase(*seq.counter(), seq.maxPhase());
  };

  // Start in reverse phase order to make the sequencing do the work.
  std::thread t3(worker, 3);
  std::thread t2(worker, 2);
  std::thread t1(worker, 1);
  t1.join();
  t2.join();
  t3.join();

  EXPECT_EQ(order[0], 1);
  EXPECT_EQ(order[1], 2);
  EXPECT_EQ(order[2], 3);
  EXPECT_EQ(seq.counter()->load(), 1); // Full cycle wrapped back.
}

/**
 * @test Frame contract at its boundary: a tail waiter that loses the
 *       counter to a wrap completes in the next cycle.
 *
 * Constructs the overrun deliberately: the full cycle advances (and
 * wraps) before the phase-3 waiter ever samples the counter. The
 * waiter must then complete when the NEXT cycle reaches phase 3 --
 * delayed by one cycle, never lost and never corrupt.
 */
TEST(SequenceGroupTest, TailWaiterDelayedByWrapCompletesNextCycle) {
  SequenceGroup seq(3);

  std::atomic<bool> tailReleased{false};
  std::atomic<bool> tailDone{false};

  std::thread tail([&]() {
    while (!tailReleased.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    EXPECT_TRUE(waitForPhase(*seq.counter(), 3));
    tailDone.store(true, std::memory_order_release);
  });

  // Full cycle completes before the tail waiter looks: 1->2->3->wrap.
  advancePhase(*seq.counter(), seq.maxPhase());
  advancePhase(*seq.counter(), seq.maxPhase());
  advancePhase(*seq.counter(), seq.maxPhase());
  ASSERT_EQ(seq.counter()->load(), 1);

  // Tail samples a wrapped counter: 1 < 3, so it must wait.
  tailReleased.store(true, std::memory_order_release);
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_FALSE(tailDone.load(std::memory_order_acquire));

  // Next cycle reaches phase 3: the delayed waiter completes.
  advancePhase(*seq.counter(), seq.maxPhase()); // 1 -> 2
  advancePhase(*seq.counter(), seq.maxPhase()); // 2 -> 3
  tail.join();
  EXPECT_TRUE(tailDone.load(std::memory_order_acquire));
}

/**
 * @test A waiter whose phase is late stops spinning and sleeps.
 *
 * The phase arrives WAIT_MS after the waiter starts. The waiter's own
 * CPU time over the call is what it spent spinning: the spin's bound,
 * tens of microseconds, and the cost of going to sleep and waking. A
 * spin counted in rounds lasts as long as the CPU makes it, and on a
 * core whose relax takes tens of nanoseconds it burned tens of
 * milliseconds here. CPU time, not elapsed time, is compared, so a
 * waiter kept off its CPU by the host does not read as one that spun.
 */
TEST(SequenceGroupTest, AWaiterWhosePhaseIsLateSleeps) {
  constexpr auto WAIT_MS = std::chrono::milliseconds(200);
  constexpr std::int64_t CPU_LIMIT_NS = 5'000'000;
  SequenceGroup seq(2);

  std::atomic<std::int64_t> cpuNs{-1};
  std::atomic<bool> waiting{false};
  std::thread waiter([&]() {
    const auto CPU_NOW = []() {
      timespec ts{};
      ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
      return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
    };
    const std::int64_t BEFORE = CPU_NOW();
    waiting.store(true, std::memory_order_release);
    EXPECT_TRUE(waitForPhase(*seq.counter(), 2));
    cpuNs.store(CPU_NOW() - BEFORE, std::memory_order_release);
  });

  while (!waiting.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(WAIT_MS);
  EXPECT_EQ(cpuNs.load(std::memory_order_acquire), -1) << "the waiter returned before its phase";
  advancePhase(*seq.counter(), seq.maxPhase()); // 1 -> 2
  waiter.join();

  EXPECT_GE(cpuNs.load(std::memory_order_acquire), 0);
  EXPECT_LT(cpuNs.load(std::memory_order_acquire), CPU_LIMIT_NS);
}

/**
 * @test No advance is lost on a waiter that is on its way to sleep.
 *
 * advancePhase() makes its wake call only when a waiter is counted
 * asleep, and the waiter counts itself before it reads the counter for
 * the last time. The window between is where a wake could be lost: the
 * waiter would sleep on a phase that has already come. Each round holds
 * the phase back for a time swept across the spin's bound, 10 to 30 us,
 * so that advances land before the waiter leaves its spin, while it
 * goes to sleep and after it sleeps. A waiter still waiting after two
 * seconds is counted as stranded and released by hand, so a lost wake
 * fails the case instead of hanging it.
 */
TEST(SequenceGroupTest, AnAdvanceRacingTheParkWakesTheWaiter) {
  constexpr int ROUNDS = 4000;
  constexpr auto STRANDED_AFTER = std::chrono::seconds(2);
  std::atomic<int> counter{1};
  std::atomic<int> roundsDone{0};
  std::atomic<bool> giveUp{false};

  std::thread waiter([&]() {
    for (int r = 0; r < ROUNDS; ++r) {
      // Round r's phase is r + 2: the counter after r + 1 advances.
      if (!waitForPhase(counter, r + 2, &giveUp)) {
        return;
      }
      roundsDone.store(r + 1, std::memory_order_release);
    }
  });

  int stranded = 0;
  for (int r = 0; r < ROUNDS && stranded == 0; ++r) {
    const std::uint64_t HOLD_NS = 10'000U + static_cast<std::uint64_t>(r % 400) * 50U;
    const std::uint64_t HELD_FROM = apex::helpers::cpu::getMonotonicNs();
    while (apex::helpers::cpu::getMonotonicNs() - HELD_FROM < HOLD_NS) {
      apex::helpers::cpu::relax();
    }
    advancePhase(counter, std::numeric_limits<int>::max());

    const auto DEADLINE = std::chrono::steady_clock::now() + STRANDED_AFTER;
    while (roundsDone.load(std::memory_order_acquire) != r + 1) {
      if (std::chrono::steady_clock::now() > DEADLINE) {
        ++stranded;
        giveUp.store(true, std::memory_order_release);
        wakeWaiters(counter);
        break;
      }
      apex::helpers::cpu::relax();
    }
  }
  if (stranded != 0) {
    // The waiter may be asleep on the value it last read: change it.
    counter.store(system_core::schedulable::SEQ_SHUTDOWN, std::memory_order_seq_cst);
    wakeWaiters(counter);
  }
  waiter.join();

  EXPECT_EQ(stranded, 0) << "a waiter slept through an advance";
  EXPECT_EQ(roundsDone.load(std::memory_order_acquire), ROUNDS);
  EXPECT_EQ(system_core::schedulable::detail::parkedWaiters.value.load(std::memory_order_acquire),
            0);
}

/**
 * @test Sustained multi-cycle hand-off across threads.
 *
 * Three phase workers cycle the chain 500 times. Every worker is gated
 * on frame completion the way the scheduler gates tasks on dispatch --
 * once per frame. Without that gate a worker whose phase check stays
 * satisfied after its own advance (phase 1 always; phase 2 while the
 * counter sits at 3) could lap the chain and strand the tail. This is
 * the standing TSan witness for waitForPhase/advancePhase pairing
 * under repeated wraps; the counter must land exactly back at phase 1.
 */
TEST(SequenceGroupTest, SustainedCyclesHandOffCleanly) {
  SequenceGroup seq(3);
  constexpr int CYCLES = 500;

  std::atomic<int> executions{0};
  std::atomic<int> framesDone{0}; // Stands in for the per-frame dispatch gate.

  auto worker = [&seq, &executions, &framesDone](int phase) {
    for (int c = 0; c < CYCLES; ++c) {
      while (framesDone.load(std::memory_order_acquire) < c) {
        std::this_thread::yield();
      }
      EXPECT_TRUE(waitForPhase(*seq.counter(), phase));
      executions.fetch_add(1, std::memory_order_acq_rel);
      advancePhase(*seq.counter(), seq.maxPhase());
      if (phase == 3) {
        framesDone.fetch_add(1, std::memory_order_acq_rel);
      }
    }
  };

  std::thread t1(worker, 1);
  std::thread t2(worker, 2);
  std::thread t3(worker, 3);
  t1.join();
  t2.join();
  t3.join();

  EXPECT_EQ(executions.load(), 3 * CYCLES);
  EXPECT_EQ(seq.counter()->load(), 1);
}
