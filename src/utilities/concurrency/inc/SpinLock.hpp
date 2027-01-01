#ifndef APEX_UTILITIES_CONCURRENCY_SPIN_LOCK_HPP
#define APEX_UTILITIES_CONCURRENCY_SPIN_LOCK_HPP
/**
 * @file SpinLock.hpp
 * @brief Busy-wait spin lock for very short critical sections.
 *
 * Design goals:
 *  - Minimal latency for uncontended case.
 *  - No system call and no allocation on any path.
 *  - Meets BasicLockable for use with std::lock_guard.
 *
 * Trade-offs:
 *  - Burns CPU while waiting (not suitable for long waits).
 *  - Not fair and not priority-aware: a waiter can lose the lock to threads
 *    that asked after it, and spins for as long as a holder is off its CPU.
 *  - Use mutex/CV for longer critical sections.
 *
 * Use cases:
 *  - Protecting counters or small state updates.
 *  - Short RT-critical sections where CV sleep is too slow.
 */

#include <atomic>

#include "src/utilities/compatibility/inc/compat_rt_attrs.hpp"

namespace apex {
namespace concurrency {

/* ----------------------------- SpinLock ----------------------------- */

/**
 * @class SpinLock
 * @brief Test-and-test-and-set spin lock.
 *
 * One std::atomic<bool>. lock() takes it with an exchange; while it is held
 * a waiter spins on plain reads, with the processor's pause hint, and tries
 * the exchange again when the lock looks free. Nothing orders the waiters.
 *
 * Atomic updates: lock() and tryLock() take the lock with an exchange, one
 * instruction on x86-64 and on AArch64 with the LSE instructions (Armv8.1
 * and later). On AArch64 without them it is an exclusive load and store
 * repeated until the store succeeds, with no per-caller bound on the
 * repeats; a build that does not fix the instruction set chooses between
 * the two forms on the running CPU.
 *
 * @note Thread-safe: All methods are safe to call from any thread.
 * @note Meets BasicLockable requirements.
 */
class SpinLock {
public:
  /**
   * @brief Construct an unlocked spin lock.
   * @note RT-safe: No allocation.
   */
  constexpr SpinLock() noexcept = default;

  // Non-copyable / non-movable.
  SpinLock(const SpinLock&) = delete;
  SpinLock& operator=(const SpinLock&) = delete;
  SpinLock(SpinLock&&) = delete;
  SpinLock& operator=(SpinLock&&) = delete;

  ~SpinLock() = default;

  /**
   * @brief Acquire the lock (blocking spin).
   *
   * Spins until lock is acquired. Includes PAUSE hint for efficiency.
   *
   * @note RT-DEPENDS: no system call or allocation, and no bound of its own
   *       on the wait. A holder that is descheduled keeps every waiter
   *       spinning, and with two or more threads asking, a waiter can lose
   *       any number of releases to the others. The exchange is as bounded
   *       as the target makes it (Atomic updates).
   */
  void lock() noexcept APEX_NONBLOCKING;

  /**
   * @brief Try to acquire without spinning.
   * @return True if acquired, false if already locked.
   * @note RT-DEPENDS: one exchange and no loop in the source; bounded where
   *       the target bounds an atomic update (Atomic updates).
   */
  [[nodiscard]] bool tryLock() noexcept APEX_NONBLOCKING;

  /**
   * @brief Release the lock.
   * @note RT-safe: one atomic store.
   */
  void unlock() noexcept APEX_NONBLOCKING;

  /**
   * @brief Check if lock is currently held (approximate).
   * @return True if locked.
   * @note RT-safe: Single atomic load; it never touches the lock's state.
   */
  [[nodiscard]] bool isLocked() const noexcept APEX_NONBLOCKING;

private:
  std::atomic<bool> locked_{false};
};

/* ----------------------------- SpinLock Inline Methods ----------------------------- */

inline void SpinLock::lock() noexcept {
  // Acquire with an exchange; while held, spin on a plain read with the
  // PAUSE hint so the waiters do not hammer the line with writes.
  while (locked_.exchange(true, std::memory_order_acquire)) {
    while (locked_.load(std::memory_order_relaxed)) {
      // Spin-wait hint: reduces power and improves HT performance.
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
      __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
      __asm__ volatile("yield" ::: "memory");
#else
      // Fallback: just spin
#endif
    }
  }
}

inline bool SpinLock::tryLock() noexcept {
  return !locked_.exchange(true, std::memory_order_acquire);
}

inline void SpinLock::unlock() noexcept { locked_.store(false, std::memory_order_release); }

inline bool SpinLock::isLocked() const noexcept { return locked_.load(std::memory_order_relaxed); }

} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_SPIN_LOCK_HPP
