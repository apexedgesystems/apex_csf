#ifndef APEX_UTILITIES_COMPATIBILITY_CONCURRENCY_HPP
#define APEX_UTILITIES_COMPATIBILITY_CONCURRENCY_HPP
/**
 * @file compat_concurrency.hpp
 * @brief Concurrency compatibility shims for C++17+ with C++20 fast-paths.
 *
 * Provides:
 *  - apex::compat::atom::waitEq()        : atomic wait shim (C++20 forwarder or fallback)
 *  - apex::compat::atom::notifyOne/all() : atomic notify shims (C++20 forwarders or fallbacks)
 *  - apex::compat::atom::parkIfEq()      : one kernel wait on a 32-bit word, with no polling first
 *  - apex::compat::atom::unparkOne/all() : the wakes that pair with parkIfEq()
 *  - apex::compat::SrcLoc                : source-location shim (C++20 forwarder or FILE/LINE)
 *
 * RT-Safety Notes:
 *  - waitEq() at C++20 is std::atomic::wait. libstdc++ polls the value before it blocks
 *    (sixteen times in GCC 12 and 13), and outside x86 every poll is a sched_yield system
 *    call; on x86 twelve are pause instructions and four are yields. Its notify makes a
 *    system call only while a waiter is registered.
 *  - parkIfEq() blocks at once: one futex system call on Linux, none before it.
 *    unparkOne/all() are one futex system call each, waiter or not, so a caller with a hot
 *    wake path keeps its own waiter count and wakes only when it is non-zero.
 *  - waitEq() at C++17 on Linux is a futex wait for a 32-bit word. The kernel compares
 *    32 bits at the address, so narrower and wider words take the spin path below.
 *  - C++17 without a futex: spin with exponential backoff and an occasional yield. Bounded
 *    per step, and it holds a CPU for as long as the wait lasts.
 *  - Define COMPAT_DISABLE_FUTEX to keep the futex out on every platform.
 *
 * A wait and the wake meant for it come from the same pair. std::atomic's notify looks for
 * waiters that registered through std::atomic's wait and skips the wake when it finds none,
 * so it does not reach a thread blocked in parkIfEq().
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

// Linux futex: parkIfEq()/unpark*() at every standard level, waitEq()/notify*() before C++20.
// Define COMPAT_DISABLE_FUTEX to keep it out.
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

namespace detail {

/// Whether a futex can wait on std::atomic<T>: the kernel compares one 32-bit word at the
/// address it is given.
template <class T>
inline constexpr bool IS_FUTEX_WORD =
    (std::is_integral_v<T> || std::is_enum_v<T>) && sizeof(T) == sizeof(std::uint32_t) &&
    sizeof(std::atomic<T>) == sizeof(T);

#if COMPAT_USE_FUTEX
/// One futex call on the word inside `a`. A wait returns 0 when woken, and fails with EAGAIN
/// when the word differs or EINTR on a signal; every caller re-checks the word either way.
template <class T>
inline void futex(std::atomic<T>& a, int operation, std::uint32_t value) noexcept {
  (void)syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&a), operation, value, nullptr, nullptr,
                0);
}

/// The wake count that reaches every waiter: the kernel reads the count as a signed int.
inline constexpr std::uint32_t WAKE_ALL =
    static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());
#endif

} // namespace detail

/**
 * @brief Wait until atomic value differs from expected.
 * @note RT-CAUTION: C++20 uses std::atomic::wait, which polls before it blocks (see the
 *       file notes); C++17 uses a futex wait or a spin.
 */
template <class T>
inline std::enable_if_t<std::is_integral_v<T> || std::is_enum_v<T>, void>
waitEq(std::atomic<T>& a, T expected) noexcept {
#if __cpp_lib_atomic_wait >= 201907L
  a.wait(expected);
#else
#if COMPAT_USE_FUTEX
  if constexpr (detail::IS_FUTEX_WORD<T>) {
    while (a.load(std::memory_order_acquire) == expected) {
      detail::futex(a, FUTEX_WAIT_PRIVATE, static_cast<std::uint32_t>(expected));
    }
    return;
  }
#endif

  // Portable spin with exponential backoff, and a yield every 64 steps.
  apex::helpers::cpu::ExponentialBackoff bk;
  for (;;) {
    if (a.load(std::memory_order_acquire) != expected)
      break;
    bk.spinOnce();
    static thread_local unsigned ctr = 0;
    if ((++ctr & 0x3F) == 0)
      std::this_thread::yield();
  }
#endif
}

/**
 * @brief Wake one thread waiting on this atomic.
 * @note RT-CAUTION: C++20 uses std::atomic's notify; C++17 may use a futex system call.
 */
template <class T> inline void notifyOne(std::atomic<T>& a) noexcept {
#if __cpp_lib_atomic_wait >= 201907L
  a.notify_one();
#else
  (void)a;
#if COMPAT_USE_FUTEX
  if constexpr (detail::IS_FUTEX_WORD<T>) {
    detail::futex(a, FUTEX_WAKE_PRIVATE, 1U);
  }
#endif
#endif
}

/**
 * @brief Wake all threads waiting on this atomic.
 * @note RT-CAUTION: C++20 uses std::atomic's notify; C++17 may use a futex system call.
 */
template <class T> inline void notifyAll(std::atomic<T>& a) noexcept {
#if __cpp_lib_atomic_wait >= 201907L
  a.notify_all();
#else
  (void)a;
#if COMPAT_USE_FUTEX
  if constexpr (detail::IS_FUTEX_WORD<T>) {
    detail::futex(a, FUTEX_WAKE_PRIVATE, detail::WAKE_ALL);
  }
#endif
#endif
}

/**
 * @brief Block while a 32-bit word equals expected, without polling it first.
 *
 * Returns when the word differs, when unparkOne() or unparkAll() wakes the thread, and
 * early on a signal: the caller re-checks its own condition and parks again if it must.
 * @note RT-CAUTION: one futex system call on Linux and the thread sleeps in it. Without a
 *       futex this is waitEq().
 */
template <class T> inline void parkIfEq(std::atomic<T>& a, T expected) noexcept {
  static_assert(detail::IS_FUTEX_WORD<T>, "parkIfEq() waits on a 32-bit word");
#if COMPAT_USE_FUTEX
  detail::futex(a, FUTEX_WAIT_PRIVATE, static_cast<std::uint32_t>(expected));
#else
  waitEq(a, expected);
#endif
}

/**
 * @brief Wake one thread blocked in parkIfEq() on this word.
 * @note RT-CAUTION: one futex system call on Linux, whether or not a thread is parked.
 */
template <class T> inline void unparkOne(std::atomic<T>& a) noexcept {
  static_assert(detail::IS_FUTEX_WORD<T>, "unparkOne() wakes a 32-bit word");
#if COMPAT_USE_FUTEX
  detail::futex(a, FUTEX_WAKE_PRIVATE, 1U);
#else
  notifyOne(a);
#endif
}

/**
 * @brief Wake every thread blocked in parkIfEq() on this word.
 * @note RT-CAUTION: one futex system call on Linux, whether or not a thread is parked.
 */
template <class T> inline void unparkAll(std::atomic<T>& a) noexcept {
  static_assert(detail::IS_FUTEX_WORD<T>, "unparkAll() wakes a 32-bit word");
#if COMPAT_USE_FUTEX
  detail::futex(a, FUTEX_WAKE_PRIVATE, detail::WAKE_ALL);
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