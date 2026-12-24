#ifndef APEX_UTILITIES_COMPATIBILITY_CONCURRENCY_HPP
#define APEX_UTILITIES_COMPATIBILITY_CONCURRENCY_HPP
/**
 * @file compat_concurrency.hpp
 * @brief Concurrency compatibility shims for C++17+ with C++20 fast-paths.
 *
 * Provides:
 *  - apex::compat::atom::waitEq()        : atomic wait shim (C++20 forwarder or fallback)
 *  - apex::compat::atom::notifyOne/all() : atomic notify shims (C++20 forwarders or fallbacks)
 *  - apex::compat::atom::sleepEq()       : sleep on an int; with the futex one kernel wait,
 *                                          nothing ahead of it
 *  - apex::compat::atom::wakeAllSleepers(): the wake that pairs with sleepEq()
 *  - apex::compat::SrcLoc                : source-location shim (C++20 forwarder or FILE/LINE)
 *
 * RT-Safety Notes:
 *  - waitEq() and sleepEq() block until another thread changes the value and wakes them, with
 *    no deadline: NOT RT-safe once they have to wait. A waitEq() that finds the value already
 *    changed returns after one load
 *  - C++20 waitEq() is std::atomic::wait: libstdc++ spins, then gives the CPU away with
 *    sched_yield several times, then sleeps. A thread that must keep its CPU until it sleeps
 *    uses sleepEq()
 *  - C++17 on Linux with the futex: waitEq() reads the value again before each system call
 *  - Without the futex (not Linux, or COMPAT_DISABLE_FUTEX defined): C++17 waitEq() spins with
 *    exponential backoff and yields the CPU every 64 rounds for as long as the value stays,
 *    which has no bound; C++20 waitEq() is std::atomic::wait all the same. sleepEq() and
 *    wakeAllSleepers() are waitEq() and notifyAll() there, so a sleep with no spin and no
 *    yield ahead of it needs the futex
 *  - notifyOne(), notifyAll() and wakeAllSleepers() may each make one system call
 *    (RT-CAUTION); wakeAllSleepers() makes it under every standard, whether or not a thread
 *    sleeps
 *
 * Recommendations:
 *  - A thread with a deadline does not wait here
 *  - A thread that may block and must not give its CPU away first: on Linux with the futex,
 *    after a bounded spin of the caller's own, sleep with sleepEq() and wake with
 *    wakeAllSleepers()
 *  - COMPAT_DISABLE_FUTEX does not make a wait deterministic: it puts a spin that yields in
 *    place of the futex of the pre-C++20 path
 */

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <thread>
#include <type_traits>

#if defined(__has_include)
#if __has_include(<version>)
#include <version>
#endif
#endif

// Feature-test: atomic wait/notify (C++20)
#ifndef __cpp_lib_atomic_wait
#define __cpp_lib_atomic_wait 0
#endif

// Feature-test: source_location (C++20)
#ifndef __cpp_lib_source_location
#define __cpp_lib_source_location 0
#endif

#if __cpp_lib_source_location >= 201907L
#include <source_location>
#endif

// Linux futex: the fast-path of pre-C++20 atomic waiting, and sleepEq()
// with wakeAllSleepers() under every standard.
// Define COMPAT_DISABLE_FUTEX to build without it: a pre-C++20 wait then
// spins and yields, and sleepEq() is waitEq().
#if defined(__linux__) && !defined(COMPAT_DISABLE_FUTEX)
#define COMPAT_USE_FUTEX 1
#include <sys/syscall.h>
#include <linux/futex.h>
#include <unistd.h>
#include <errno.h>
#else
#define COMPAT_USE_FUTEX 0
#endif

#include "src/utilities/helpers/inc/Cpu.hpp"

namespace apex {
namespace compat {

/* ---------------------------------- API ----------------------------------- */
namespace atom {

/**
 * @brief Wait until atomic value differs from expected.
 * @note NOT RT-safe once it has to wait: no deadline. C++20 is the library's wait (spin,
 *       yields, then a kernel sleep); C++17 is futex system calls on Linux and elsewhere a
 *       spin that yields every 64 rounds.
 */
template <class T>
inline std::enable_if_t<std::is_integral_v<T> || std::is_enum_v<T>, void>
waitEq(std::atomic<T>& a, T expected) noexcept {
#if __cpp_lib_atomic_wait >= 201907L
  // C++20: the library's wait
  a.wait(expected);
  (void)expected;
#else
  // Fast-path: Quick exit if value already changed (avoids syscall/spinloop)
  if (a.load(std::memory_order_acquire) != expected)
    return;

#if COMPAT_USE_FUTEX
  // Linux futex path: Efficient blocking with fast-path checks
  if constexpr (sizeof(T) <= sizeof(int)) {
    for (;;) {
      // Re-check before syscall to avoid unnecessary blocking
      if (a.load(std::memory_order_acquire) != expected)
        break;
      auto* addr = reinterpret_cast<int*>(const_cast<T*>(reinterpret_cast<volatile const T*>(&a)));
      auto rc = syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, static_cast<int>(expected), nullptr,
                        nullptr, 0);
      (void)rc; // May return EAGAIN if value changed, which is fine
    }
    return;
  }
#endif

