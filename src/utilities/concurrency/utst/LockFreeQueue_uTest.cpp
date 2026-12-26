/**
 * @file LockFreeQueue_uTest.cpp
 * @brief Unit tests for concurrency::LockFreeQueue.
 *
 * Notes:
 *  - Tests verify MPMC correctness, capacity limits, and edge cases.
 *  - Concurrent tests use multiple threads to stress the lock-free algorithm.
 */

#include "src/utilities/concurrency/inc/LockFreeQueue.hpp"
#include "src/utilities/concurrency/utst/support/MoveTracking.hpp"
#include "src/utilities/concurrency/utst/support/QueueAccess.hpp"
#include "src/utilities/concurrency/utst/support/Crew.hpp"
#include "src/utilities/concurrency/utst/support/SizeReader.hpp"
#include "src/utilities/concurrency/utst/support/Waiting.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using apex::concurrency::LockFreeQueue;
using apex::concurrency::LockFreeQueueTestAccess;
using apex::concurrency::test::Crew;
using apex::concurrency::test::CrewState;
using apex::concurrency::test::readSizeFromAThirdThread;
using apex::concurrency::test::settles;
using apex::concurrency::test::SizeReadings;

/* ----------------------------- Basic Operations Tests ----------------------------- */

class LockFreeQueueTest : public ::testing::Test {
protected:
  static constexpr std::size_t DEFAULT_CAPACITY = 16;
};

/** @test Queue with zero capacity rounds up to 2 (minimum power-of-two) */
TEST_F(LockFreeQueueTest, ZeroCapacityRoundsUpToTwo) {
  // Minimum capacity is 2 (power-of-two requirement for fast modulo).
  LockFreeQueue<int> queue(0);
  EXPECT_EQ(queue.capacity(), 2U);
}

/** @test A capacity the ring cannot be built for leaves the constructor as an exception: one
 * whose slot count has no power of two to round up to, and one whose cells do not fit the
 * address space. */
TEST_F(LockFreeQueueTest, CapacityThatCannotBeBuiltThrows) {
  constexpr std::size_t TOP = std::numeric_limits<std::size_t>::max();
  EXPECT_THROW(LockFreeQueue<int> queue(TOP), std::bad_array_new_length);
  EXPECT_THROW(LockFreeQueue<int> queue(TOP / 2 + 2), std::bad_array_new_length);
  EXPECT_THROW(LockFreeQueue<int> queue(std::size_t{1} << 60), std::bad_array_new_length);
}

namespace {

/// An element whose default constructor throws from the third instance on.
struct ThrowsOnThird {
  ThrowsOnThird() {
    if (++built == 3) {
      throw std::runtime_error("third element");
    }
  }
  ~ThrowsOnThird() { ++destroyed; }
  static inline int built = 0;
  static inline int destroyed = 0;
};

} // namespace

/** @test An element constructor that throws while the ring is built leaves the queue's
 * constructor as that exception, with the elements already built destroyed. */
TEST_F(LockFreeQueueTest, ThrowingElementConstructorLeavesTheConstructor) {
  ThrowsOnThird::built = 0;
  ThrowsOnThird::destroyed = 0;
  EXPECT_THROW(LockFreeQueue<ThrowsOnThird> queue(8), std::runtime_error);
  EXPECT_EQ(ThrowsOnThird::built, 3);
  EXPECT_EQ(ThrowsOnThird::destroyed, 2);
}

/** @test Non-power-of-two capacity rounds up */
TEST_F(LockFreeQueueTest, CapacityRoundsUpToPowerOfTwo) {
  // Capacity 5 rounds up to 8
  LockFreeQueue<int> q5(5);
  EXPECT_EQ(q5.capacity(), 8U);

  // Capacity 17 rounds up to 32
  LockFreeQueue<int> q17(17);
  EXPECT_EQ(q17.capacity(), 32U);

  // Power-of-two stays the same
  LockFreeQueue<int> q16(16);
  EXPECT_EQ(q16.capacity(), 16U);
}

/** @test tryPop fails on empty queue */
TEST_F(LockFreeQueueTest, TryPopFailsOnEmpty) {
  LockFreeQueue<int> queue(DEFAULT_CAPACITY);
  int value = 0;
  EXPECT_FALSE(queue.tryPop(value));
}

/** @test tryPush fails when queue is full */
TEST_F(LockFreeQueueTest, TryPushFailsWhenFull) {
  LockFreeQueue<int> queue(4);

  // Fill the queue
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(queue.tryPush(i));
  }

  // Next push should fail
  EXPECT_FALSE(queue.tryPush(99));
}

/** @test Queue maintains FIFO order */
TEST_F(LockFreeQueueTest, MaintainsFifoOrder) {
  LockFreeQueue<int> queue(DEFAULT_CAPACITY);

  for (int i = 0; i < 10; ++i) {
    EXPECT_TRUE(queue.tryPush(i));
  }

  for (int i = 0; i < 10; ++i) {
    int value = -1;
    EXPECT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, i);
  }
}

/* ----------------------------- Move Semantics Tests ----------------------------- */

/** @test An rvalue pushed is moved in without a copy and its source is left moved-from, an
 * lvalue pushed is copied exactly once, a pop moves the element out without a copy, and a
 * move-only element type goes through. */
