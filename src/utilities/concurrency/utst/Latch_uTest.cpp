/**
 * @file Latch_uTest.cpp
 * @brief Unit tests for concurrency::Latch.
 *
 * Notes:
 *  - Tests verify countdown semantics and wait behavior.
 *  - Concurrent tests use multiple threads to verify synchronization.
 */

#include "src/utilities/concurrency/inc/Latch.hpp"
#include "src/utilities/concurrency/utst/support/Crew.hpp"
#include "src/utilities/concurrency/utst/support/Waiting.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using apex::concurrency::Latch;
using apex::concurrency::test::Crew;
using apex::concurrency::test::CrewState;
using apex::concurrency::test::escapesWithin;
using apex::concurrency::test::settles;

/* ----------------------------- Basic Operations Tests ----------------------------- */

class LatchTest : public ::testing::Test {};

/** @test Latch with count 0 is immediately triggered */
TEST_F(LatchTest, ZeroCountImmediatelyTriggered) {
  Latch latch(0);
  EXPECT_TRUE(latch.tryWait());
  EXPECT_EQ(latch.count(), 0U);
}

/** @test Latch with positive count is not triggered */
TEST_F(LatchTest, PositiveCountNotTriggered) {
  Latch latch(3);
  EXPECT_FALSE(latch.tryWait());
  EXPECT_EQ(latch.count(), 3U);
}

/** @test countDown with value decrements by that amount */
TEST_F(LatchTest, CountDownWithValue) {
  Latch latch(5);
  latch.countDown(3);
  EXPECT_EQ(latch.count(), 2U);
}

/** @test countDown to zero triggers latch */
TEST_F(LatchTest, CountDownToZeroTriggers) {
  Latch latch(2);
  latch.countDown();
  EXPECT_FALSE(latch.tryWait());
  latch.countDown();
  EXPECT_TRUE(latch.tryWait());
}

/** @test countDown past zero clamps to zero */
TEST_F(LatchTest, CountDownPastZeroClamps) {
  Latch latch(2);
  latch.countDown(10);
  EXPECT_EQ(latch.count(), 0U);
  EXPECT_TRUE(latch.tryWait());
}

/** @test countDown on already-triggered latch is safe */
TEST_F(LatchTest, CountDownOnTriggeredIsSafe) {
  Latch latch(1);
  latch.countDown();
  EXPECT_TRUE(latch.tryWait());

  latch.countDown(); // Should be safe
  EXPECT_TRUE(latch.tryWait());
  EXPECT_EQ(latch.count(), 0U);
}

/* ----------------------------- Wait Tests ----------------------------- */

/** @test wait() on a latch that has already triggered returns. It runs on a thread the case
 * waits for with a bound, so a wait that does not look at the count first fails the case. */
TEST_F(LatchTest, WaitOnTriggeredReturns) {
  struct Triggered : CrewState {
    Latch latch{0};
  };
  Crew<Triggered> crew;
  crew.start([](Triggered& state) { state.latch.wait(); });
  ASSERT_TRUE(crew.finish()) << "wait() did not return on a triggered latch";
}

/** @test wait() blocks while the count is above zero and returns once it reaches zero. */
TEST_F(LatchTest, WaitBlocksUntilCountDown) {
  struct Waiting : CrewState {
    Latch latch{1};
    std::atomic<bool> waiting{false};
    std::atomic<bool> done{false};
  };
  Crew<Waiting> crew;
  crew.start([](Waiting& state) {
    state.waiting.store(true, std::memory_order_release);
    state.latch.wait();
    state.done.store(true, std::memory_order_release);
  });

  ASSERT_TRUE(settles([&]() { return crew->waiting.load(); }));
  EXPECT_FALSE(escapesWithin([&]() { return crew->done.load(); }))
      << "wait() returned with the count at one";

  crew->latch.countDown();
  ASSERT_TRUE(crew.finish()) << "wait() did not return after the count reached zero";
  EXPECT_TRUE(crew->done.load());
}

/** @test waitFor returns true on triggered latch */
TEST_F(LatchTest, WaitForSucceedsOnTriggered) {
  Latch latch(0);
  EXPECT_TRUE(latch.waitFor(std::chrono::seconds(1)));
}

