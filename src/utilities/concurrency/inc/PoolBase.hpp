#ifndef APEX_UTILITIES_CONCURRENCY_POOL_BASE_HPP
#define APEX_UTILITIES_CONCURRENCY_POOL_BASE_HPP
/**
 * @file PoolBase.hpp
 * @brief What the two thread pools share: the worker threads and their
 *        start-up, the tally of tasks in flight, and the errors tasks report.
 *
 * ThreadPool and ThreadPoolLockFree differ in their queue, in how a worker is
 * woken and in how the pool stops. Everything else is here once.
 */

#include "src/utilities/concurrency/inc/Cache.hpp"
#include "src/utilities/concurrency/inc/Delegate.hpp"
#include "src/utilities/concurrency/inc/ThreadConfig.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace apex {
namespace concurrency {

/* ----------------------------- PoolStatus ----------------------------- */

/**
 * @enum PoolStatus
 * @brief Status codes for thread pool operations.
 */
enum class PoolStatus : std::uint8_t {
  SUCCESS = 0,      ///< Operation completed successfully.
  POOL_STOPPED = 2, ///< Pool is shutting down, task rejected.
  QUEUE_FULL = 3    ///< Queue is full, task rejected (lock-free pool only).
};

/* ----------------------------- TaskError ----------------------------- */

/**
 * @struct TaskError
 * @brief Captures task execution errors reported by workers.
 */
struct TaskError {
  const char* label;      ///< Non-owning pointer to task label (stable storage).
  std::uint8_t errorCode; ///< The task's non-zero return code.
};

/* ----------------------------- TaskErrors ----------------------------- */

/**
 * @struct TaskErrors
 * @brief The failures a pool recorded between two collections: the first
 *        CAPACITY with their label and code, and a count of the rest.
 *
 * The record is a fixed part of the pool, so a task that fails allocates
 * nothing and a pool whose errors nobody collects does not grow. Of a
 * failure past the first CAPACITY only the count is kept: a caller reads
 * `dropped`, and no later collection brings back that failure's label or
 * code.
 */
struct TaskErrors {
  static constexpr std::size_t CAPACITY = 16; ///< Failures kept with their label and code.

  std::array<TaskError, CAPACITY> errors{}; ///< The first `count` failures, in the order recorded.
  std::size_t count{0};                     ///< Entries of `errors` that hold a failure.
  std::size_t dropped{0};                   ///< Failures after those: counted, not kept.
};

/* ----------------------------- PoolConfig ----------------------------- */

/// What every worker of a pool applies to itself once, at start-up: a thread's
/// configuration, so that no task pays for those system calls.
using PoolConfig = ThreadConfig;

/* ----------------------------- WorkerTally ----------------------------- */

/**
 * @struct WorkerTally
 * @brief One worker's counts of the tasks it started and finished.
 *
 * Only the owning worker writes its tally, so a task costs two plain stores
 * to a line that stays in that worker's cache, where one counter for the
 * whole pool would cost every task two locked updates of a line all workers
 * share. The counts wrap; only their difference is used.
 */
struct alignas(cache::CACHE_LINE_SIZE) WorkerTally {
  std::atomic<std::size_t> started{0};
  std::atomic<std::size_t> finished{0};
};

/**
 * @brief True when a task is in flight on any of `count` workers.
 *
 * Reads every finished count, then every started count. A worker's started
 * count read in the second sweep is never behind its finished count read in
 * the first, so the sums differ whenever the caller has read a start whose
 * finish it did not read. A task that runs from before the first read to
 * after the last is therefore reported once its start is visible to the
 * caller, however tasks hand over between workers during the call. A task
 * that starts or finishes during the call may be reported either way. The
 * sums are compared in std::size_t's modular arithmetic, so a difference is
 * seen while the starts the caller has read without their finishes number
 * fewer than 2^(bits of std::size_t), 2^64 where it has 64 bits. Tasks
 * already in flight when the call began count toward that number.
 *
 * The tally type is a parameter so the order of the sweeps can be exercised
 * without threads.
 * @note RT-safe: Two atomic loads per worker.
 */
template <class Tally>
[[nodiscard]] bool anyTaskInFlight(const Tally* workers, std::size_t count) noexcept {
  std::size_t finished = 0;
  for (std::size_t i = 0; i < count; ++i) {
    finished += workers[i].finished.load(std::memory_order_acquire);
  }
  std::size_t started = 0;
  for (std::size_t i = 0; i < count; ++i) {
    started += workers[i].started.load(std::memory_order_acquire);
  }
  return started != finished;
}

/* ----------------------------- PoolBase ----------------------------- */

/**
 * @class PoolBase
 * @brief Workers, in-flight tally and task errors of a thread pool.
 *
 * A pool derives from this, starts its workers on its own loop with
 * spawnWorkers(), runs each task it takes off its queue with runTask(), and
 * joins the workers from its shutdown(). A task reports failure through its
 * return code: its type is a noexcept function pointer, so no exception
 * reaches the pool from a task.
 */
class PoolBase {
public:
  using TaskFn = DelegateU8; ///< Zero-allocation callable: uint8_t(void*).

  // Non-copyable / non-movable (owns threads and synchronization primitives).
  PoolBase(const PoolBase&) = delete;
  PoolBase& operator=(const PoolBase&) = delete;
  PoolBase(PoolBase&&) = delete;
  PoolBase& operator=(PoolBase&&) = delete;

