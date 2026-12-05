#ifndef APEX_SIM_ELECTRONICS_COUNTED_ALLOCATION_HPP
#define APEX_SIM_ELECTRONICS_COUNTED_ALLOCATION_HPP
/**
 * @file CountedAllocation.hpp
 * @brief Test support: the global allocation functions, replaced so that a
 *        test can count the allocations made while it has the count armed.
 *
 * Include it in exactly one source file of a test binary: it defines the
 * global operator new and operator delete of that binary. A test binary
 * that counts allocations is a binary of its own for that reason.
 *
 * The thread sanitizer supplies the global allocation functions of every
 * binary it instruments, and a second definition does not link. In that
 * build the replacement is absent, allocationCountAvailable() is false and
 * a count stays zero whatever is allocated: a test asks first, and skips.
 *
 * @code
 *   if (!allocationCountAvailable()) {
 *     GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
 *   }
 *   AllocationCount count;
 *   system.solveInto(...);
 *   EXPECT_EQ(AllocationCount::stop(), 0U);
 * @endcode
 */

#include <cstddef>
#include <cstdlib>
#include <new>

// 1 where this binary replaces the global allocation functions, 0 under the
// thread sanitizer (GCC names that build with a macro, Clang with a feature).
#if !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define APEX_ALLOCATION_COUNT 0
#endif
#endif
#ifndef APEX_ALLOCATION_COUNT
#define APEX_ALLOCATION_COUNT 1
#endif
#else
#define APEX_ALLOCATION_COUNT 0
#endif

namespace sim::electronics::testing {

/// Whether this binary replaces the global allocation functions.
[[nodiscard]] constexpr bool allocationCountAvailable() noexcept {
  return APEX_ALLOCATION_COUNT != 0;
}

inline bool armed = false;
inline std::size_t allocations = 0;

/** @brief Counts the allocations made while it is in scope. */
class AllocationCount {
public:
  AllocationCount() {
    allocations = 0;
    armed = true;
  }
  ~AllocationCount() { armed = false; }
  AllocationCount(const AllocationCount&) = delete;
  AllocationCount& operator=(const AllocationCount&) = delete;

  /** @brief Stop counting and return the count. */
  static std::size_t stop() {
    armed = false;
    return allocations;
  }
};

#if APEX_ALLOCATION_COUNT

inline void* counted(std::size_t size) noexcept {
  if (armed) {
    ++allocations;
  }
  return std::malloc(size != 0 ? size : 1);
}

inline void* counted(std::size_t size, std::align_val_t alignment) noexcept {
  if (armed) {
    ++allocations;
  }
  // aligned_alloc takes a size that is a multiple of the alignment.
  const auto ALIGN = static_cast<std::size_t>(alignment);
  return std::aligned_alloc(ALIGN, (size + ALIGN - 1) / ALIGN * ALIGN);
}

inline void* orThrow(void* memory) {
  if (memory == nullptr) {
    throw std::bad_alloc();
  }
  return memory;
}

#endif // APEX_ALLOCATION_COUNT

} // namespace sim::electronics::testing

/* ----------------------------- Counted Allocation ----------------------------- */

// Every form of the global allocation functions is replaced, so that what
// one of them allocates another of them frees.

#if APEX_ALLOCATION_COUNT

void* operator new(std::size_t size) {
  return sim::electronics::testing::orThrow(sim::electronics::testing::counted(size));
}
void* operator new[](std::size_t size) {
  return sim::electronics::testing::orThrow(sim::electronics::testing::counted(size));
}
void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
  return sim::electronics::testing::counted(size);
}
void* operator new[](std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
  return sim::electronics::testing::counted(size);
}
void* operator new(std::size_t size, std::align_val_t alignment) {
  return sim::electronics::testing::orThrow(sim::electronics::testing::counted(size, alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
  return sim::electronics::testing::orThrow(sim::electronics::testing::counted(size, alignment));
}
void* operator new(std::size_t size, std::align_val_t alignment,
                   const std::nothrow_t& /*tag*/) noexcept {
  return sim::electronics::testing::counted(size, alignment);
}
void* operator new[](std::size_t size, std::align_val_t alignment,
                     const std::nothrow_t& /*tag*/) noexcept {
  return sim::electronics::testing::counted(size, alignment);
}

void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t /*size*/) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t /*size*/) noexcept { std::free(memory); }
void operator delete(void* memory, const std::nothrow_t& /*tag*/) noexcept { std::free(memory); }
void operator delete[](void* memory, const std::nothrow_t& /*tag*/) noexcept { std::free(memory); }
void operator delete(void* memory, std::align_val_t /*alignment*/) noexcept { std::free(memory); }
void operator delete[](void* memory, std::align_val_t /*alignment*/) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t /*size*/, std::align_val_t /*alignment*/) noexcept {
  std::free(memory);
}
void operator delete[](void* memory, std::size_t /*size*/,
                       std::align_val_t /*alignment*/) noexcept {
  std::free(memory);
}
void operator delete(void* memory, std::align_val_t /*alignment*/,
                     const std::nothrow_t& /*tag*/) noexcept {
  std::free(memory);
}
void operator delete[](void* memory, std::align_val_t /*alignment*/,
                       const std::nothrow_t& /*tag*/) noexcept {
  std::free(memory);
}

#endif // APEX_ALLOCATION_COUNT

#endif // APEX_SIM_ELECTRONICS_COUNTED_ALLOCATION_HPP
