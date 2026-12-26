/**
 * @file RingBuffer_uTest.cpp
 * @brief Unit tests for concurrency::RingBuffer.
 *
 * Notes:
 *  - Tests verify single-threaded correctness, capacity limits, and edge cases.
 *  - RingBuffer is NOT thread-safe. Use SPSCQueue or LockFreeQueue for MT access.
 */

#include "src/utilities/concurrency/inc/RingBuffer.hpp"
#include "src/utilities/concurrency/utst/support/MoveTracking.hpp"

#include <gtest/gtest.h>

using apex::concurrency::RingBuffer;

/* ----------------------------- Basic Operations Tests ----------------------------- */

class RingBufferTest : public ::testing::Test {
protected:
  static constexpr std::size_t DEFAULT_CAPACITY = 16;
};

/** @test The capacity is the smallest count one less than a power of two that holds the request,
 * and three at the least: requests on both sides of each step. */
TEST_F(RingBufferTest, CapacityIsTheSmallestPowerOfTwoLessOneHoldingTheRequest) {
  EXPECT_EQ(RingBuffer<int>(0).capacity(), 3U);
  EXPECT_EQ(RingBuffer<int>(1).capacity(), 3U);
  EXPECT_EQ(RingBuffer<int>(2).capacity(), 3U);
  EXPECT_EQ(RingBuffer<int>(3).capacity(), 3U);
  EXPECT_EQ(RingBuffer<int>(4).capacity(), 7U);
  EXPECT_EQ(RingBuffer<int>(7).capacity(), 7U);
  EXPECT_EQ(RingBuffer<int>(8).capacity(), 15U);
  EXPECT_EQ(RingBuffer<int>(15).capacity(), 15U);
  EXPECT_EQ(RingBuffer<int>(16).capacity(), 31U);
  EXPECT_EQ(RingBuffer<int>(1024).capacity(), 2047U);
}

/** @test A capacity the ring cannot be built for leaves the constructor as an exception: one
 * whose slot count wraps, with the sentinel slot added, and one whose slots do not fit the
 * address space. */
TEST_F(RingBufferTest, CapacityThatCannotBeBuiltThrows) {
  constexpr std::size_t TOP = std::numeric_limits<std::size_t>::max();
  EXPECT_THROW(RingBuffer<char> buffer(TOP), std::bad_array_new_length);
  EXPECT_THROW(RingBuffer<int> buffer(std::size_t{1} << 62), std::bad_array_new_length);
}

/** @test tryPop fails on empty buffer */
TEST_F(RingBufferTest, TryPopFailsOnEmpty) {
  RingBuffer<int> buffer(DEFAULT_CAPACITY);
  int value = 0;
  EXPECT_FALSE(buffer.tryPop(value));
}

/** @test empty() returns false after push */
TEST_F(RingBufferTest, EmptyReturnsFalseAfterPush) {
  RingBuffer<int> buffer(DEFAULT_CAPACITY);
  ASSERT_TRUE(buffer.tryPush(42));
  EXPECT_FALSE(buffer.empty());
}

/** @test full() returns true when buffer is full */
TEST_F(RingBufferTest, FullReturnsTrueWhenFull) {
  RingBuffer<int> buffer(4);
  const std::size_t CAP = buffer.capacity();

  for (std::size_t i = 0; i < CAP; ++i) {
    EXPECT_FALSE(buffer.full());
    ASSERT_TRUE(buffer.tryPush(static_cast<int>(i)));
  }
  EXPECT_TRUE(buffer.full());
}

/** @test Buffer maintains FIFO order */
TEST_F(RingBufferTest, MaintainsFifoOrder) {
  RingBuffer<int> buffer(DEFAULT_CAPACITY);

  for (int i = 0; i < 10; ++i) {
    EXPECT_TRUE(buffer.tryPush(i));
  }

  for (int i = 0; i < 10; ++i) {
    int value = -1;
    EXPECT_TRUE(buffer.tryPop(value));
    EXPECT_EQ(value, i);
  }
}

/* ----------------------------- Capacity Tests ----------------------------- */

/** @test A buffer takes exactly capacity() elements and refuses the next, through the copy
 * overload and through the move overload. */
