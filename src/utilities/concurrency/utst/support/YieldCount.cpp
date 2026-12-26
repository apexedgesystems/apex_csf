/**
 * @file YieldCount.cpp
 * @brief The counted sched_yield behind YieldCount.hpp.
 */

#include "src/utilities/concurrency/utst/support/YieldCount.hpp"

#include <atomic>

#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

std::atomic<std::uint64_t> yields{0};

} // namespace

namespace apex {
namespace concurrency {
namespace test {

std::uint64_t yieldCalls() noexcept { return yields.load(std::memory_order_relaxed); }

} // namespace test
} // namespace concurrency
} // namespace apex

extern "C" int sched_yield() noexcept {
  yields.fetch_add(1, std::memory_order_relaxed);
  return static_cast<int>(syscall(SYS_sched_yield));
}
