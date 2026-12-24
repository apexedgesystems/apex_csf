/**
 * @file ThreadStartFault.cpp
 * @brief The interposed pthread_create behind ThreadStartFault.hpp.
 */

#include "src/utilities/concurrency/utst/support/ThreadStartFault.hpp"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <new>

#if defined(__linux__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||                         \
    __has_feature(realtime_sanitizer)
#define APEX_THREAD_START_FAULT 0
#endif
#endif
#ifndef APEX_THREAD_START_FAULT
#define APEX_THREAD_START_FAULT 1
#endif
#else
#define APEX_THREAD_START_FAULT 0
#endif

#if APEX_THREAD_START_FAULT
#include <csignal>
#include <dlfcn.h>
#include <pthread.h>
#endif

namespace apex {
namespace concurrency {
namespace test {
namespace detail {

/// The seam's state: which creation fails and what has been seen since arming.
struct FaultState {
  std::atomic<unsigned> failAt{0}; ///< 0: disarmed, every creation passes through.
  std::atomic<unsigned> attempted{0};
  std::atomic<unsigned> started{0};
  std::atomic<unsigned> finished{0};
  std::atomic<unsigned> createdBlocked{0};
};

FaultState& faultState() noexcept {
  static FaultState state;
  return state;
}

} // namespace detail

bool threadStartFaultAvailable() noexcept { return APEX_THREAD_START_FAULT != 0; }

void armThreadStartFailure(unsigned callIndex) noexcept {
  detail::FaultState& state = detail::faultState();
  state.attempted.store(0);
  state.started.store(0);
  state.finished.store(0);
  state.createdBlocked.store(0);
  state.failAt.store(callIndex);
}

void tallyThreadStarts() noexcept { armThreadStartFailure(std::numeric_limits<unsigned>::max()); }

void disarmThreadStartFailure() noexcept { detail::faultState().failAt.store(0); }

ThreadStartTally threadStartTally() noexcept {
  const detail::FaultState& state = detail::faultState();
  return {state.attempted.load(), state.started.load(), state.finished.load(),
          state.createdBlocked.load()};
}

namespace detail {

/// One thread's allocation seam: which of its allocations throws, and how
/// many it has made while armed or counting.
struct AllocationFault {
  std::size_t failAt{0}; ///< 0: none fails.
  std::size_t made{0};
  bool counting{false};
};

AllocationFault& allocationFault() noexcept {
  thread_local AllocationFault fault;
  return fault;
}

/// Aligned array blocks handed out and not yet released.
std::atomic<long>& alignedArrays() noexcept {
  static std::atomic<long> live{0};
  return live;
}

} // namespace detail

void armAllocationFailure(std::size_t nth) noexcept { detail::allocationFault() = {nth, 0, true}; }

void countAllocations() noexcept { detail::allocationFault() = {0, 0, true}; }

std::size_t disarmAllocationFailure() noexcept {
  const std::size_t MADE = detail::allocationFault().made;
  detail::allocationFault() = {};
  return MADE;
}

long alignedArraysLive() noexcept { return detail::alignedArrays().load(); }

} // namespace test
} // namespace concurrency
} // namespace apex

#if APEX_THREAD_START_FAULT

namespace {

/// The real start routine and its argument, run through a frame that counts
/// the routine's return.
struct StartFrame {
  void* (*routine)(void*);
  void* arg;
};

void* runCounted(void* raw) {
  const StartFrame FRAME = *static_cast<StartFrame*>(raw);
  delete static_cast<StartFrame*>(raw);
  void* const RESULT = FRAME.routine(FRAME.arg);
  apex::concurrency::test::detail::faultState().finished.fetch_add(1);
  return RESULT;
}

} // namespace

extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                              void* (*routine)(void*), void* arg) {
  using Real = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
  static const Real realCreate = reinterpret_cast<Real>(dlsym(RTLD_NEXT, "pthread_create"));

  apex::concurrency::test::detail::FaultState& state =
      apex::concurrency::test::detail::faultState();
  const unsigned FAIL_AT = state.failAt.load();
  if (FAIL_AT == 0) {
    return realCreate(thread, attr, routine, arg);
  }
  if (state.attempted.fetch_add(1) + 1 == FAIL_AT) {
    return EAGAIN;
  }
  sigset_t mask;
  if (pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0 && sigismember(&mask, SIGINT) == 1 &&
      sigismember(&mask, SIGTERM) == 1 && sigismember(&mask, SIGQUIT) == 1 &&
      sigismember(&mask, SIGHUP) == 1 && sigismember(&mask, SIGPIPE) == 1) {
    state.createdBlocked.fetch_add(1);
  }
  auto* frame = new StartFrame{routine, arg};
  const int RC = realCreate(thread, attr, &runCounted, frame);
  if (RC == 0) {
    state.started.fetch_add(1);
  } else {
    delete frame;
  }
  return RC;
}

// The plain operator new, with the calling thread's seam in front of malloc.
// The array form and the nothrow forms reach it through the library's
// defaults; of the aligned forms only the array ones below are replaced.
// It and the plain operator delete forms are out of line: with one of the pair inlined beside
// a call of the other, the compiler reads std::malloc() handed to operator delete, or operator
// new handed to std::free() (-Wmismatched-new-delete).
[[gnu::noinline]] void* operator new(std::size_t size) {
  apex::concurrency::test::detail::AllocationFault& fault =
      apex::concurrency::test::detail::allocationFault();
  if (fault.counting && ++fault.made == fault.failAt) {
    throw std::bad_alloc();
  }
  if (void* const BLOCK = std::malloc(size != 0 ? size : 1)) {
    return BLOCK;
  }
  throw std::bad_alloc();
}

[[gnu::noinline]] void operator delete(void* block) noexcept { std::free(block); }
[[gnu::noinline]] void operator delete(void* block, std::size_t /*size*/) noexcept {
  std::free(block);
}

// The aligned array forms, counted out and back in.
void* operator new[](std::size_t size, std::align_val_t alignment) {
  void* block = nullptr;
  const std::size_t ALIGNMENT = static_cast<std::size_t>(alignment) < sizeof(void*)
                                    ? sizeof(void*)
                                    : static_cast<std::size_t>(alignment);
  if (posix_memalign(&block, ALIGNMENT, size != 0 ? size : 1) != 0) {
    throw std::bad_alloc();
  }
  apex::concurrency::test::detail::alignedArrays().fetch_add(1);
  return block;
}

void operator delete[](void* block, std::align_val_t /*alignment*/) noexcept {
  if (block != nullptr) {
    apex::concurrency::test::detail::alignedArrays().fetch_sub(1);
    std::free(block);
  }
}

void operator delete[](void* block, std::size_t /*size*/, std::align_val_t alignment) noexcept {
  operator delete[](block, alignment);
}

#endif // APEX_THREAD_START_FAULT