TEST_F(RingBufferTest, TakesExactlyCapacityThenRefuses) {
  RingBuffer<int> byCopy(4);
  for (std::size_t i = 0; i < byCopy.capacity(); ++i) {
    const int VALUE = static_cast<int>(i);
    EXPECT_TRUE(byCopy.tryPush(VALUE)) << "copy push " << i;
  }
  const int EXTRA = 99;
  EXPECT_FALSE(byCopy.tryPush(EXTRA)) << "a full buffer took a copy";
  EXPECT_EQ(byCopy.size(), byCopy.capacity());

  RingBuffer<int> byMove(4);
  for (std::size_t i = 0; i < byMove.capacity(); ++i) {
    EXPECT_TRUE(byMove.tryPush(static_cast<int>(i))) << "move push " << i;
  }
  EXPECT_FALSE(byMove.tryPush(99)) << "a full buffer took a move";
  EXPECT_EQ(byMove.size(), byMove.capacity());
}

/** @test Order and size() hold while the indices wrap: the buffer is filled and drained through
 * many cycles, so the write index is below the read index for part of each. */
TEST_F(RingBufferTest, WraparoundKeepsOrderAndSize) {
  RingBuffer<int> buffer(4);
  const std::size_t CAP = buffer.capacity();

  for (int cycle = 0; cycle < 100; ++cycle) {
    for (std::size_t i = 0; i < CAP; ++i) {
      EXPECT_TRUE(buffer.tryPush(cycle * 100 + static_cast<int>(i)));
      EXPECT_EQ(buffer.size(), i + 1) << "cycle " << cycle;
    }
    for (std::size_t i = 0; i < CAP; ++i) {
      int value = -1;
      EXPECT_TRUE(buffer.tryPop(value));
      EXPECT_EQ(value, cycle * 100 + static_cast<int>(i));
      EXPECT_EQ(buffer.size(), CAP - i - 1) << "cycle " << cycle;
    }
  }
}

/* ----------------------------- Peek Tests ----------------------------- */

/** @test tryPeek returns front without removing */
TEST_F(RingBufferTest, TryPeekDoesNotRemove) {
  RingBuffer<int> buffer(DEFAULT_CAPACITY);
  ASSERT_TRUE(buffer.tryPush(42));
  ASSERT_TRUE(buffer.tryPush(43));

  int value = 0;
  EXPECT_TRUE(buffer.tryPeek(value));
  EXPECT_EQ(value, 42);
  EXPECT_EQ(buffer.size(), 2U);

  // Peek again should return same value
  EXPECT_TRUE(buffer.tryPeek(value));
  EXPECT_EQ(value, 42);
}

/** @test tryPeek fails on empty buffer */
TEST_F(RingBufferTest, TryPeekFailsOnEmpty) {
  RingBuffer<int> buffer(DEFAULT_CAPACITY);
  int value = 0;
  EXPECT_FALSE(buffer.tryPeek(value));
}

/* ----------------------------- Clear Tests ----------------------------- */

/** @test clear() empties a buffer whose two indices have both moved, and leaves it whole: with
 * five pushed and two popped it is then empty to every query and to a pop, takes exactly its
 * capacity again, and gives those elements back in order. */
TEST_F(RingBufferTest, ClearAfterPushesAndPopsEmptiesTheBufferAndLeavesItWhole) {
  RingBuffer<int> buffer(7);
  int value = 0;
  for (int i = 0; i < 5; ++i) {
    ASSERT_TRUE(buffer.tryPush(100 + i));
  }
  ASSERT_TRUE(buffer.tryPop(value));
  ASSERT_TRUE(buffer.tryPop(value));

  buffer.clear();

  EXPECT_TRUE(buffer.empty());
  EXPECT_EQ(buffer.size(), 0U);
  EXPECT_FALSE(buffer.full());
  EXPECT_FALSE(buffer.tryPop(value)) << "an element from before the clear was popped";

  for (int i = 0; i < 7; ++i) {
    ASSERT_TRUE(buffer.tryPush(i)) << "push " << i << " of 7 after the clear";
  }
  EXPECT_TRUE(buffer.full());
  EXPECT_FALSE(buffer.tryPush(7));
  for (int i = 0; i < 7; ++i) {
    ASSERT_TRUE(buffer.tryPop(value));
    EXPECT_EQ(value, i);
  }
  EXPECT_TRUE(buffer.empty());
}

/* ----------------------------- Move Semantics Tests ----------------------------- */

/** @test An rvalue pushed is moved in without a copy and its source is left moved-from, an
 * lvalue pushed is copied exactly once, a pop moves the element out without a copy, and a
 * move-only element type goes through. */
TEST_F(RingBufferTest, MovesRvaluesAndCopiesLvaluesOnce) {
  apex::concurrency::test::checkQueueValueCategories<RingBuffer>();
}
