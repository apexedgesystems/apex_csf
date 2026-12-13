/**
 * @file Latch.cpp
 * @brief Implementation of one-shot countdown latch.
 */

#include "src/utilities/concurrency/inc/Latch.hpp"

namespace apex {
namespace concurrency {

/* ----------------------------- File Helpers ----------------------------- */

namespace {

/// Takes `n` off a latch's count, with the latch's mutex held, and wakes the waiters when it
/// reaches zero. Local to this file so that each caller holds it inline: a member function of
/// a shared library is reached by a call through the procedure linkage table.
void takeLocked(std::atomic<std::size_t>& count, std::condition_variable& cv, std::size_t n) {
  const std::size_t CURRENT = count.load(std::memory_order_relaxed);
  if (CURRENT == 0) {
    return; // Already triggered
  }
  const std::size_t LEFT = (n >= CURRENT) ? 0 : CURRENT - n;
  // Release so a worker's writes before its count-down happen-before a
  // waiter's reads after wait() returns.
  count.store(LEFT, std::memory_order_release);
  if (LEFT == 0) {
    // Notify while holding the mutex. A waiter cannot re-acquire it and return
    // -- then destroy a stack-allocated latch -- until the caller releases it,
    // so the final count-down never touches a latch the waiter has freed.
    cv.notify_all();
  }
}

} // namespace

/* ----------------------------- Latch Methods ----------------------------- */

Latch::Latch(std::size_t count) noexcept : count_(count) {}

void Latch::countDown(std::size_t n) {
  const std::lock_guard<std::mutex> LOCK(mutex_);
  takeLocked(count_, cv_, n);
}

bool Latch::tryWait() const noexcept {
  if (count_.load(std::memory_order_acquire) != 0) {
    return false;
  }
  // Zero was stored under the mutex by the final countDown(), which notifies
  // before releasing it; taking the mutex once here means a caller that
  // destroys the latch on a true result is not racing that notify.
  const std::lock_guard<std::mutex> lk(mutex_);
  return true;
}

void Latch::wait() {
  // Always take the mutex. A lock-free fast path could let a waiter observe
  // zero, return, and destroy the latch while the last countDown is still
  // notifying through cv_. Acquiring the mutex serializes the waiter's return
  // until countDown completes. wait() is a blocking, non-hot-path call.
  std::unique_lock<std::mutex> lk(mutex_);
  cv_.wait(lk, [this]() { return count_.load(std::memory_order_relaxed) == 0; });
}

void Latch::arriveAndWait(std::size_t n) {
  std::unique_lock<std::mutex> lk(mutex_);
  takeLocked(count_, cv_, n);
  // Returns at once when this arrival was the last.
  cv_.wait(lk, [this]() { return count_.load(std::memory_order_relaxed) == 0; });
}

std::size_t Latch::count() const noexcept { return count_.load(std::memory_order_relaxed); }

} // namespace concurrency
} // namespace apex