TEST_F(LockFreeQueueTest, MovesRvaluesAndCopiesLvaluesOnce) {
  apex::concurrency::test::checkQueueValueCategories<LockFreeQueue>();
}

/* ----------------------------- Capacity Edge Cases ----------------------------- */

/** @test Queue with capacity 2 works correctly (minimum recommended) */
TEST_F(LockFreeQueueTest, CapacityTwoWorks) {
  // Note: Vyukov algorithm requires capacity >= 2 for reliable full detection.
  // Capacity 1 is a degenerate case where sequence numbering collides.
  LockFreeQueue<int> queue(2);

  EXPECT_TRUE(queue.tryPush(42));
  EXPECT_TRUE(queue.tryPush(43));
  EXPECT_FALSE(queue.tryPush(44)); // Full

  int value = 0;
  EXPECT_TRUE(queue.tryPop(value));
  EXPECT_EQ(value, 42);
  EXPECT_TRUE(queue.tryPop(value));
  EXPECT_EQ(value, 43);
  EXPECT_FALSE(queue.tryPop(value)); // Empty

  EXPECT_TRUE(queue.tryPush(45)); // Can push again
}

/** @test Queue can be refilled after draining */
TEST_F(LockFreeQueueTest, CanRefillAfterDrain) {
  LockFreeQueue<int> queue(4);

  // Fill and drain multiple times
  for (int round = 0; round < 3; ++round) {
    for (int i = 0; i < 4; ++i) {
      EXPECT_TRUE(queue.tryPush(round * 10 + i));
    }
    for (int i = 0; i < 4; ++i) {
      int value = -1;
      EXPECT_TRUE(queue.tryPop(value));
      EXPECT_EQ(value, round * 10 + i);
    }
  }
}

/* ----------------------------- Concurrent Tests ----------------------------- */

