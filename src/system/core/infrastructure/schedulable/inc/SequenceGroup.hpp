#ifndef APEX_SYSTEM_CORE_SCHEDULABLE_SEQUENCEGROUP_HPP
#define APEX_SYSTEM_CORE_SCHEDULABLE_SEQUENCEGROUP_HPP
/**
 * @file SequenceGroup.hpp
 * @brief Phase-based task sequencing for intra-frame coordination.
 *
 * SequenceGroup enables strict ordering of tasks within a frame:
 *   - Tasks at the same phase run in parallel
 *   - Tasks at higher phases wait for lower phases to complete
 *   - Counter-based coordination with hybrid spin/park wait
 *
 * Under the multi-threaded scheduler the phases are an order. The tasks
 * of a group need not share a rate: on each tick the scheduler orders
 * the group's tasks it dispatches on that tick, and a task waits for
 * exactly the lower phases that run with it. A task alone in its group
 * on a tick waits for nothing, and a task the scheduler could not hand
 * to its pool takes no part in that tick's order. Any integers that sort the tasks will do;
 * numbering them 1, 2, 3 or counting tasks as the example below does
 * comes to the same order.
 *
 * Design:
 *   SequenceGroup maintains an internal registry mapping tasks to their
 *   sequencing info. When tasks are added to the scheduler, the scheduler
 *   queries this registry to populate TaskEntry with sequencing config.
 *
 * RT-Safety:
 *   - Construction and addTask() are config-time (addTask inserts into
 *     the registry map); keep both out of RT paths.
 *   - waitForPhase() is NOT RT-safe once it has to wait: it blocks
 *     with no deadline until the phase arrives or the abort flag is
 *     raised.
 *   - advancePhase() is RT-DEPENDS: its compare-and-swap loop has no
 *     per-caller retry bound, and it makes a wake call while a
 *     sequenced waiter of the process sleeps.
 *
 * Lifetime: the group owns the phase counter. Scheduler entries hold a
 * pointer to it, so the group must outlive every task registered with
 * the scheduler against it.
 *
 * Frame contract: the tasks of a group dispatched on one tick are meant
 * to complete before the group is next due. The multi-threaded scheduler
 * sets the counter to 1 when it dispatches a group and each of the
 * tick's tasks advances it once on completing, so between ticks it holds
 * one more than the number of tasks the last tick ran. While any of a
 * group's tasks is still running from an earlier tick, none of its
 * tasks is dispatched, and those due are skipped and counted. A group
 * that overruns its frame loses runs; it is not left mid-count.
 *
 * Example:
 * @code
 * SequenceGroup seq(4);  // 4 total sequenced tasks
 * seq.addTask(taskPre1, 1);  // phase 1
 * seq.addTask(taskPre2, 1);  // phase 1 (parallel with pre1)
 * seq.addTask(taskStep, 3);  // phase 3 (waits for 2 tasks at phase 1)
 * seq.addTask(taskPost, 4);  // phase 4 (waits for step)
 *
 * scheduler.addTask(taskPre1, config, &seq);
 * scheduler.addTask(taskPre2, config, &seq);
 * scheduler.addTask(taskStep, config, &seq);
 * scheduler.addTask(taskPost, config, &seq);
 * @endcode
 */

#include "src/utilities/compatibility/inc/compat_attributes.hpp"
#include "src/utilities/compatibility/inc/compat_concurrency.hpp"
#include "src/utilities/concurrency/inc/Cache.hpp"
#include "src/utilities/helpers/inc/Cpu.hpp"

#include <atomic>
#include <cstdint>
#include <unordered_map>

namespace system_core {
namespace schedulable {

// Forward declaration
class SchedulableTask;

/// Terminal counter value stored by the scheduler at shutdown. Never a
/// valid phase (phases are >= 1), and negative so no waiter's
/// `counter >= phase` check can pass on it: waiters wake on the value
/// change and exit via their abort flag.
inline constexpr int SEQ_SHUTDOWN = -1;

/* ----------------------------- SeqInfo ----------------------------- */

/**
 * @struct SeqInfo
 * @brief Sequencing info for a single task (stored in registry).
 */
struct SeqInfo {
  int phase{0};    ///< Phase this task waits for.
  int maxPhase{0}; ///< Maximum phase (for counter wrap).
};

/* ----------------------------- SequenceGroup ----------------------------- */

/**
 * @class SequenceGroup
 * @brief Manages phase-based task sequencing with internal registry.
 *
 * Each task increments the counter when done. Tasks wait for counter >= phase.
 * Phase numbers must account for task count at each phase:
 *   - 2 tasks at phase 1 -> next phase is 3 (after both increment)
 *   - 1 task at phase 3 -> next phase is 4
 */
class SequenceGroup {
public:
  /**
   * @brief Construct a sequence group.
   * @param maxPhase Maximum phase value (= total sequenced task count).
   *
   * @note Config-time: reserves the registry buckets up front.
   */
  explicit SequenceGroup(int maxPhase) : maxPhase_(maxPhase) {
    registry_.reserve(static_cast<std::size_t>(maxPhase > 0 ? maxPhase : 1));
  }