/** @test waitFor times out on untriggered latch */
TEST_F(LatchTest, WaitForTimesOut) {
  Latch latch(1);

  const auto START = std::chrono::steady_clock::now();
  const bool RESULT = latch.waitFor(std::chrono::milliseconds(50));
  const auto ELAPSED = std::chrono::steady_clock::now() - START;

  EXPECT_FALSE(RESULT);
  EXPECT_GE(ELAPSED, std::chrono::milliseconds(40));
}

/** @test A timeout too long to add to the clock waits for the countdown instead of giving up at
 * once: the largest nanosecond and hour counts, and three centuries. */
TEST_F(LatchTest, WaitForWithATimeoutBeyondTheClockWaitsForTheCountdown) {
  struct Shared : CrewState {
    Latch latch{1};
    std::atomic<int> triggered{0};
    std::atomic<int> returned{0};
  };
  const auto AWAIT = [](auto timeout) {
    return [timeout](Shared& shared) {
      shared.triggered.fetch_add(shared.latch.waitFor(timeout) ? 1 : 0);
      shared.returned.fetch_add(1);
    };
  };
  Crew<Shared> crew;
  crew.start(AWAIT(std::chrono::nanoseconds::max()));
  crew.start(AWAIT(std::chrono::hours::max()));
  crew.start(AWAIT(std::chrono::hours(24 * 365 * 300)));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(crew->returned.load(), 0) << "a timed wait gave up with its timeout far off";
  crew->latch.countDown();
  ASSERT_TRUE(crew.finish());
  EXPECT_EQ(crew->triggered.load(), 3);
}

/** @test waitFor() blocks while the count is above zero and returns true as soon as it reaches
 * zero, long before its timeout: the timeout is a minute and the case's bound is seconds, so a
 * wait that only returns at its deadline fails the case. */
TEST_F(LatchTest, WaitForReturnsTrueWhenTriggeredBeforeItsTimeout) {
  struct Waiting : CrewState {
    Latch latch{1};
    std::atomic<bool> waiting{false};
    std::atomic<bool> done{false};
    std::atomic<bool> result{false};
  };
  Crew<Waiting> crew;
  crew.start([](Waiting& state) {
    state.waiting.store(true, std::memory_order_release);
    state.result.store(state.latch.waitFor(std::chrono::minutes(1)), std::memory_order_release);
    state.done.store(true, std::memory_order_release);
  });

  ASSERT_TRUE(settles([&]() { return crew->waiting.load(); }));
  EXPECT_FALSE(escapesWithin([&]() { return crew->done.load(); }))
      << "waitFor() returned with the count at one";

  crew->latch.countDown();
  ASSERT_TRUE(crew.finish()) << "waitFor() did not return when the count reached zero";
  EXPECT_TRUE(crew->result.load());
}

/* ----------------------------- arriveAndWait Tests ----------------------------- */

/** @test arriveAndWait blocks an arrival until the count reaches zero: the first of two arrivals
 * does not return while the second is missing, and returns once it has arrived. */
TEST_F(LatchTest, ArriveAndWaitBlocksUntilTheLastArrival) {
  struct Arrivals : CrewState {
    Latch latch{2};
    std::atomic<bool> arriving{false};
    std::atomic<int> returned{0};
  };
  Crew<Arrivals> crew;
  crew.start([](Arrivals& state) {
    state.arriving.store(true, std::memory_order_release);
    state.latch.arriveAndWait();
    state.returned.fetch_add(1, std::memory_order_acq_rel);
  });

  ASSERT_TRUE(settles([&]() { return crew->arriving.load(); }));
  EXPECT_FALSE(escapesWithin([&]() { return crew->returned.load() > 0; }))
      << "the first of two arrivals returned with the count still at one";

  crew.start([](Arrivals& state) {
    state.latch.arriveAndWait();
    state.returned.fetch_add(1, std::memory_order_acq_rel);
  });
  ASSERT_TRUE(crew.finish()) << crew->returned.load() << " of 2 arrivals returned";

  EXPECT_EQ(crew->latch.count(), 0U);
  EXPECT_TRUE(crew->latch.tryWait());
}

