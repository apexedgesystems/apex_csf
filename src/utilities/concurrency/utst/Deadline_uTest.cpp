/**
 * @file Deadline_uTest.cpp
 * @brief Unit tests for deadlineAfter(), the deadline of the library's timed waits.
 */

#include "src/utilities/concurrency/inc/Deadline.hpp"

#include <gtest/gtest.h>

#include <chrono>

using apex::concurrency::deadlineAfter;
using Clock = std::chrono::steady_clock;

/* ----------------------------- Deadline Tests ----------------------------- */

/** @test A timeout the clock can hold gives the instant that far from now. */
TEST(DeadlineTest, OrdinaryTimeoutIsAddedToNow) {
  const Clock::time_point BEFORE = Clock::now();
  const Clock::time_point DEADLINE = deadlineAfter(std::chrono::milliseconds(250));
  const Clock::time_point AFTER = Clock::now();
  EXPECT_GE(DEADLINE, BEFORE + std::chrono::milliseconds(250));
  EXPECT_LE(DEADLINE, AFTER + std::chrono::milliseconds(250));
}

/** @test A timeout whose sum with the clock does not fit ends at the clock's last instant: the
 * largest values of an integer and a floating-point duration, and a span of three centuries,
 * which is more than the clock's nanoseconds can count from now. */
TEST(DeadlineTest, TimeoutBeyondTheClockEndsAtItsLastInstant) {
  EXPECT_EQ(deadlineAfter(std::chrono::nanoseconds::max()), Clock::time_point::max());
  EXPECT_EQ(deadlineAfter(std::chrono::hours::max()), Clock::time_point::max());
  EXPECT_EQ(deadlineAfter(std::chrono::duration<double>::max()), Clock::time_point::max());
  EXPECT_EQ(deadlineAfter(std::chrono::hours(24 * 365 * 300)), Clock::time_point::max());
}

/** @test A long timeout the clock can still hold is not cut short: a century from now is later
 * than fifty years from now and earlier than the last instant. */
TEST(DeadlineTest, LongTimeoutThatFitsIsKept) {
  const Clock::time_point CENTURY = deadlineAfter(std::chrono::hours(24 * 365 * 100));
  EXPECT_GT(CENTURY, Clock::now() + std::chrono::hours(24 * 365 * 50));
  EXPECT_LT(CENTURY, Clock::time_point::max());
}

/** @test A timeout of zero or less is now: the wait is one look, and the most negative duration
 * does not wrap into the future. */
TEST(DeadlineTest, ZeroOrNegativeTimeoutIsNow) {
  for (const std::chrono::nanoseconds TIMEOUT :
       {std::chrono::nanoseconds(0), std::chrono::nanoseconds(-1),
        std::chrono::nanoseconds::min()}) {
    const Clock::time_point BEFORE = Clock::now();
    const Clock::time_point DEADLINE = deadlineAfter(TIMEOUT);
    EXPECT_GE(DEADLINE, BEFORE);
    EXPECT_LE(DEADLINE, Clock::now());
  }
}
