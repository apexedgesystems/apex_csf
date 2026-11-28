/**
 * @file SpinLock_uTest.cpp
 * @brief Unit tests for concurrency::SpinLock.
 *
 * Notes:
 *  - Tests verify lock/unlock semantics and mutual exclusion.
 *  - Concurrent tests stress the lock with multiple threads.
 */

#include "src/utilities/concurrency/inc/SpinLock.hpp"
#include "src/utilities/concurrency/utst/support/Crew.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

using apex::concurrency::SpinLock;
using apex::concurrency::test::Crew;
using apex::concurrency::test::CrewState;

/* ----------------------------- Default Construction ----------------------------- */

/* ----------------------------- Basic Operations Tests ----------------------------- */

class SpinLockTest : public ::testing::Test {};

/** @test tryLock() succeeds on unlocked lock */
TEST_F(SpinLockTest, TryLockSucceedsOnUnlocked) {
  SpinLock lock;
  EXPECT_TRUE(lock.tryLock());
  EXPECT_TRUE(lock.isLocked());
  lock.unlock();
}

/** @test tryLock() fails on a lock that is held, and succeeds again once it is given back. The
 * lock is taken with tryLock(), which cannot hold the case on a lock that will not come free. */
TEST_F(SpinLockTest, TryLockFailsOnLocked) {
  SpinLock lock;
  ASSERT_TRUE(lock.tryLock());
  EXPECT_FALSE(lock.tryLock());
  lock.unlock();
  EXPECT_TRUE(lock.tryLock());
  lock.unlock();
}

/* ----------------------------- std::lock_guard Compatibility ----------------------------- */

/** @test SpinLock works with std::lock_guard: locked inside the guard's scope, unlocked after
 * it. The guard is taken on a thread the case waits for with a bound, so a lock that cannot be
 * taken fails the case instead of holding it. */
TEST_F(SpinLockTest, WorksWithLockGuard) {
  struct Guarded : CrewState {
    SpinLock lock;
    std::atomic<bool> lockedInside{false};
  };
  Crew<Guarded> crew;
  crew.start([](Guarded& guarded) {
    const std::lock_guard<SpinLock> GUARD(guarded.lock);
    guarded.lockedInside.store(guarded.lock.isLocked(), std::memory_order_release);
  });
  ASSERT_TRUE(crew.finish()) << "lock() did not return on a lock nobody holds";
  EXPECT_TRUE(crew->lockedInside.load(std::memory_order_acquire));
  EXPECT_FALSE(crew->lock.isLocked());
}

/* ----------------------------- Concurrent Tests ----------------------------- */

/** @test SpinLock provides mutual exclusion: eight threads increment a plain counter under the
 * lock, so an increment lost to two holders shows in the total. The threads are waited for with
 * a bound: a lock that is never given back fails the case. */
TEST_F(SpinLockTest, MutualExclusion) {
  constexpr int THREAD_COUNT = 8;
  constexpr int ITERATIONS = 10000;
  struct Counted : CrewState {
    SpinLock lock;
    int counter{0};
  };
  Crew<Counted> crew;
  for (int i = 0; i < THREAD_COUNT; ++i) {
    crew.start([](Counted& counted) {
      for (int j = 0; j < ITERATIONS; ++j) {
        const std::lock_guard<SpinLock> GUARD(counted.lock);
        ++counted.counter;
      }
    });
  }
  ASSERT_TRUE(crew.finish()) << "a thread did not get the lock";
  EXPECT_EQ(crew->counter, THREAD_COUNT * ITERATIONS);
}

/** @test tryLock() admits one holder at a time: each thread that gets the lock marks itself
 * inside and must find nobody already there. */
TEST_F(SpinLockTest, TryLockAdmitsOneHolderAtATime) {
  SpinLock lock;
  std::atomic<bool> inside{false};
  std::atomic<int> successCount{0};
  std::atomic<int> twoHolders{0};
  constexpr int THREAD_COUNT = 8;
  constexpr int ATTEMPTS = 20000;

  std::vector<std::thread> threads;
  threads.reserve(THREAD_COUNT);
  for (int i = 0; i < THREAD_COUNT; ++i) {
    threads.emplace_back([&]() {
      for (int j = 0; j < ATTEMPTS; ++j) {
        if (lock.tryLock()) {
          if (inside.exchange(true, std::memory_order_acq_rel)) {
            twoHolders.fetch_add(1, std::memory_order_relaxed);
          }
          successCount.fetch_add(1, std::memory_order_relaxed);
          inside.store(false, std::memory_order_release);
          lock.unlock();
        }
      }
    });
  }

  for (auto& t : threads) {
    t.join();
  }

  EXPECT_GT(successCount.load(), 0);
  EXPECT_EQ(twoHolders.load(), 0) << "tryLock() succeeded while another thread held the lock";
}

/* ----------------------------- Observer Tests ----------------------------- */

/** @test isLocked() is a read: a thread polling it never makes tryLock() fail on a lock nobody
 * holds. */
TEST_F(SpinLockTest, IsLockedDoesNotDisturbTryLock) {
  SpinLock lock;
  std::atomic<bool> running{false};
  std::atomic<bool> stop{false};
  std::thread prober([&]() {
    running.store(true, std::memory_order_release);
    while (!stop.load(std::memory_order_acquire)) {
      (void)lock.isLocked();
    }
  });
  while (!running.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  unsigned failures = 0;
  for (int i = 0; i < 100000; ++i) {
    if (lock.tryLock()) {
      lock.unlock();
    } else {
      ++failures;
    }
  }
  stop.store(true, std::memory_order_release);
  prober.join();
  EXPECT_EQ(failures, 0U);
}
