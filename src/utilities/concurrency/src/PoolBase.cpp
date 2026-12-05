/**
 * @file PoolBase.cpp
 * @brief Worker start-up, joining and error collection shared by the thread pools.
 */

#include "src/utilities/concurrency/inc/PoolBase.hpp"
#include "src/utilities/concurrency/inc/Latch.hpp"
#include "src/utilities/concurrency/inc/ThreadConfig.hpp"

#include <array>
#include <cstdio>
#include <thread>
#include <utility>

namespace apex {
namespace concurrency {

/* ----------------------------- PoolBase Methods ----------------------------- */

bool PoolBase::spawnWorkers(const PoolConfig& config, const char* namePrefix, WorkerEntry entry,
                            void* pool) {
  const std::size_t WORKERS = tallies_.size();
  // The workers inherit the blocked process signals; the scope hands the
  // constructing thread its own mask back when the spawn is over, success
  // or not.
  const WorkerSignalScope SIGNALS;
  // Each worker counts down once its configuration is applied and never
  // touches the latch again. This thread parks on it rather than yielding,
  // so a worker configured below its priority, on the same CPU, still gets
  // to run.
  Latch configured(WORKERS);
  workers_.reserve(WORKERS);
  std::size_t started = 0;
  try {
    for (; started < WORKERS; ++started) {
      workers_.emplace_back([this, config, namePrefix, entry, pool, started, &configured]() {
        // The worker's name: the prefix and its index (15 characters and a terminator on Linux).
        std::array<char, 16> name{};
        std::snprintf(name.data(), name.size(), "%s%zu", namePrefix, started);
        if (!applyThreadConfig(config, name.data())) {
          configFailures_.fetch_add(1, std::memory_order_acq_rel);
        }
        configured.countDown();
        entry(pool, tallies_[started]);
      });
    }
  } catch (...) {
    // A thread could not start: the thread limit, or the allocation of what
    // the thread carries. Whatever was thrown, the workers already started
    // hold the latch and are joinable, so nothing may unwind past here. The
    // arrivals that will never come are counted, so the wait below still
    // ends once every worker that did start has applied its configuration
    // and let go of the latch.
    configured.countDown(WORKERS - started);
  }
  configured.wait();
  // A pool asked for no workers runs nothing: it is refused like one whose
  // workers could not start.
  if (WORKERS == 0 || started != WORKERS) {
    return false;
  }
  running_.store(WORKERS, std::memory_order_release);
  return true;
}

void PoolBase::joinWorkers() noexcept {
  // Every thread in the list was started and is joined only here.
  for (auto& worker : workers_) {
    worker.join();
  }
  workers_.clear();
  running_.store(0, std::memory_order_release);
}

TaskErrors PoolBase::collectErrors() {
  const std::lock_guard<std::mutex> LOCK(errorMutex_);
  hasErrors_.value.store(false, std::memory_order_release);
  return std::exchange(errors_, {});
}

void PoolBase::recordFailure(const char* label, std::uint8_t code) {
  const std::lock_guard<std::mutex> LOCK(errorMutex_);
  if (errors_.count < TaskErrors::CAPACITY) {
    errors_.errors[errors_.count] = TaskError{label, code};
    ++errors_.count;
  } else {
    ++errors_.dropped;
  }
  hasErrors_.value.store(true, std::memory_order_release);
}

} // namespace concurrency
} // namespace apex