/** @test arriveAndWait(n) takes n off the count, and no more than is there: an arrival of two on
 * a latch of five leaves three and waits; an arrival of seven takes the rest and both return. */
TEST_F(LatchTest, ArriveAndWaitTakesItsWholeCountOff) {
  struct Arrivals : CrewState {
    Latch latch{5};
    std::atomic<int> returned{0};
  };
  Crew<Arrivals> crew;
  crew.start([](Arrivals& state) {
    state.latch.arriveAndWait(2);
    state.returned.fetch_add(1, std::memory_order_acq_rel);
  });
  ASSERT_TRUE(settles([&]() { return crew->latch.count() == 3U; }))
      << "an arrival of two left " << crew->latch.count() << " of five";
  EXPECT_FALSE(escapesWithin([&]() { return crew->returned.load() > 0; }))
      << "the arrival returned with the count at three";

  crew.start([](Arrivals& state) {
    state.latch.arriveAndWait(7);
    state.returned.fetch_add(1, std::memory_order_acq_rel);
  });
  ASSERT_TRUE(crew.finish()) << crew->returned.load() << " of 2 arrivals returned";
  EXPECT_EQ(crew->latch.count(), 0U);
}

/** @test arriveAndWait on a latch that is already triggered returns at once and leaves it
 * triggered. */
TEST_F(LatchTest, ArriveAndWaitOnTriggeredLatchReturns) {
  struct Triggered : CrewState {
    Latch latch{1};
  };
  Crew<Triggered> crew;
  crew->latch.countDown();
  ASSERT_EQ(crew->latch.count(), 0U);

  crew.start([](Triggered& state) { state.latch.arriveAndWait(); });
  ASSERT_TRUE(crew.finish()) << "arriveAndWait() on a triggered latch did not return";

  EXPECT_EQ(crew->latch.count(), 0U);
  EXPECT_TRUE(crew->latch.tryWait());
}

/* ----------------------------- Concurrent Tests ----------------------------- */

/** @test Count-downs from several threads at once are all counted: eight threads each take a
 * thousand off a latch of eight thousand, released together so their count-downs overlap, and
 * the count ends at exactly zero. A count-down that reads and writes the count without the lock
 * loses some and leaves the latch untriggered. */
