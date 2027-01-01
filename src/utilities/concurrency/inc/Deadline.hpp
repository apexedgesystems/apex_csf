#ifndef APEX_UTILITIES_CONCURRENCY_DEADLINE_HPP
#define APEX_UTILITIES_CONCURRENCY_DEADLINE_HPP
/**
 * @file Deadline.hpp
 * @brief The steady-clock instant a timed wait ends at.
 *
 * A timed wait adds its timeout to the clock. A timeout chosen to mean "as
 * long as it takes" (a duration's largest value, or a few centuries) does not
 * fit that sum: the addition overflows, the deadline lands in the past and
 * the wait gives up at once. The timed waits of this library take their
 * deadline from here, where such a timeout ends at the clock's last instant.
 */

#include <chrono>

namespace apex {
namespace concurrency {

/* ----------------------------- deadlineAfter ----------------------------- */

/**
 * @brief The instant `timeout` from now on the steady clock.
 * @param timeout How long the caller is prepared to wait.
 * @return Now for a timeout of zero or less; now plus the timeout when the
 *         clock can represent that instant; the clock's last instant
 *         otherwise.
 * @note RT-safe: one clock read.
 */
template <class Rep, class Period>
[[nodiscard]] std::chrono::steady_clock::time_point
deadlineAfter(const std::chrono::duration<Rep, Period>& timeout) noexcept {
  using Clock = std::chrono::steady_clock;
  using Seconds = std::chrono::duration<double>;
  const Clock::time_point NOW = Clock::now();
  if (timeout <= timeout.zero()) {
    return NOW;
  }
  // Compared in floating-point seconds, where neither side can overflow as
  // a conversion to the other's unit could. One second of margin covers the
  // rounding of that comparison.
  if (Seconds(timeout) >= Seconds(Clock::time_point::max() - NOW) - Seconds(1)) {
    return Clock::time_point::max();
  }
  return NOW + std::chrono::duration_cast<Clock::duration>(timeout);
}

} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_DEADLINE_HPP
