/**
 * @file Semaphore.cpp
 * @brief Implementation of counting semaphore.
 */

#include "src/utilities/concurrency/inc/Semaphore.hpp"

#include "src/utilities/compatibility/inc/compat_concurrency.hpp"
#include "src/utilities/helpers/inc/Cpu.hpp"

namespace apex {
namespace concurrency {

/* ----------------------------- File Helpers ----------------------------- */

namespace {

/// How many more times acquire() looks at the count, with a CPU relax hint
/// before each look, when it finds no permit and before it sleeps. A permit
/// released within the looks is taken with no system call on either side;
/// one that comes later costs the releaser a futex wake and the acquirer a
/// trip through the scheduler. The looks have to outlast the time a woken
/// thread takes to run again: two threads handing one permit back and forth
/// otherwise sleep in every hand-off once either has slept. The hint sets
/// how long a look is, tens of nanoseconds for x86's `pause` and about a
/// cycle for AArch64's `yield`, so the count is per architecture.
#if defined(__aarch64__)
constexpr unsigned LOOKS_BEFORE_SLEEP = 4096;
#else
constexpr unsigned LOOKS_BEFORE_SLEEP = 16;
#endif

/// Takes one permit if the count holds one: a compare-exchange loop. Local to this file so
/// that acquire() and tryAcquire() each hold it inline: a member function of a shared library
/// is reached by a call through the procedure linkage table.
bool takePermit(std::atomic<std::uint32_t>& count) noexcept {
  std::uint32_t current = count.load(std::memory_order_relaxed);
  while (current > 0) {
    if (count.compare_exchange_weak(current, current - 1, std::memory_order_acquire,
                                    std::memory_order_relaxed)) {
      return true;
    }
    // A failed exchange reloads current.
  }
  return false;
}

} // namespace

/* ----------------------------- Semaphore Methods ----------------------------- */

Semaphore::Semaphore(std::size_t initial) noexcept : count_(static_cast<std::uint32_t>(initial)) {}

void Semaphore::acquire() {
  for (;;) {
    // Fast path: decrement if a permit is available.
    if (takePermit(count_)) {
      return;
    }

    // No permit yet: look again a bounded number of times before sleeping.
    for (unsigned look = 0; look < LOOKS_BEFORE_SLEEP; ++look) {
      apex::helpers::cpu::relax();
      if (takePermit(count_)) {
        return;
      }
    }

    // Slow path: still no permit. Announce as a waiter, then re-check count_ before
    // parking. The seq_cst waiters_ store + count_ load pair with release()'s
    // seq_cst count_ add + waiters_ load (a Dekker handshake): if release()
    // observes no waiter and skips its notify, this load observes the new
    // permit and we skip parking -- so the wakeup is never lost. The kernel
    // compares the word again as it queues the thread, covering the narrow
    // window after this load. No system call precedes the sleep.
    waiters_.fetch_add(1, std::memory_order_seq_cst);
    if (count_.load(std::memory_order_seq_cst) == 0) {
      apex::compat::atom::parkIfEq(count_, std::uint32_t{0});
    }
    waiters_.fetch_sub(1, std::memory_order_relaxed);
  }
}

bool Semaphore::tryAcquire() { return takePermit(count_); }

void Semaphore::release(std::size_t count) {
  count_.fetch_add(static_cast<std::uint32_t>(count), std::memory_order_seq_cst);

  // Only touch the futex when a thread is actually parked. With no waiter
  // the call is the atomic add and a load of waiters_: no system call. The seq_cst above pairs with
  // acquire()'s waiter registration so the wake is never lost.
  if (waiters_.load(std::memory_order_seq_cst) != 0) {
    if (count == 1) {
      apex::compat::atom::unparkOne(count_);
    } else {
      apex::compat::atom::unparkAll(count_);
    }
  }
}

std::size_t Semaphore::count() const { return count_.load(std::memory_order_relaxed); }

} // namespace concurrency
} // namespace apex
