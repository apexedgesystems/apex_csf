#ifndef APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_THREAD_START_FAULT_HPP
#define APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_THREAD_START_FAULT_HPP
/**
 * @file ThreadStartFault.hpp
 * @brief Test seam at the thread-launch boundary: the test binary interposes
 *        pthread_create, so a chosen creation fails with EAGAIN while the
 *        earlier ones start for real and are tallied, including whether each
 *        ran to its end. It also replaces the plain operator new, so a chosen
 *        allocation of one thread throws std::bad_alloc, and the aligned
 *        array forms, so a case can tell that every aligned block it was
 *        given came back. Nothing in the library knows about any of it.
 *
 * The interposition is a definition of pthread_create in the executable,
 * which the dynamic linker binds ahead of libc's for every shared object in
 * the process. A sanitizer runtime (ASan, TSan, RTSan) owns that symbol
 * and the allocation functions itself, so in those builds the seam is absent
 * and threadStartFaultAvailable() is false; tests skip there.
 */

#include <cstddef>

namespace apex {
namespace concurrency {
namespace test {

/// What the interposed pthread_create saw while armed.
struct ThreadStartTally {
  unsigned attempted{0}; ///< Creations attempted, the failed one included.
  unsigned started{0};   ///< Creations that succeeded.
  unsigned finished{0};  ///< Started threads whose start routine has returned.
  /// Creations made by a thread that had SIGINT, SIGTERM, SIGQUIT, SIGHUP and SIGPIPE all
  /// blocked at that moment: the new thread inherits the mask, so it never runs with one of
  /// them deliverable.
  unsigned createdBlocked{0};
};

/// Whether this binary interposes pthread_create.
[[nodiscard]] bool threadStartFaultAvailable() noexcept;

/// From now on, the callIndex-th creation (1-based) fails with EAGAIN; the
/// others go through and are tallied. Resets the tally.
void armThreadStartFailure(unsigned callIndex) noexcept;

/// From now on every creation goes through and is tallied; none fails. Resets the tally.
void tallyThreadStarts() noexcept;

/// Creations go through untallied again.
void disarmThreadStartFailure() noexcept;

/// The tally since the last arm.
[[nodiscard]] ThreadStartTally threadStartTally() noexcept;

/// From now on, the nth allocation (1-based) the calling thread makes with
/// the plain operator new throws std::bad_alloc; its others go through and
/// are counted. Resets the count. Other threads are not affected.
void armAllocationFailure(std::size_t nth) noexcept;

/// Count the calling thread's allocations without failing any. Resets the count.
void countAllocations() noexcept;

/// Allocations go through uncounted again.
/// @return The calling thread's allocations since it armed or began counting.
std::size_t disarmAllocationFailure() noexcept;

/// Blocks from the aligned array operator new that have not been released, over the whole
/// process. Zero where the seam is absent.
[[nodiscard]] long alignedArraysLive() noexcept;

} // namespace test
} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_THREAD_START_FAULT_HPP
