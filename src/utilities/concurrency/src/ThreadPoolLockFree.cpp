/**
 * @file ThreadPoolLockFree.cpp
 * @brief Implementation of lock-free ThreadPool.
 */

#include "src/utilities/concurrency/inc/ThreadPoolLockFree.hpp"

#include "src/utilities/compatibility/inc/compat_concurrency.hpp"

#include <chrono>
#include <cstdint>
#include <thread>
#include <utility>

namespace apex {
namespace concurrency {

/* ----------------------------- Constants ----------------------------- */

namespace {

/// How long a worker sleeps between looks at a closed ring that a producer
/// has not finished with. Reached only during shutdown().
constexpr std::chrono::microseconds DRAIN_POLL{50};

} // namespace

/* ----------------------------- ThreadPoolLockFree Methods ----------------------------- */

ThreadPoolLockFree::ThreadPoolLockFree(std::size_t numThreads, std::size_t queueCapacity,
                                       const PoolConfig& config)
    : PoolBase(numThreads),
      taskQueue_(queueCapacity < MAX_QUEUE_CAPACITY ? queueCapacity : MAX_QUEUE_CAPACITY) {
  if (!spawnWorkers(config, "lf_pool_w", &ThreadPoolLockFree::workerEntry)) {
    // A thread could not start: the pool is reported invalid rather than left
    // with a partial set of workers.
    shutdown();
  }
}

ThreadPoolLockFree::~ThreadPoolLockFree() noexcept { shutdown(); }

PoolStatus ThreadPoolLockFree::tryEnqueue(const char* label, TaskFn task) noexcept {
  // The ring's claim step is the admission. A push that claimed its cell
  // before shutdown() closed the ring stores its task and the workers wait
  // for it; any other is refused.
  TaskItem item{label, task};
  if (taskQueue_.tryPushOrdered(std::move(item))) {
    signalWork();
    return PoolStatus::SUCCESS;
  }
  return taskQueue_.closed() ? PoolStatus::POOL_STOPPED : PoolStatus::QUEUE_FULL;
}

void ThreadPoolLockFree::enqueueTask(const char* label, TaskFn task) noexcept {
  // Fire-and-forget version, ignores status.
  (void)tryEnqueue(label, task);
}

void ThreadPoolLockFree::signalWork() noexcept {
  // The task was published with a sequentially consistent store and this
  // load is sequentially consistent too. A worker does the mirror image in
  // workerLoop(): it announces itself idle, then looks at the ring. So
  // either this load sees the announcement, or the worker's look comes
  // after the publication and finds the task. The worker read the wake
  // word before it announced itself, so the advance below is after its
  // read and it does not park.
  if (wake_.value.idle.load(std::memory_order_seq_cst) != 0) {
    wake_.value.generation.fetch_add(ADVANCE, std::memory_order_seq_cst);
    apex::compat::atom::unparkOne(wake_.value.generation);
  }
}

void ThreadPoolLockFree::shutdown() noexcept {
  // Stage one: close the ring. From here tryEnqueue() returns POOL_STOPPED,
  // and the ring knows how many cells were ever claimed.
  if (!taskQueue_.close()) {
    return; // Already stopped.
  }

  // Stage two: the mark goes into the word the workers wait on, in a bit
  // the publication counter never touches, so the word now differs from
  // every value a worker read before this point, whatever the counter did
  // in between. A parked worker is woken; one still on its way to parking
  // finds the word changed; one that reads the mark exits once every
  // claimed cell has been taken.
  wake_.value.generation.fetch_or(QUIESCENT, std::memory_order_seq_cst);
  apex::compat::atom::unparkAll(wake_.value.generation);
  joinWorkers();
}

/* ----------------------------- Worker Loop ----------------------------- */

void ThreadPoolLockFree::workerLoop(WorkerTally& tally) {
  TaskItem item;
  for (;;) {
    // Drain until a pop fails. A pop can fail while a producer ahead of a
    // published task is still publishing its own cell; that producer's
    // signal brings a worker back to drain both, so no published task is
    // stranded behind a worker that looked too early.
    while (taskQueue_.tryPop(item)) {
      runTask(tally, item.label, item.task);
    }

    // Park, unless the ring changed. The wake word is read first, the
    // worker announces itself idle, and only then looks at the ring again:
    // a task published before that look is found by it, and one published
    // after it has moved the word, so the wait returns at once.
    const std::uint32_t SEEN = wake_.value.generation.load(std::memory_order_seq_cst);
    wake_.value.idle.fetch_add(1, std::memory_order_seq_cst);
    if (taskQueue_.tryPop(item)) {
      wake_.value.idle.fetch_sub(1, std::memory_order_release);
      runTask(tally, item.label, item.task);
      continue;
    }

    // Exit only once the ring is closed and every cell claimed before the
    // close has been taken. The mark read above says the ring is closed.
    // Before the mark, an empty pop may be a publication in progress and
    // the worker parks.
    if ((SEEN & QUIESCENT) != 0) {
      wake_.value.idle.fetch_sub(1, std::memory_order_release);
      if (taskQueue_.drained()) {
        return;
      }
      // A producer claimed a cell before the close and has not stored its
      // task yet. Sleeping lets it run even below this worker's priority
      // on the same CPU, where offering the core would not.
      std::this_thread::sleep_for(DRAIN_POLL);
      continue;
    }

    // One kernel wait and nothing before it: the kernel compares the word
    // with SEEN again as it queues the thread. A return without a wake (a
    // signal) goes round the loop and parks again.
    apex::compat::atom::parkIfEq(wake_.value.generation, SEEN);
    wake_.value.idle.fetch_sub(1, std::memory_order_release);
  }
}

} // namespace concurrency
} // namespace apex
