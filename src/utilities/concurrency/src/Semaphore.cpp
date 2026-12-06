/**
 * @file Semaphore.cpp
 * @brief Implementation of counting semaphore.
 */

#include "src/utilities/concurrency/inc/Semaphore.hpp"

namespace apex {
namespace concurrency {

/* ----------------------------- File Helpers ----------------------------- */

namespace {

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

    // Slow path: no permit. Announce as a waiter, then re-check count_ before
    // parking. The seq_cst waiters_ store + count_ load pair with release()'s
    // seq_cst count_ add + waiters_ load (a Dekker handshake): if release()
    // observes no waiter and skips its notify, this load observes the new
    // permit and we skip parking -- so the wakeup is never lost. atomic::wait
    // also re-checks the value, covering the narrow window after this load.
    waiters_.fetch_add(1, std::memory_order_seq_cst);
    if (count_.load(std::memory_order_seq_cst) == 0) {
      count_.wait(0U, std::memory_order_relaxed);
    }
    waiters_.fetch_sub(1, std::memory_order_relaxed);
  }
}

bool Semaphore::tryAcquire() { return takePermit(count_); }

void Semaphore::release(std::size_t count) {
  count_.fetch_add(static_cast<std::uint32_t>(count), std::memory_order_seq_cst);

  // Only touch the futex when a thread is actually parked. With no waiter
  // the call is the atomic add and a load of waiters_: no notify call, so no
  // system call and no waiter-pool lookup. The seq_cst above pairs with
  // acquire()'s waiter registration so the wake is never lost.
  if (waiters_.load(std::memory_order_seq_cst) != 0) {
    if (count == 1) {
      count_.notify_one();
    } else {
      count_.notify_all();
    }
  }
}

std::size_t Semaphore::count() const { return count_.load(std::memory_order_relaxed); }

} // namespace concurrency
} // namespace apex