  /**
   * @brief Check if the pool has its workers.
   * @return True from a construction that started every worker until
   *         shutdown() has joined them.
   * @note RT-safe: one atomic load. Safe beside shutdown() on another thread.
   */
  [[nodiscard]] bool isValid() const noexcept { return workerCount() != 0; }

  /**
   * @brief Get the number of worker threads.
   * @return The constructor's count while the pool is valid; 0 when
   *         construction failed and once shutdown() has joined the workers.
   * @note RT-safe: one atomic load. Safe beside shutdown() on another thread.
   */
  [[nodiscard]] std::size_t workerCount() const noexcept {
    return running_.load(std::memory_order_acquire);
  }

  /**
   * @brief Check if any worker is currently executing a task.
   * @return True if at least one task is in-flight, as anyTaskInFlight()
   *         defines it. A task queued and not yet taken by a worker is not
   *         in flight.
   * @note RT-safe: Two atomic loads per worker, no lock. Safe beside
   *       shutdown(): the tallies live as long as the pool.
   */
  [[nodiscard]] bool threadsRunning() const noexcept {
    return anyTaskInFlight(tallies_.data(), tallies_.size());
  }

  /**
   * @brief Workers for which a requested setting (name, affinity, policy
   *        with priority) did not apply at start-up.
   * @return The count, 0 when every worker runs as configured. Final once
   *         the constructor returns: it waits for every worker to have
   *         applied its configuration.
   * @note RT-safe: Single atomic load. The settings are applied one by one
   *       and a failure leaves the others as they are, so a counted worker
   *       may run with part of its configuration; which setting failed is
   *       not recorded. A requested policy needs CAP_SYS_NICE and an
   *       affinity needs CPUs the process may use.
   */
  [[nodiscard]] std::size_t workerConfigFailures() const noexcept {
    return configFailures_.load(std::memory_order_acquire);
  }

  /**
   * @brief Check if any errors have been captured (lock-free).
   * @return True if there are pending errors to collect.
   * @note RT-safe: Single atomic load, no mutex.
   */
  [[nodiscard]] bool hasErrors() const noexcept {
    return hasErrors_.value.load(std::memory_order_acquire);
  }

  /**
   * @brief Take the task failures recorded since the last collection.
   * @return The record, which the pool starts again empty.
   * @note NOT RT-safe: takes the error mutex, which a worker holds while it
   *       records a failure. Allocates nothing.
   */
  [[nodiscard]] TaskErrors collectErrors();

protected:
  /// @param numThreads Workers spawnWorkers() will start; each gets a tally.
  explicit PoolBase(std::size_t numThreads) : tallies_(numThreads) {}
  ~PoolBase() = default;

  /// A worker's body: called once on each worker thread with the pool it
  /// belongs to and the tally that worker passes to runTask().
  using WorkerEntry = void (*)(PoolBase& pool, WorkerTally& tally);

  /**
   * @brief Start the workers, as many as the constructor was given.
   * @param config Settings each worker applies to itself before its loop.
   * @param namePrefix Worker i is named `<namePrefix><i>` (15 characters at most on Linux).
   * @param entry The worker's body, called with this pool and the worker's tally.
   * @return True when every worker started and there is at least one. False
   *         when the pool was given no workers, or when a thread could not
   *         start (the process or thread limit, or a failed allocation; no
   *         exception leaves the call once a worker runs): the workers that
   *         did start are running `entry`, and the caller stops them and
   *         calls joinWorkers(), which leaves the pool invalid.
   *
   * Returns only once every started worker has applied its configuration, so
   * workerConfigFailures() is final for the owner's start-up log. The workers
   * inherit the blocked process signals; the calling thread's mask is as it
   * was when this returns.
   * @note NOT RT-safe: Spawns threads, allocates worker storage.
   */
  [[nodiscard]] bool spawnWorkers(const PoolConfig& config, const char* namePrefix,
                                  WorkerEntry entry);

  /**
   * @brief Join every worker and forget them. The pool is not valid afterwards.
   * @note NOT RT-safe: Joins threads. The caller has already told its workers to stop.
   */
  void joinWorkers() noexcept;

  /**
   * @brief Run one task on the calling worker: count it in flight, call it,
   *        record a non-zero return code as a TaskError. An empty
   *        delegate returns zero from its call, so it runs as a task that
   *        succeeds.
   * @param tally The calling worker's own tally.
   * @note RT-safe when the task is and returns zero: two loads and two
   *       stores around the call. Recording a failure takes the error mutex.
   */
  void runTask(WorkerTally& tally, const char* label, TaskFn task) {
    tally.started.store(tally.started.load(std::memory_order_relaxed) + 1,
                        std::memory_order_release);
    const std::uint8_t RC = task();
    if (RC != 0) {
      recordFailure(label, RC);
    }
    tally.finished.store(tally.finished.load(std::memory_order_relaxed) + 1,
                         std::memory_order_release);
  }

private:
  void recordFailure(const char* label, std::uint8_t code);

  std::vector<std::thread> workers_;    ///< Worker threads; the owner's, in start-up and join.
  std::atomic<std::size_t> running_{0}; ///< Workers of a valid pool; zero otherwise.
  std::atomic<std::size_t> configFailures_{0}; ///< Workers with a setting that did not apply.

  std::vector<WorkerTally> tallies_; ///< One per worker, sized once at construction.

  // Error path (rare, mutex-protected)
  TaskErrors errors_;                                  ///< Failures since the last collection.
  std::mutex errorMutex_;                              ///< Protects errors_.
  cache::AlignCl<std::atomic<bool>> hasErrors_{false}; ///< Lock-free error flag.
};

} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_POOL_BASE_HPP