namespace {

/// What a run of producers and consumers through one small ring left behind.
struct Exchange {
  std::vector<std::vector<int>> popped; ///< Per consumer, in pop order.
  bool finished{false};                 ///< Every thread ran to its end within the bound.
};

/// PRODUCERS threads each push ITEMS values, producer p pushing p * ITEMS + i for rising i and
/// retrying while the ring is full, half of them through each tryPush() overload; CONSUMERS
/// threads record what they pop. The ring holds
/// eight, so it fills and laps thousands of times. One start gate releases the producers; the
/// consumers start once a push has been refused, so the full path is always taken.
///
/// Everything the threads touch is shared heap state. A run that does not end within the bound
/// is told to stop; threads that still do not return, because a broken queue has them looping
/// inside a push or a pop, are detached with the state they hold, and the run is reported as
/// unfinished.
Exchange exchangeThroughSmallRing(int producers, int consumers, int items,
                                  bool soleConsumer = false) {
  struct State {
    explicit State(int consumerCount) : popped(static_cast<std::size_t>(consumerCount)) {}
    LockFreeQueue<int> queue{8};
    std::vector<std::vector<int>> popped;
    std::atomic<bool> start{false};
    std::atomic<bool> ringWasFull{false};
    std::atomic<bool> stop{false};
    std::atomic<int> producersDone{0};
    std::atomic<int> threadsDone{0};
  };
  const auto state = std::make_shared<State>(consumers);

  std::vector<std::thread> threads;
  threads.reserve(static_cast<std::size_t>(producers + consumers));
  for (int p = 0; p < producers; ++p) {
    threads.emplace_back([state, p, items]() {
      while (!state->start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      // Even producers push by copy and odd ones by move, so both tryPush() overloads meet
      // contention.
      const auto PUSH = [&](int value) {
        return (p % 2 == 0) ? state->queue.tryPush(value) : state->queue.tryPush(int{value});
      };
      for (int i = 0; i < items && !state->stop.load(std::memory_order_relaxed); ++i) {
        while (!PUSH(p * items + i)) {
          state->ringWasFull.store(true, std::memory_order_release);
          if (state->stop.load(std::memory_order_relaxed)) {
            break;
          }
          std::this_thread::yield();
        }
      }
      state->producersDone.fetch_add(1, std::memory_order_release);
      state->threadsDone.fetch_add(1, std::memory_order_release);
    });
  }
  for (int c = 0; c < consumers; ++c) {
    threads.emplace_back([state, c, producers, items, soleConsumer]() {
      auto& mine = state->popped[static_cast<std::size_t>(c)];
      const std::size_t TOTAL =
          static_cast<std::size_t>(producers) * static_cast<std::size_t>(items);
      mine.reserve(TOTAL);
      while (!state->ringWasFull.load(std::memory_order_acquire) &&
             !state->stop.load(std::memory_order_relaxed)) {
        std::this_thread::yield();
      }
      int value = 0;
      const auto POP = [&]() {
        return soleConsumer ? state->queue.tryPopSoleConsumer(value) : state->queue.tryPop(value);
      };
      // A consumer never needs more than TOTAL pops; past that the queue is handing out
      // values it was never given, and the count is the verdict.
      while (!state->stop.load(std::memory_order_relaxed) && mine.size() <= TOTAL) {
        if (POP()) {
          mine.push_back(value);
        } else if (state->producersDone.load(std::memory_order_acquire) == producers) {
          // Every push is published; one more look settles whether the ring is empty.
          while (mine.size() <= TOTAL && POP()) {
            mine.push_back(value);
          }
          break;
        } else {
          std::this_thread::yield();
        }
      }
      state->threadsDone.fetch_add(1, std::memory_order_release);
    });
  }

  const auto ALL_DONE = [&]() { return state->threadsDone.load() == producers + consumers; };
  state->start.store(true, std::memory_order_release);
  Exchange result;
  result.finished = settles(ALL_DONE, std::chrono::seconds(20));
  state->stop.store(true, std::memory_order_release);
  if (!settles(ALL_DONE, std::chrono::seconds(2))) {
    for (auto& t : threads) {
      t.detach();
    }
    return result;
  }
  for (auto& t : threads) {
    t.join();
  }
  result.popped = std::move(state->popped);
  return result;
}

/// Every value in [0, producers * items) was popped exactly once, and within each consumer's
/// sequence every producer's values rise.
void expectEachValueOnceAndInProducerOrder(const Exchange& exchange, int producers, int items) {
  ASSERT_TRUE(exchange.finished) << "the producers and consumers did not finish";
  const std::size_t TOTAL = static_cast<std::size_t>(producers) * static_cast<std::size_t>(items);
  std::vector<int> timesPopped(TOTAL, 0);
  std::size_t popped = 0;
  std::size_t outOfRange = 0;
  std::size_t outOfOrder = 0;
  for (const auto& sequence : exchange.popped) {
    std::vector<int> lastFromProducer(static_cast<std::size_t>(producers), -1);
    for (const int VALUE : sequence) {
      ++popped;
      if (VALUE < 0 || static_cast<std::size_t>(VALUE) >= TOTAL) {
        ++outOfRange;
        continue;
      }
      ++timesPopped[static_cast<std::size_t>(VALUE)];
      auto& last = lastFromProducer[static_cast<std::size_t>(VALUE / items)];
      if (VALUE <= last) {
        ++outOfOrder;
      }
      last = VALUE;
    }
  }
  std::size_t missing = 0;
  std::size_t duplicated = 0;
  for (const int TIMES : timesPopped) {
    missing += TIMES == 0 ? 1U : 0U;
    duplicated += TIMES > 1 ? 1U : 0U;
  }
  EXPECT_EQ(popped, TOTAL);
  EXPECT_EQ(outOfRange, 0U) << "values that no producer pushed";
  EXPECT_EQ(missing, 0U) << "values pushed and never popped";
  EXPECT_EQ(duplicated, 0U) << "values popped more than once";
  EXPECT_EQ(outOfOrder, 0U) << "a consumer saw one producer's values out of order";
}

} // namespace

/** @test Four producers and one consumer through an eight-cell ring: every value arrives exactly
 * once and each producer's values arrive in the order it pushed them. */
TEST_F(LockFreeQueueTest, MultipleProducersSingleConsumerKeepEveryValueInOrder) {
  constexpr int PRODUCERS = 4;
  constexpr int ITEMS = 10000;
  expectEachValueOnceAndInProducerOrder(exchangeThroughSmallRing(PRODUCERS, 1, ITEMS), PRODUCERS,
                                        ITEMS);
}

/** @test The same with the one consumer using the sole-consumer pop: every value arrives exactly
 * once and each producer's values arrive in the order it pushed them. */
TEST_F(LockFreeQueueTest, MultipleProducersSoleConsumerKeepEveryValueInOrder) {
  constexpr int PRODUCERS = 4;
  constexpr int ITEMS = 10000;
  expectEachValueOnceAndInProducerOrder(exchangeThroughSmallRing(PRODUCERS, 1, ITEMS, true),
                                        PRODUCERS, ITEMS);
}

/** @test Four producers and four consumers through an eight-cell ring: every value is popped by
 * exactly one consumer, and each consumer sees each producer's values in rising order. */
TEST_F(LockFreeQueueTest, MultipleProducersMultipleConsumersPopEachValueOnce) {
  constexpr int PRODUCERS = 4;
  constexpr int ITEMS = 10000;
  expectEachValueOnceAndInProducerOrder(exchangeThroughSmallRing(PRODUCERS, 4, ITEMS), PRODUCERS,
                                        ITEMS);
}

/** @test A push fails only on a full ring and a pop only on an empty one, whatever other threads
 * are doing to the ring at that moment. Four threads, released together, push 65,536 values
 * between them into a ring that holds them all: none is refused. Four then pop until a pop
 * fails: every failure finds the ring empty, and every value has been popped. A push or a pop
 * that gives up when another thread takes the position it was after fails here. */
TEST_F(LockFreeQueueTest, ContendedPushesAndPopsFailOnlyOnAFullOrEmptyRing) {
  constexpr int THREADS = 4;
  constexpr int EACH = 16384;
  struct Contended : CrewState {
    LockFreeQueue<int> queue{static_cast<std::size_t>(THREADS) * EACH};
    std::atomic<bool> go{false};
    std::atomic<int> refused{0};
    std::atomic<int> popped{0};
    std::atomic<int> failedWithElementsLeft{0};

    void awaitRelease() const {
      while (!go.load(std::memory_order_acquire) && !abandoned.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
    }
  };
  Crew<Contended> crew;
  for (int t = 0; t < THREADS; ++t) {
    crew.start([](Contended& state) {
      state.awaitRelease();
      for (int i = 0; i < EACH; ++i) {
        if (!state.queue.tryPush(i)) {
          state.refused.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  crew->go.store(true, std::memory_order_release);
  ASSERT_TRUE(crew.finish()) << "the producers did not finish";
  EXPECT_EQ(crew->refused.load(), 0) << "a push was refused with room in the ring";
  ASSERT_EQ(crew->queue.sizeApprox(), static_cast<std::size_t>(THREADS) * EACH);

  crew->go.store(false, std::memory_order_release);
  for (int t = 0; t < THREADS; ++t) {
    crew.start([](Contended& state) {
      state.awaitRelease();
      int value = 0;
      while (state.queue.tryPop(value)) {
        state.popped.fetch_add(1, std::memory_order_relaxed);
      }
      // Nothing is pushed in this phase, so the ring only empties: a pop that found nothing
      // while elements were left gave up on one.
      if (state.queue.sizeApprox() != 0) {
        state.failedWithElementsLeft.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }
  crew->go.store(true, std::memory_order_release);
  ASSERT_TRUE(crew.finish()) << "the consumers did not finish";
  EXPECT_EQ(crew->failedWithElementsLeft.load(), 0) << "a pop failed with elements in the ring";
  EXPECT_EQ(crew->popped.load(), THREADS * EACH);
}

/** @test sizeApprox() follows pushes and pops, through a lap of the ring. */
TEST_F(LockFreeQueueTest, SizeApproxFollowsPushAndPop) {
  LockFreeQueue<int> queue(4);
  EXPECT_EQ(queue.sizeApprox(), 0U);
  int value = 0;
  for (int lap = 0; lap < 3; ++lap) {
    for (std::size_t i = 0; i < queue.capacity(); ++i) {
      ASSERT_TRUE(queue.tryPush(lap));
      EXPECT_EQ(queue.sizeApprox(), i + 1);
    }
    for (std::size_t i = 0; i < queue.capacity(); ++i) {
      ASSERT_TRUE(queue.tryPop(value));
      EXPECT_EQ(queue.sizeApprox(), queue.capacity() - i - 1);
    }
  }
}

/* ----------------------------- Held Cell Tests ----------------------------- */

namespace {

/// Where one marked element waits inside its assignment, for as long as the gate is closed.
struct Gate {
  std::atomic<bool> closed{false};
  std::atomic<bool> reached{false};            ///< A thread is waiting at the gate.
  const std::atomic<bool>* abandoned{nullptr}; ///< The case gave up: stop waiting.
};

/// An element whose assignment from a source carrying a gate waits at that gate. The queue
/// assigns the element between claiming a cell and releasing it, so a closed gate stops a thread
/// inside tryPush() or tryPop() with its cell held.
struct Gated {
  int value{0};
  Gate* gate{nullptr};

  Gated() = default;
  explicit Gated(int v, Gate* g = nullptr) noexcept : value(v), gate(g) {}
  Gated(const Gated&) = default;
  Gated(Gated&&) = default;
  Gated& operator=(const Gated& other) noexcept {
    waitAt(other.gate);
    value = other.value;
    gate = other.gate;
    return *this;
  }
  Gated& operator=(Gated&& other) noexcept { return *this = other; }

  static void waitAt(Gate* gate) noexcept {
    if (gate == nullptr || !gate->closed.load(std::memory_order_acquire)) {
      return;
    }
    gate->reached.store(true, std::memory_order_release);
    while (gate->closed.load(std::memory_order_acquire) &&
           !gate->abandoned->load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
  }
};

/// A ring of four cells, the gate, and what the held call returned.
struct HeldCell : CrewState {
  Gate gate;
  LockFreeQueue<Gated> queue{4};
  std::atomic<bool> returned{false};
  HeldCell() { gate.abandoned = &abandoned; }
};

} // namespace

/** @test While a consumer holds the oldest cell, tryPush() reports full with no element left
 * unread, and takes the element once that consumer has finished. */
TEST_F(LockFreeQueueTest, PushIsRefusedAtACellAConsumerStillHolds) {
  Crew<HeldCell> crew;
  ASSERT_TRUE(crew->queue.tryPush(Gated{0, &crew->gate}));
  for (int i = 1; i < 4; ++i) {
    ASSERT_TRUE(crew->queue.tryPush(Gated{i}));
  }

  crew->gate.closed.store(true, std::memory_order_release);
  crew.start([](HeldCell& state) {
    Gated out;
    state.returned.store(state.queue.tryPop(out), std::memory_order_release);
  });
  ASSERT_TRUE(settles([&]() { return crew->gate.reached.load(std::memory_order_acquire); }))
      << "the consumer never reached its cell";

  Gated out;
  for (int i = 1; i < 4; ++i) {
    ASSERT_TRUE(crew->queue.tryPop(out));
    EXPECT_EQ(out.value, i);
  }
  EXPECT_FALSE(crew->queue.tryPop(out)) << "an element was left unread";
  EXPECT_FALSE(crew->queue.tryPush(Gated{4})) << "the push passed a cell its consumer still holds";

  crew->gate.closed.store(false, std::memory_order_release);
  ASSERT_TRUE(crew.finish()) << "the held consumer did not return";
  EXPECT_TRUE(crew->returned.load(std::memory_order_acquire));
  EXPECT_TRUE(crew->queue.tryPush(Gated{4})) << "the released cell was still refused";
}

/** @test While a producer holds a cell, tryPop() reports empty at it with three elements
 * published behind it, and reads all four in order once that producer has finished. */
TEST_F(LockFreeQueueTest, PopFindsNothingBehindACellAProducerStillHolds) {
  Crew<HeldCell> crew;
  crew->gate.closed.store(true, std::memory_order_release);
  crew.start([](HeldCell& state) {
    state.returned.store(state.queue.tryPush(Gated{0, &state.gate}), std::memory_order_release);
  });
  ASSERT_TRUE(settles([&]() { return crew->gate.reached.load(std::memory_order_acquire); }))
      << "the producer never reached its cell";

  for (int i = 1; i < 4; ++i) {
    ASSERT_TRUE(crew->queue.tryPush(Gated{i}));
  }
  Gated out;
  EXPECT_FALSE(crew->queue.tryPop(out)) << "the pop passed a cell its producer still holds";
  EXPECT_EQ(crew->queue.sizeApprox(), 4U);

  crew->gate.closed.store(false, std::memory_order_release);
  ASSERT_TRUE(crew.finish()) << "the held producer did not return";
  EXPECT_TRUE(crew->returned.load(std::memory_order_acquire));
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(crew->queue.tryPop(out));
    EXPECT_EQ(out.value, i);
  }
}

/** @test The white-box claim that other suites stop a producer with claims nothing from a full
 * ring or a closed one, and what it stores is popped in the order it was claimed. */
TEST_F(LockFreeQueueTest, TestAccessClaimIsRefusedByAFullOrClosedRing) {
  LockFreeQueue<int> queue(2);
  ASSERT_TRUE(queue.tryPush(1));
  const LockFreeQueueTestAccess::Claim HELD = LockFreeQueueTestAccess::claim(queue);
  ASSERT_TRUE(HELD);
  EXPECT_FALSE(LockFreeQueueTestAccess::claim(queue)) << "a claim came from a full ring";

  LockFreeQueueTestAccess::store(queue, HELD, 2);
  int out = 0;
  ASSERT_TRUE(queue.tryPop(out));
  EXPECT_EQ(out, 1);
  ASSERT_TRUE(queue.tryPop(out));
  EXPECT_EQ(out, 2);

  EXPECT_TRUE(queue.close());
  EXPECT_FALSE(LockFreeQueueTestAccess::claim(queue)) << "a claim came from a closed ring";
}

/* ----------------------------- Index Wrap Tests ----------------------------- */

namespace {

/// A queue of int whose cursors start where the test puts them.
class SteppedQueue : public LockFreeQueue<int> {
public:
  SteppedQueue(std::size_t capacity, std::size_t firstIndex) noexcept
      : LockFreeQueue<int>(capacity, firstIndex) {}
};

} // namespace

/** @test A queue whose cursors and cell sequence numbers wrap keeps its order, its capacity and
 * its size: started at the top of the index range, it fills across the wrap, refuses the next
 * push, and reports each occupancy on the way down, with the producer cursor numerically below
 * the consumer cursor throughout. The operations run on a thread the case waits for with a
 * bound, because a push or pop whose sequence arithmetic is wrong retries forever. */
TEST_F(LockFreeQueueTest, CursorsWrapWithoutLosingOrderCapacityOrSize) {
  struct Wrapping : CrewState {
    SteppedQueue queue{2, std::numeric_limits<std::size_t>::max()};
  };
  Crew<Wrapping> crew;
  crew.start([](Wrapping& state) {
    auto& queue = state.queue;
    EXPECT_EQ(queue.sizeApprox(), 0U);
    int value = 0;
    EXPECT_FALSE(queue.tryPop(value));

    ASSERT_TRUE(queue.tryPush(1)); // The producer cursor wraps to zero.
    EXPECT_EQ(queue.sizeApprox(), 1U);
    ASSERT_TRUE(queue.tryPush(2));
    EXPECT_EQ(queue.sizeApprox(), 2U);
    EXPECT_FALSE(queue.tryPush(3)) << "a full queue took a push across the index wrap";

    ASSERT_TRUE(queue.tryPop(value)); // The consumer cursor wraps to zero.
    EXPECT_EQ(value, 1);
    EXPECT_EQ(queue.sizeApprox(), 1U);
    const int THREE = 3;
    ASSERT_TRUE(queue.tryPush(THREE)); // By copy: the other push body, on a wrapped cell.
    EXPECT_EQ(queue.sizeApprox(), 2U);
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 2);
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 3);
    EXPECT_EQ(queue.sizeApprox(), 0U);
    EXPECT_FALSE(queue.tryPop(value));
  });
  ASSERT_TRUE(crew.finish()) << "a push or pop across the index wrap did not return";
}

/** @test The sole-consumer pop across the index wrap: the same queue, started at the top of the
 * index range, gives its elements back in order, reports each occupancy, refuses when empty and
 * frees each cell for the next push. */
TEST_F(LockFreeQueueTest, SoleConsumerPopWrapsAndKeepsOrderAndSize) {
  struct Wrapping : CrewState {
    SteppedQueue queue{2, std::numeric_limits<std::size_t>::max()};
  };
  Crew<Wrapping> crew;
  crew.start([](Wrapping& state) {
    auto& queue = state.queue;
    int value = 0;
    EXPECT_FALSE(queue.tryPopSoleConsumer(value));
    for (int lap = 0; lap < 3; ++lap) {
      ASSERT_TRUE(queue.tryPush(10 * lap + 1));
      ASSERT_TRUE(queue.tryPush(10 * lap + 2));
      EXPECT_FALSE(queue.tryPush(99)) << "a full queue took a push";
      EXPECT_EQ(queue.sizeApprox(), 2U);
      ASSERT_TRUE(queue.tryPopSoleConsumer(value));
      EXPECT_EQ(value, 10 * lap + 1);
      EXPECT_EQ(queue.sizeApprox(), 1U);
      ASSERT_TRUE(queue.tryPopSoleConsumer(value));
      EXPECT_EQ(value, 10 * lap + 2);
      EXPECT_EQ(queue.sizeApprox(), 0U);
      EXPECT_FALSE(queue.tryPopSoleConsumer(value));
      EXPECT_EQ(value, 10 * lap + 2) << "a refused pop wrote its output";
    }
  });
  ASSERT_TRUE(crew.finish())
      << "a push or a sole-consumer pop across the index wrap did not return";
}

/** @test A queue started below the top of the index range by less than its capacity wraps in
 * the middle of its first lap: every cell is used in order and nothing is lost. */
TEST_F(LockFreeQueueTest, CursorsWrapInsideTheFirstLap) {
  struct Wrapping : CrewState {
    SteppedQueue queue{8, std::numeric_limits<std::size_t>::max() - 2};
  };
  Crew<Wrapping> crew;
  crew.start([](Wrapping& state) {
    auto& queue = state.queue;
    int value = 0;
    for (int lap = 0; lap < 3; ++lap) {
      for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(queue.tryPush(lap * 8 + i));
        EXPECT_EQ(queue.sizeApprox(), static_cast<std::size_t>(i) + 1);
      }
      EXPECT_FALSE(queue.tryPush(-1));
      for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(queue.tryPop(value));
        EXPECT_EQ(value, lap * 8 + i);
      }
      EXPECT_FALSE(queue.tryPop(value));
    }
  });
  ASSERT_TRUE(crew.finish()) << "a push or pop across the index wrap did not return";
}

/** @test A queue whose cursors cross the middle of the index range, where a signed view of an
 * index changes sign, keeps its order and capacity. The push and pop compare a cell's sequence
 * number with the cursor by their modular distance; forming that distance from two signed values
 * overflows here, which the undefined-behaviour sanitizer reports. */
TEST_F(LockFreeQueueTest, CursorsCrossTheSignBoundary) {
  struct Crossing : CrewState {
    SteppedQueue queue{4, (std::size_t{1} << 63) - 3};
  };
  Crew<Crossing> crew;
  crew.start([](Crossing& state) {
    auto& queue = state.queue;
    int value = 0;
    for (int lap = 0; lap < 3; ++lap) {
      for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(queue.tryPush(lap * 4 + i));
      }
      EXPECT_FALSE(queue.tryPush(-1));
      EXPECT_EQ(queue.sizeApprox(), 4U);
      for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(queue.tryPop(value));
        EXPECT_EQ(value, lap * 4 + i);
      }
      EXPECT_FALSE(queue.tryPop(value));
    }
  });
  ASSERT_TRUE(crew.finish()) << "a push or pop across the sign boundary did not return";
}

/** @test sizeApprox() read from a third thread never exceeds the capacity while a producer and a
 * consumer run: a read that catches the consumer ahead of the producer's older cursor reports
 * zero, not a wrapped difference. This case meets the split by chance; the arithmetic for it is
 * pinned in RingIndex_uTest.cpp. */
TEST_F(LockFreeQueueTest, SizeApproxFromAThirdThreadStaysWithinCapacity) {
  const SizeReadings SEEN = readSizeFromAThirdThread<LockFreeQueue>(2, 200000);
  ASSERT_TRUE(SEEN.sampled) << "the reader thread never sampled";
  ASSERT_TRUE(SEEN.finished) << "the exchange did not finish";
  EXPECT_LE(SEEN.largest, SEEN.capacity);
}

/* ----------------------------- Close Tests ----------------------------- */

namespace {

/// How far close() moves the producer cursor: a quarter of the index range.
constexpr std::size_t CLOSE_JUMP = std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 2);

} // namespace

/** @test close() refuses every later push, by copy and by move, and keeps what was pushed: the
 * elements come out in order, the size counts them, and only the first call reports the close. */
TEST_F(LockFreeQueueTest, CloseRefusesLaterPushesAndKeepsWhatWasPushed) {
  LockFreeQueue<int> queue(8);
  ASSERT_TRUE(queue.tryPush(1));
  ASSERT_TRUE(queue.tryPush(2));
  ASSERT_TRUE(queue.tryPush(3));
  EXPECT_FALSE(queue.closed());

  EXPECT_TRUE(queue.close());
  EXPECT_TRUE(queue.closed());
  EXPECT_FALSE(queue.close()) << "a second close reported that it closed the queue";

  const int FOUR = 4;
  EXPECT_FALSE(queue.tryPush(FOUR)) << "a closed queue took a push by copy";
  EXPECT_FALSE(queue.tryPush(5)) << "a closed queue took a push by move";
  EXPECT_FALSE(queue.tryPushOrdered(6)) << "a closed queue took an ordered push";
  EXPECT_EQ(queue.sizeApprox(), 3U);

  int out = 0;
  for (int expected = 1; expected <= 3; ++expected) {
    EXPECT_FALSE(queue.drained());
    ASSERT_TRUE(queue.tryPop(out));
    EXPECT_EQ(out, expected);
    EXPECT_EQ(queue.sizeApprox(), static_cast<std::size_t>(3 - expected));
  }
  EXPECT_TRUE(queue.drained());
  EXPECT_FALSE(queue.tryPop(out));
  EXPECT_FALSE(queue.tryPush(7)) << "a drained queue took a push";
}

/** @test The sole-consumer pop empties a closed queue: drained() turns true with the last
 * element taken, and the pop refuses from then on. */
TEST_F(LockFreeQueueTest, SoleConsumerPopDrainsAClosedQueue) {
  LockFreeQueue<int> queue(4);
  for (int i = 1; i <= 3; ++i) {
    ASSERT_TRUE(queue.tryPush(i));
  }
  ASSERT_TRUE(queue.close());
  int value = 0;
  for (int i = 1; i <= 3; ++i) {
    EXPECT_FALSE(queue.drained());
    ASSERT_TRUE(queue.tryPopSoleConsumer(value));
    EXPECT_EQ(value, i);
  }
  EXPECT_TRUE(queue.drained());
  EXPECT_FALSE(queue.tryPopSoleConsumer(value));
}

/** @test drained() is about a closed queue: an open queue is not drained, empty or not, and a
 * queue closed while empty is drained at once. */
TEST_F(LockFreeQueueTest, DrainedIsFalseUntilTheQueueIsClosed) {
  LockFreeQueue<int> open(4);
  EXPECT_FALSE(open.drained()) << "an open, empty queue reported drained";
  ASSERT_TRUE(open.tryPush(1));
  int out = 0;
  ASSERT_TRUE(open.tryPop(out));
  EXPECT_FALSE(open.drained()) << "an open queue reported drained after its last pop";

  LockFreeQueue<int> empty(4);
  EXPECT_TRUE(empty.close());
  EXPECT_TRUE(empty.drained());
}

/** @test A full ring closes like any other: no push is taken, every element comes out, and the
 * queue is drained exactly when the last one has. */
TEST_F(LockFreeQueueTest, CloseOnAFullRingKeepsEveryElement) {
  LockFreeQueue<int> queue(4);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(queue.tryPush(i));
  }
  ASSERT_FALSE(queue.tryPush(99));
  EXPECT_TRUE(queue.close());
  EXPECT_FALSE(queue.tryPush(99));
  EXPECT_EQ(queue.sizeApprox(), 4U);
  int out = -1;
  for (int i = 0; i < 4; ++i) {
    EXPECT_FALSE(queue.drained());
    ASSERT_TRUE(queue.tryPop(out));
    EXPECT_EQ(out, i);
  }
  EXPECT_TRUE(queue.drained());
}

/** @test A push that claimed its cell before the close still stores its element. While it holds
 * the cell the queue is closed, not drained, and gives nothing; once it has finished, its push
 * reports success, the element comes out and the queue is drained. */
TEST_F(LockFreeQueueTest, CloseWaitsForACellAProducerStillHolds) {
  Crew<HeldCell> crew;
  crew->gate.closed.store(true, std::memory_order_release);
  crew.start([](HeldCell& state) {
    state.returned.store(state.queue.tryPush(Gated{7, &state.gate}), std::memory_order_release);
  });
  ASSERT_TRUE(settles([&]() { return crew->gate.reached.load(std::memory_order_acquire); }))
      << "the producer never reached its cell";

  EXPECT_TRUE(crew->queue.close());
  EXPECT_TRUE(crew->queue.closed());
  EXPECT_FALSE(crew->queue.drained()) << "drained with a claimed cell not stored";
  EXPECT_FALSE(crew->queue.tryPush(Gated{8})) << "a closed queue took a push";
  Gated out;
  EXPECT_FALSE(crew->queue.tryPop(out)) << "the pop passed a cell its producer still holds";
  EXPECT_EQ(crew->queue.sizeApprox(), 1U);

  crew->gate.closed.store(false, std::memory_order_release);
  ASSERT_TRUE(crew.finish()) << "the held producer did not return";
  EXPECT_TRUE(crew->returned.load(std::memory_order_acquire))
      << "a push that claimed its cell before the close reported failure";
  EXPECT_FALSE(crew->queue.drained());
  ASSERT_TRUE(crew->queue.tryPop(out));
  EXPECT_EQ(out.value, 7);
  EXPECT_TRUE(crew->queue.drained());
}

/** @test close() works wherever the cursors are in the index range: at the top, where the
 * cursor's jump wraps; a jump below the top, where the jump lands on the top; and at the sign
 * boundary of the distance arithmetic. Each queue refuses pushes after the close, keeps its
 * elements in order and is drained after the last. The operations run on a thread the case
 * waits for with a bound, because a push whose arithmetic is wrong retries forever. */
TEST_F(LockFreeQueueTest, CloseWorksAtTheIndexWrapPoints) {
  struct Wrapping : CrewState {};
  constexpr std::size_t TOP = std::numeric_limits<std::size_t>::max();
  for (const std::size_t FIRST : {TOP, TOP - 1, TOP - CLOSE_JUMP, TOP - CLOSE_JUMP + 2, TOP / 2,
                                  TOP / 2 - 1, TOP - 2 * CLOSE_JUMP + 1}) {
    SCOPED_TRACE(FIRST);
    Crew<Wrapping> crew;
    crew.start([FIRST](Wrapping& /*state*/) {
      SteppedQueue queue(4, FIRST);
      ASSERT_TRUE(queue.tryPush(1));
      ASSERT_TRUE(queue.tryPush(2));
      ASSERT_TRUE(queue.tryPush(3));
      int out = 0;
      ASSERT_TRUE(queue.tryPop(out));
      EXPECT_EQ(out, 1);

      EXPECT_TRUE(queue.close());
      EXPECT_FALSE(queue.tryPush(4)) << "a closed queue took a push";
      EXPECT_FALSE(queue.tryPush(5)) << "a closed queue took a second push";
      EXPECT_EQ(queue.sizeApprox(), 2U);
      EXPECT_FALSE(queue.drained());
      ASSERT_TRUE(queue.tryPop(out));
      EXPECT_EQ(out, 2);
      ASSERT_TRUE(queue.tryPop(out));
      EXPECT_EQ(out, 3);
      EXPECT_TRUE(queue.drained());
      EXPECT_FALSE(queue.tryPop(out));
      EXPECT_FALSE(queue.tryPush(6));
    });
    ASSERT_TRUE(crew.finish()) << "an operation around the close did not return";
  }
}

/** @test Pushes that race a close are either refused or delivered. Four producers push rising
 * values until refused, the case closes the queue under them, and a consumer takes everything:
 * each producer's accepted values come out exactly once and in its order, none beyond the last
 * it had accepted, and no push is accepted once any has been refused. */
TEST_F(LockFreeQueueTest, PushesRacingACloseAreEitherRefusedOrDelivered) {
  constexpr int PRODUCERS = 4;
  constexpr int LATE_TRIES = 200;
  struct Racing : CrewState {
    LockFreeQueue<std::uint64_t> queue{1U << 16};
    std::atomic<int> started{0};
    std::array<std::atomic<std::uint64_t>, PRODUCERS> accepted{};
    std::atomic<int> acceptedAfterRefusal{0};
  };
  for (int round = 0; round < 20; ++round) {
    Crew<Racing> crew;
    for (int p = 0; p < PRODUCERS; ++p) {
      crew.start([p](Racing& state) {
        state.started.fetch_add(1, std::memory_order_release);
        std::uint64_t next = 0;
        while (state.queue.tryPush((static_cast<std::uint64_t>(p) << 32) | next)) {
          ++next;
          if (next == (1U << 14)) {
            break; // The ring's share of this producer: stop before the ring could fill.
          }
        }
        state.accepted[static_cast<std::size_t>(p)].store(next, std::memory_order_release);
        for (int i = 0; i < LATE_TRIES; ++i) {
          if (next < (1U << 14) &&
              state.queue.tryPush((static_cast<std::uint64_t>(p) << 32) | next)) {
            state.acceptedAfterRefusal.fetch_add(1, std::memory_order_relaxed);
          }
        }
      });
    }
    ASSERT_TRUE(
        settles([&]() { return crew->started.load(std::memory_order_acquire) == PRODUCERS; }));
    EXPECT_TRUE(crew->queue.close());
    ASSERT_TRUE(crew.finish()) << "a producer did not return after the close";

    std::array<std::uint64_t, PRODUCERS> seen{};
    std::uint64_t value = 0;
    while (crew->queue.tryPop(value)) {
      const auto PRODUCER = static_cast<std::size_t>(value >> 32);
      ASSERT_LT(PRODUCER, static_cast<std::size_t>(PRODUCERS));
      EXPECT_EQ(value & 0xFFFFFFFFU, seen[PRODUCER]) << "a value was lost, repeated or reordered";
      ++seen[PRODUCER];
    }
    EXPECT_TRUE(crew->queue.drained());
    for (std::size_t p = 0; p < static_cast<std::size_t>(PRODUCERS); ++p) {
      EXPECT_EQ(seen[p], crew->accepted[p].load(std::memory_order_acquire))
          << "producer " << p << ": delivered and accepted differ";
    }
    EXPECT_EQ(crew->acceptedAfterRefusal.load(std::memory_order_relaxed), 0)
        << "a push was accepted after the close had refused one";
  }
}

/** @test tryPushOrdered() is tryPush() with another publication: it delivers in order, refuses
 * on a full ring and leaves a refused value where it was. */
TEST_F(LockFreeQueueTest, OrderedPushDeliversAndRefusesLikeAPlainPush) {
  LockFreeQueue<std::unique_ptr<int>> queue(2);
  ASSERT_TRUE(queue.tryPushOrdered(std::make_unique<int>(1)));
  ASSERT_TRUE(queue.tryPushOrdered(std::make_unique<int>(2)));
  auto refused = std::make_unique<int>(3);
  EXPECT_FALSE(queue.tryPushOrdered(std::move(refused)));
  ASSERT_NE(refused, nullptr) << "a refused ordered push moved from its argument";
  EXPECT_EQ(*refused, 3);

  std::unique_ptr<int> out;
  ASSERT_TRUE(queue.tryPop(out));
  EXPECT_EQ(*out, 1);
  ASSERT_TRUE(queue.tryPop(out));
  EXPECT_EQ(*out, 2);
  EXPECT_FALSE(queue.tryPop(out));
}