  /**
   * @brief Register a task with this sequence at a specific phase.
   * @param task Task to register.
   * @param phase Phase number (counter value to wait for).
   *
   * Phase numbers should be calculated as:
   *   1 for first task(s), then +1 for each prior task in sequence.
   *
   * @note Config-time: inserts into the registry map (may allocate a
   *       node); keep out of RT paths.
   */
  void addTask(SchedulableTask& task, int phase) { registry_[&task] = SeqInfo{phase, maxPhase_}; }

  /**
   * @brief Get sequencing info for a task.
   * @param task Task to look up.
   * @return Pointer to SeqInfo, or nullptr if task not in sequence.
   */
  [[nodiscard]] const SeqInfo* getSeqInfo(const SchedulableTask* task) const noexcept {
    auto it = registry_.find(task);
    return (it != registry_.end()) ? &it->second : nullptr;
  }

  /**
   * @brief Get the phase counter.
   * @return Pointer to the group-owned atomic counter; valid for the
   *         group's lifetime.
   */
  [[nodiscard]] std::atomic<int>* counter() noexcept { return &counter_; }

  /**
   * @brief Get the maximum phase number.
   * @return Max phase (= total task count).
   */
  [[nodiscard]] int maxPhase() const noexcept { return maxPhase_; }

  /**
   * @brief Reset the counter to initial state (phase 1).
   */
  void reset() noexcept { counter_.store(1, std::memory_order_release); }

private:
  std::atomic<int> counter_{1}; ///< Group-owned phase counter.
  int maxPhase_;
  std::unordered_map<const SchedulableTask*, SeqInfo> registry_;
};

/* ----------------------------- API ----------------------------- */

namespace detail {

/// Threads asleep in a sequenced wait, over every group of the process.
/// advancePhase() makes its wake call only while this is not zero, so a
/// chain whose waits all end inside the spin pays one load for it and
/// no system call. One count for all groups: an advance in one group
/// while a waiter of another sleeps makes a wake call that wakes no
/// one, which costs that call and nothing else.
///
/// The waiter and the advancing thread must read the same object. An
/// inline variable is one object for the process while its symbol is
/// visible to the dynamic linker; a build that hides symbols would give
/// each library a count of its own, and an advance made from one
/// library would not wake a waiter of another.
///
/// The count has a cache line to itself. Every advance reads it, and
/// what the linker puts beside it differs from one program to the next:
/// a neighbour written often would slow each of those reads.
inline apex::concurrency::cache::AlignCl<std::atomic<int>> parkedWaiters{};

/**
 * @brief The wait past the first look at the counter: spin, then park.
 * @param counter Shared atomic counter.
 * @param expectedPhase Phase to wait for.
 * @param abort Optional abort flag, as waitForPhase() describes it.
 * @return true when the phase arrived; false when aborted.
 *
 * Kept out of line. Inlined, the frame this function needs for its
 * clock read and its park would be set up on every call of
 * waitForPhase(), the calls that wait for nothing among them.
 */
[[nodiscard]] COMPAT_NOINLINE inline bool
waitForPhaseSlow(std::atomic<int>& counter, int expectedPhase,
                 const std::atomic<bool>* abort) noexcept {
  // Hybrid wait: spin first, then park. The spin has a budget in time,
  // not in rounds. A round count lasts as long as the CPU makes it: a
  // relax is about a nanosecond on one core and tens of nanoseconds on
  // another. And a waiter that spins on keeps a CPU from the very task
  // it waits for whenever the host has put both threads on one. The
  // rounds double to SPIN_ROUND_RELAXES, short enough that the budget is
  // overshot by little, and the clock is first read after the doubling,
  // so a phase that arrives within the first rounds costs no clock read.
  // SPIN_NS runs from that first read and is looked at once a round. A
  // thread preempted inside a round spins on when it returns, so the
  // budget is no deadline for leaving the spin.
  constexpr unsigned SPIN_ROUND_RELAXES = 64U;
  constexpr std::uint64_t SPIN_NS = 20'000U;
  unsigned relaxes = 1U;
  std::uint64_t spinEndNs = 0U;

  for (;;) {
    if (counter.load(std::memory_order_acquire) >= expectedPhase) {
      return true;
    }
    if (abort != nullptr && abort->load(std::memory_order_acquire)) {
      return false;
    }
    for (unsigned i = 0; i < relaxes; ++i) {
      apex::helpers::cpu::relax();
    }
    if (relaxes < SPIN_ROUND_RELAXES) {
      relaxes <<= 1U;
      continue;
    }
    const std::uint64_t NOW = apex::helpers::cpu::getMonotonicNs();
    if (spinEndNs == 0U) {
      spinEndNs = NOW + SPIN_NS;
    } else if (NOW >= spinEndNs) {
      break;
    }
  }

  // Park until ready (or aborted). The spin above was this waiter's
  // whole allowance on a CPU. With the futex (Linux, unless
  // COMPAT_DISABLE_FUTEX is defined) sleepEq() goes straight to sleep on
  // the counter. A library wait would spin again and then yield the CPU
  // several times before it slept, and a yield beside a CPU-bound process
  // gives that process the CPU for its slice while this task holds the
  // frame open. Without the futex sleepEq() is that library wait where
  // the target has one, and a spin with yields where it has not.
  //
  // No sleep has a timeout. A wake for an earlier phase, a signal or a
  // spurious return comes back round the loop and sleeps again, for as
  // long as the phase has not arrived and abort is not raised.
  //
  // The count is raised before the counter is read and advancePhase()
  // reads it after it has changed the counter, both sequentially
  // consistent: either this thread sees the new phase, or the advancing
  // thread sees a sleeper and wakes it.
  parkedWaiters.value.fetch_add(1, std::memory_order_seq_cst);
  bool arrived = false;
  for (;;) {
    const int cur = counter.load(std::memory_order_seq_cst);
    if (cur >= expectedPhase) {
      arrived = true;
      break;
    }
    if (abort != nullptr && abort->load(std::memory_order_acquire)) {
      break;
    }
    apex::compat::atom::sleepEq(counter, cur);
  }
  parkedWaiters.value.fetch_sub(1, std::memory_order_release);
  return arrived;
}

} // namespace detail

/**
 * @brief Wait until counter reaches expected phase.
 * @param counter Shared atomic counter.
 * @param expectedPhase Phase to wait for.
 * @param abort Optional abort flag; when it reads true the wait returns
 *        false instead of continuing. The scheduler passes its stopping
 *        flag so a parked waiter cannot outlive a shutdown -- after
 *        setting the flag the waker changes the counter and calls
 *        wakeWaiters(). The change is what frees a waiter that had not
 *        yet gone to sleep: it does not sleep on a value that moved.
 * @return true when the phase arrived; false when aborted.
 *
 * A phase that has already arrived costs a load and a compare, inline
 * in the caller. Otherwise the wait is hybrid: a spin on a time budget,
 * then a sleep on the counter that advancePhase() or wakeWaiters() ends,
 * and another after each wake that finds the phase not yet arrived. On
 * Linux with the futex the waiter does not yield the CPU on the way to
 * a sleep.
 *
 * @note NOT RT-safe once it has to wait: there is no deadline. It
 *       blocks for as long as the earlier phases have not completed and
 *       abort is not raised.
 */
[[nodiscard]] inline bool waitForPhase(std::atomic<int>& counter, int expectedPhase,
                                       const std::atomic<bool>* abort = nullptr) noexcept {
  if (counter.load(std::memory_order_acquire) >= expectedPhase) {
    return true;
  }
  return detail::waitForPhaseSlow(counter, expectedPhase, abort);
}

/**
 * @brief Advance counter after task completion.
 * @param counter Shared atomic counter.
 * @param maxPhase Maximum phase (for counter wrap).
 *
 * Increments counter and wakes the waiters asleep on it. Wraps to 1
 * after maxPhase. Uses CAS loop to ensure atomic increment-with-wrap.
 *
 * @note RT-DEPENDS: the CAS loop has no per-caller retry bound; one
 *       load follows it. While a sequenced waiter of the process sleeps
 *       it also makes one wake call (a futex system call on Linux).
 */
inline void advancePhase(std::atomic<int>& counter, int maxPhase) noexcept {
  // Atomic increment with wrap using CAS loop
  int cur = counter.load(std::memory_order_acquire);
  int next = 0;
  do {
    next = (cur >= maxPhase) ? 1 : (cur + 1);
  } while (!counter.compare_exchange_weak(cur, next, std::memory_order_seq_cst,
                                          std::memory_order_acquire));

  if (detail::parkedWaiters.value.load(std::memory_order_seq_cst) != 0) {
    apex::compat::atom::wakeAllSleepers(counter);
  }
}

/**
 * @brief Wake every waiter asleep on a counter, whatever the count says.
 * @param counter Shared atomic counter, already changed by the caller.
 *
 * For the paths that end a wait without an advance: the scheduler's
 * shutdown stores SEQ_SHUTDOWN and calls this, and each waiter leaves
 * by its abort flag.
 *
 * @note NOT RT-safe: one wake call (a futex system call on Linux),
 *       unconditionally.
 */
inline void wakeWaiters(std::atomic<int>& counter) noexcept {
  apex::compat::atom::wakeAllSleepers(counter);
}

} // namespace schedulable
} // namespace system_core

#endif // APEX_SYSTEM_CORE_SCHEDULABLE_SEQUENCEGROUP_HPP
