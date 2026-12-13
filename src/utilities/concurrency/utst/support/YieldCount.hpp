#ifndef APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_YIELD_COUNT_HPP
#define APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_YIELD_COUNT_HPP
/**
 * @file YieldCount.hpp
 * @brief Test seam at sched_yield: the test binary defines the function, which
 *        the dynamic linker binds ahead of libc's for every shared object in
 *        the process, and counts each call before making the system call. A
 *        case reads the count around a stretch in which the code under test
 *        must go to sleep without offering the CPU first. Nothing in the
 *        library knows about it.
 */

#include <cstdint>

namespace apex {
namespace concurrency {
namespace test {

/// sched_yield calls made so far by every thread of the process.
[[nodiscard]] std::uint64_t yieldCalls() noexcept;

} // namespace test
} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_YIELD_COUNT_HPP