TEST_F(LatchTest, ConcurrentCountDownsAreAllCounted) {
  constexpr int THREAD_COUNT = 8;
  constexpr int EACH = 1000;
  struct Counting : CrewState {
    Latch latch{static_cast<std::size_t>(THREAD_COUNT) * EACH};
    std::atomic<bool> go{false};
  };
  Crew<Counting> crew;
  for (int i = 0; i < THREAD_COUNT; ++i) {
    crew.start([](Counting& state) {
      while (!state.go.load(std::memory_order_acquire) &&
             !state.abandoned.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (int n = 0; n < EACH; ++n) {
        state.latch.countDown();
      }
    });
  }
  crew->go.store(true, std::memory_order_release);
  ASSERT_TRUE(crew.finish()) << "a countDown() did not return";

  EXPECT_EQ(crew->latch.count(), 0U);
  EXPECT_TRUE(crew->latch.tryWait());
}

/** @test One countDown() to zero releases every waiter: five threads in wait() stay there while
 * the count is one, and all five return after it. */
TEST_F(LatchTest, MultipleWaitersReleased) {
  constexpr int WAITER_COUNT = 5;
  struct Waiters : CrewState {
    Latch latch{1};
    std::atomic<int> entering{0};
    std::atomic<int> released{0};
  };
  Crew<Waiters> crew;
  for (int i = 0; i < WAITER_COUNT; ++i) {
    crew.start([](Waiters& state) {
      state.entering.fetch_add(1, std::memory_order_acq_rel);
      state.latch.wait();
      state.released.fetch_add(1, std::memory_order_acq_rel);
    });
  }

  ASSERT_TRUE(settles([&]() { return crew->entering.load() == WAITER_COUNT; }));
  EXPECT_FALSE(escapesWithin([&]() { return crew->released.load() > 0; }))
      << crew->released.load() << " waiter(s) returned with the count at one";

  crew->latch.countDown();
  ASSERT_TRUE(crew.finish()) << crew->released.load() << " of " << WAITER_COUNT
                             << " waiters returned";
  EXPECT_EQ(crew->released.load(), WAITER_COUNT);
}

/** @test A start latch and a done latch coordinate workers: four workers do nothing until the
 * start latch is triggered, then each works once and counts the done latch down, which a timed
 * wait then finds triggered. */
TEST_F(LatchTest, WorkerCoordination) {
  constexpr int WORKER_COUNT = 4;
  struct Coordinated : CrewState {
    Latch startLatch{1};
    Latch doneLatch{WORKER_COUNT};
    std::atomic<int> entering{0};
    std::atomic<int> workDone{0};
  };
  Crew<Coordinated> crew;
  for (int i = 0; i < WORKER_COUNT; ++i) {
    crew.start([](Coordinated& state) {
      state.entering.fetch_add(1, std::memory_order_acq_rel);
      state.startLatch.wait();
      state.workDone.fetch_add(1, std::memory_order_acq_rel);
      state.doneLatch.countDown();
    });
  }

  ASSERT_TRUE(settles([&]() { return crew->entering.load() == WORKER_COUNT; }));
  EXPECT_FALSE(escapesWithin([&]() { return crew->workDone.load() > 0; }))
      << "a worker ran before the start latch was triggered";

  crew->startLatch.countDown();
  EXPECT_TRUE(crew->doneLatch.waitFor(apex::concurrency::test::BOUND))
      << "the done latch was not triggered";
  ASSERT_TRUE(crew.finish()) << crew->workDone.load() << " of " << WORKER_COUNT
                             << " workers finished";
  EXPECT_EQ(crew->workDone.load(), WORKER_COUNT);
}

/* ----------------------------- Lifetime Tests ----------------------------- */

namespace {

/// A waiter that destroys a stack latch as soon as its wait returns, while a second thread does
/// the final countDown() through a slot: the shape of a progress poll on a completion latch.
/// Whether the final countDown() can still be touching the latch is what ThreadSanitizer decides;
/// the plain build only shows the loop completing.
template <class Wait> void destroyAfterWait(Wait wait) {
  std::atomic<Latch*> slot{nullptr};
  std::atomic<bool> quit{false};
  std::thread counter([&]() {
    while (!quit.load(std::memory_order_acquire)) {
      Latch* latch = slot.exchange(nullptr, std::memory_order_acq_rel);
      if (latch != nullptr) {
        latch->countDown();
      } else {
        std::this_thread::yield(); // Nothing to count down yet: let the waiter run.
      }
    }
  });
  for (int i = 0; i < 5000; ++i) {
    Latch latch(1);
    slot.store(&latch, std::memory_order_release);
    wait(latch);
  }
  quit.store(true, std::memory_order_release);
  counter.join();
}

/// Run destroyAfterWait() on a thread the case waits for with a bound: a wait that never returns
/// fails the case, and everything the loop touches is on that thread's own stack.
template <class Wait> bool destroyAfterWaitFinishes(Wait wait) {
  struct Nothing : CrewState {};
  Crew<Nothing> crew;
  crew.start([wait](Nothing&) { destroyAfterWait(wait); });
  return crew.finish(std::chrono::seconds(20));
}

} // namespace

/** @test A waiter polling tryWait() may destroy the latch once it reads zero: the final countDown()
 * is done with the latch by then. */
TEST(LatchLifetimeTest, WaiterDestroysAfterTryWait) {
  EXPECT_TRUE(destroyAfterWaitFinishes([](Latch& latch) {
    while (!latch.tryWait()) {
      std::this_thread::yield();
    }
  }));
}

/** @test The same with a zero-length waitFor(). */
TEST(LatchLifetimeTest, WaiterDestroysAfterWaitFor) {
  EXPECT_TRUE(destroyAfterWaitFinishes([](Latch& latch) {
    while (!latch.waitFor(std::chrono::microseconds(0))) {
      std::this_thread::yield();
    }
  }));
}

/** @test The control: wait() already takes the mutex before returning. */
TEST(LatchLifetimeTest, WaiterDestroysAfterWait) {
  EXPECT_TRUE(destroyAfterWaitFinishes([](Latch& latch) { latch.wait(); }));
}