  // Portable spin with exponential backoff, for as long as the value stays
  apex::helpers::cpu::ExponentialBackoff bk;
  for (;;) {
    if (a.load(std::memory_order_acquire) != expected)
      break;
    bk.spinOnce();
    // Occasional yield to reduce CPU burn (every 64 iterations)
    static thread_local unsigned ctr = 0;
    if ((++ctr & 0x3F) == 0)
      std::this_thread::yield();
  }
#endif
}

/**
 * @brief Wake one thread waiting on this atomic.
 * @note RT-CAUTION: C++20 uses kernel notify; C++17 may use futex syscall.
 */
template <class T> inline void notifyOne(std::atomic<T>& a) noexcept {
#if __cpp_lib_atomic_wait >= 201907L
  a.notify_one();
#else
  (void)a;
#if COMPAT_USE_FUTEX
  if constexpr (sizeof(T) <= sizeof(int)) {
    auto* addr = reinterpret_cast<int*>(const_cast<T*>(reinterpret_cast<volatile const T*>(&a)));
    syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
  }
#endif
#endif
}

/**
 * @brief Wake all threads waiting on this atomic.
 * @note RT-CAUTION: C++20 uses kernel notify; C++17 may use futex syscall.
 */
template <class T> inline void notifyAll(std::atomic<T>& a) noexcept {
#if __cpp_lib_atomic_wait >= 201907L
  a.notify_all();
#else
  (void)a;
#if COMPAT_USE_FUTEX
  if constexpr (sizeof(T) <= sizeof(int)) {
    auto* addr = reinterpret_cast<int*>(const_cast<T*>(reinterpret_cast<volatile const T*>(&a)));
    syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, std::numeric_limits<int>::max(), nullptr, nullptr,
            0);
  }
#endif
#endif
}

/**
 * @brief Sleep while the atomic still holds expected: with the futex,
 *        one kernel wait with no spin and no yield ahead of it.
 * @param a Atomic to sleep on.
 * @param expected Value the caller last read.
 *
 * waitEq() under C++20 is std::atomic::wait(), and the library may spin
 * and give the CPU away (sched_yield) several times before it sleeps. A
 * caller that has already done its own bounded spin, and that holds work
 * a frame is waiting for, wants neither: a yield beside a CPU-bound
 * neighbour hands that neighbour the CPU for its whole slice.
 *
 * Returns on a wake, at once when the value already differs, on a
 * signal, or spuriously: the caller reads the value again and decides.
 * The wait has no timeout; while the value stays and no wake comes it
 * does not return.
 *
 * Pairs with wakeAllSleepers() and with nothing else. waitEq() and
 * notifyAll() keep the library's own record of who waits, so notifyAll()
 * may skip the wake for a thread asleep here. Without the futex the two
 * pairs are the same functions.
 *
 * @note NOT RT-safe: blocks with no deadline. One futex system call on
 *       Linux; without the futex it is waitEq(), which spins and may
 *       yield before it sleeps.
 */
inline void sleepEq(std::atomic<int>& a, int expected) noexcept {
#if COMPAT_USE_FUTEX
  static_assert(sizeof(std::atomic<int>) == sizeof(int) && std::atomic<int>::is_always_lock_free,
                "the futex word is the atomic's own storage");
  auto* addr = reinterpret_cast<int*>(&a);
  (void)syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, nullptr, nullptr, 0);
#else
  waitEq(a, expected);
#endif
}

/**
 * @brief Wake every thread asleep in sleepEq() on this atomic.
 * @param a Atomic the sleepers wait on.
 * @note The caller changes the value first; a sleeper woken on an
 *       unchanged value goes back to sleep.
 * @note RT-CAUTION: one futex system call on Linux, under every C++
 *       standard and whether or not a thread sleeps; a caller on a hot
 *       path keeps its own count of sleepers and calls this only when
 *       there is one.
 */
inline void wakeAllSleepers(std::atomic<int>& a) noexcept {
#if COMPAT_USE_FUTEX
  auto* addr = reinterpret_cast<int*>(&a);
  (void)syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, std::numeric_limits<int>::max(), nullptr,
                nullptr, 0);
#else
  notifyAll(a);
#endif
}

} // namespace atom

/* --------------------------------- Types ---------------------------------- */

/**
 * @brief Source location shim (C++20 std::source_location or fallback).
 * @note RT-safe (compile-time data only).
 */
struct SrcLoc {
  const char* file{};
  const char* function{};
  std::uint_least32_t line{0};
  std::uint_least32_t column{0};

  static constexpr SrcLoc current(
#if __cpp_lib_source_location >= 201907L
      const std::source_location& loc = std::source_location::current()
#endif
          ) noexcept {
#if __cpp_lib_source_location >= 201907L
    return SrcLoc{loc.file_name(), loc.function_name(),
                  static_cast<std::uint_least32_t>(loc.line()),
                  static_cast<std::uint_least32_t>(loc.column())};
#else
    return SrcLoc{};
#endif
  }
};

} // namespace compat
} // namespace apex

#endif // APEX_UTILITIES_COMPATIBILITY_CONCURRENCY_HPP