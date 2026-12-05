# ==============================================================================
# Module: utilities_concurrency
#
# Thread-safe concurrency primitives for real-time systems.
#
# Components:
#   ThreadPool         - Thread pool with an unbounded queue behind a mutex
#   ThreadPoolLockFree - Lock-free thread pool with bounded MPMC queue
#   PoolBase           - Workers, in-flight tally and failed-task record of both pools
#   ThreadConfig       - A thread's name, affinity, policy and priority
#   LockFreeQueue      - Bounded MPMC queue (Vyukov algorithm)
#   SPSCQueue          - Lock-free single-producer/single-consumer queue
#   RingBuffer         - Single-threaded queue (no atomics)
#   RingStorage        - Aligned slot storage the three queues share
#   RingIndex          - Slot counts and occupancy arithmetic of the three queues
#   Semaphore          - Counting semaphore with atomic fast-path
#   SpinLock           - Busy-wait lock with PAUSE hints
#   Latch              - One-shot countdown synchronization
#   Barrier            - Reusable multi-phase synchronization
#   Deadline           - A timeout as a point on the steady clock
#   AlignCl            - Cacheline-alignment helper
#
# The delegate types are the mcu subdirectory's (utilities_concurrency_mcu).
# ==============================================================================

include(apex/All)

add_subdirectory(mcu)

# The POSIX concurrency lib (threads, pools, semaphores) below never targets
# bare-metal; the mcu subset above is the freestanding core.
if (APEX_PLATFORM_BAREMETAL)
  return()
endif ()

apex_module(utilities_concurrency)

# ------------------------------------------------------------------------------
# Sources
# ------------------------------------------------------------------------------

set(CPP_SOURCES
    "${SRC_DIR}/PoolBase.cpp" "${SRC_DIR}/ThreadPool.cpp" "${SRC_DIR}/ThreadPoolLockFree.cpp"
    "${SRC_DIR}/Semaphore.cpp" "${SRC_DIR}/Latch.cpp" "${SRC_DIR}/Barrier.cpp"
)

# ------------------------------------------------------------------------------
# Library
# ------------------------------------------------------------------------------

apex_add_library(
  NAME
  ${LIB_NAME}
  TYPE
  SHARED
  INC
  "${INC_DIR}"
  SRC
  ${CPP_SOURCES}
  DEPS_PUBLIC
  utilities_concurrency_mcu
  utilities_compatibility
)

# ------------------------------------------------------------------------------
# Opt-ins (coverage, doxygen, UPX)
# ------------------------------------------------------------------------------

apex_standard_optins(${LIB_NAME})

# ------------------------------------------------------------------------------
# Subdirectories
# ------------------------------------------------------------------------------

apex_add_test_subdirs()
