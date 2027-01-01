#ifndef APEX_UTILITIES_CONCURRENCY_SEMAPHORE_HPP
#define APEX_UTILITIES_CONCURRENCY_SEMAPHORE_HPP
/**
 * @file Semaphore.hpp
 * @brief Counting semaphore for resource limiting and synchronization.
 *
 * Design goals:
 *  - A blocked acquire looks at the count a bounded number of times, then
 *    sleeps in one futex wait; it makes no system call before the sleep.
 *  - Blocking acquire with optional timeout.
 *  - tryAcquire never parks.
 *  - Release can be called from any thread.
 *
 * Use cases:
 *  - Resource pool limiting (e.g., connection pool).
 *  - Producer-consumer throttling.
 *  - Task gating and synchronization.
 */

#include "src/utilities/concurrency/inc/Deadline.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>

namespace apex {
namespace concurrency {

/* ----------------------------- Semaphore ----------------------------- */

/**
 * @class Semaphore
 * @brief Counting semaphore for resource limiting.
 *
 * A semaphore maintains an internal count. acquire() blocks until count > 0,
 * then decrements. release() increments the count and wakes waiters.
 *
 * Atomic updates: tryAcquire() is a compare-exchange loop and release() one
 * add. Each update is one instruction on x86-64 and on AArch64 with the LSE
 * instructions (Armv8.1 and later). On AArch64 without them it is an
 * exclusive load and store repeated until the store succeeds, with no
 * per-caller bound on the repeats; a build that does not fix the instruction
 * set chooses between the two forms on the running CPU.
 *
 * @note Thread-safe: All methods are safe to call from any thread.
 * @note Count bound: the count is 32 bits wide and the caller keeps it in range. The initial
 *       count and every release() argument are at most UINT32_MAX, and no release may take the
 *       permits outstanding above UINT32_MAX, counting releases made at the same time on other
 *       threads. Reading count() and then releasing is not an atomic check against that. Nothing
 *       is checked or clamped: a value or a total above the bound wraps the count.
 */
class Semaphore {
public:
  /**
   * @brief Construct a semaphore with initial count.
   * @param initial Initial count (default 0), at most UINT32_MAX.
   * @note RT-safe: initialises two atomic words; no allocation or system call.
   */
  explicit Semaphore(std::size_t initial = 0) noexcept;

  // Non-copyable / non-movable (owns synchronization primitives).
  Semaphore(const Semaphore&) = delete;
  Semaphore& operator=(const Semaphore&) = delete;
  Semaphore(Semaphore&&) = delete;
  Semaphore& operator=(Semaphore&&) = delete;

  ~Semaphore() = default;

  /**
   * @brief Acquire the semaphore (blocking).
   *
   * Blocks until count > 0, then decrements count. Without a permit it looks
   * at the count a bounded number of times with a CPU relax hint between
   * looks, so a permit released straight away is taken without a sleep.
   *
   * @note NOT RT-safe: May block indefinitely.
   */
  void acquire();

  /**
   * @brief Try to acquire without blocking.
   * @return True if acquired, false if count was zero.
   * @note RT-DEPENDS: lock-free, with no lock or syscall. The
   *       compare-and-swap loop has no per-caller retry bound while other
   *       threads take or return permits.
   */
  [[nodiscard]] bool tryAcquire();

  /**
   * @brief Try to acquire with timeout.
   * @param timeout Maximum time to wait. One too long to add to the clock waits until the
   *        clock's last instant (Deadline.hpp).
   * @return True if acquired, false if timeout elapsed.
   * @note NOT RT-safe: May block up to timeout.
   */
  template <class Rep, class Period>
  [[nodiscard]] bool tryAcquireFor(const std::chrono::duration<Rep, Period>& timeout);

  /**
   * @brief Release the semaphore (increment count).
   * @param count Number to add (default 1), at most UINT32_MAX.
   * @pre The permits outstanding after this release, and after any release running at the same
   *      time, do not exceed UINT32_MAX.
   * @note RT-DEPENDS: one atomic add and one load, with no lock or
   *       allocation. With a thread parked in acquire() it also issues a
   *       futex wake, a system call. The add is as bounded as the target
   *       makes it (Atomic updates).
   */
  void release(std::size_t count = 1);

  /**
   * @brief Get current count (approximate, may be stale).
   * @return Current count value.
   * @note RT-safe: Atomic load.
   */
  [[nodiscard]] std::size_t count() const;

private:
  // 32-bit: the width a futex compares, so acquire() parks on the count
  // itself. The count is the caller's to bound: releases that outrun
  // acquires by 2^32 wrap it.
  std::atomic<std::uint32_t> count_;

  // Number of threads parked in acquire(). release() only issues a futex
  // wake when this is non-zero, so a release with no waiter pays just an
  // atomic add + load -- no system call. seq_cst on count_/waiters_
  // forms a Dekker handshake that keeps the wakeup from being lost.
  std::atomic<std::uint32_t> waiters_{0};
};

/* ----------------------------- Template Implementations ----------------------------- */

template <class Rep, class Period>
bool Semaphore::tryAcquireFor(const std::chrono::duration<Rep, Period>& timeout) {
  // Fast path: try atomic decrement first.
  if (tryAcquire()) {
    return true;
  }

  // Slow path: poll with bounded exponential backoff until the deadline.
  // A timed acquire polls rather than parks.
  const auto deadline = deadlineAfter(timeout);
  std::chrono::nanoseconds backoff{500};
  const std::chrono::nanoseconds maxBackoff{std::chrono::microseconds(100)};
  while (std::chrono::steady_clock::now() < deadline) {
    if (tryAcquire()) {
      return true;
    }
    std::this_thread::sleep_for(backoff);
    if (backoff < maxBackoff) {
      backoff *= 2;
    }
  }
  return tryAcquire(); // final attempt at the deadline
}

} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_SEMAPHORE_HPP
