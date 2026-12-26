#ifndef APEX_UTILITIES_CONCURRENCY_PTST_SUPPORT_CONTENDED_HPP
#define APEX_UTILITIES_CONCURRENCY_PTST_SUPPORT_CONTENDED_HPP
/**
 * @file Contended.hpp
 * @brief Benchmark support: an operation timed while several threads run it at once, with the
 *        threads started before the measurement, and the count of calls a throughput loop
 *        makes. For the benchmarks of this library and of the libraries built on it.
 */

#include "src/bench/inc/Perf.hpp"
#include "src/utilities/concurrency/inc/Cache.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace apex {
namespace concurrency {
namespace perf {

/// Timed calls a throughput loop makes to its operation: `cycles()` in each of `repeats()`
/// repeats. The harness makes more, untimed, when it sizes the window itself, so a count the
/// operation keeps is at least this and a case checks for failed calls, not for a total.
inline std::size_t timedCalls(const vernier::bench::PerfCase& perf) {
  return static_cast<std::size_t>(perf.cycles()) * static_cast<std::size_t>(perf.repeats());
}

/// Waits for `ready()` without sleeping on it. The core is offered between
/// looks, so the wait also ends when threads outnumber cores.
template <class Ready> void spinUntil(Ready ready) {
  while (!ready()) {
    std::this_thread::yield();
  }
}

/* ----------------------------- Contended rounds ----------------------------- */

/// What the crew of a contended case and its measuring thread share. Each word is written once
/// a round, on a line of its own, so none of them rides on a line the operation contends for.
struct ContendedRounds {
  cache::AlignCl<std::atomic<std::uint64_t>> opened{0};    ///< Rounds opened.
  cache::AlignCl<std::atomic<int>> reported{0};            ///< Threads done this round.
  cache::AlignCl<std::atomic<bool>> stop{false};           ///< Ends the crew.
  cache::AlignCl<std::atomic<std::uint64_t>> succeeded{0}; ///< Operations.
};

/// A contended case's timing with what its operations did.
struct ContendedResult {
  vernier::bench::PerfResult perf;
  std::uint64_t attempted{0}; ///< Operations run, the warmup round included.
  std::uint64_t succeeded{0}; ///< Those of them that returned true.
};

/**
 * @brief Wall time of one thread's operation while `threads()` threads run it at once.
 *
 * The threads start before the measurement and stay until it is over. A round opens for all of
 * them at once; each runs `cycles()` operations and reports in, and the round ends when the last
 * has. A round therefore times the contended operations and no thread start or join. The threads
 * and the measuring thread wait by offering their cores, so no wake is in the figure.
 *
 * The harness divides a round's time by `cycles()`: the result is the time one thread takes for
 * one operation of its own while the others run theirs, and `threads()` operations complete in
 * that time across the crew.
 *
 * `op` returns whether it did what the case times. A thread counts its own successes in a local
 * and adds them to the shared total once a round, after its last operation.
 */
template <class Op>
ContendedResult measureContended(vernier::bench::PerfCase& perf, Op op, const char* label) {
  const int THREADS = perf.threads();
  const int CYCLES = perf.cycles();
  ContendedRounds rounds;

  std::vector<std::thread> crew;
  crew.reserve(static_cast<std::size_t>(THREADS));
  for (int t = 0; t < THREADS; ++t) {
    crew.emplace_back([&rounds, &op, CYCLES] {
      std::uint64_t seen = 0;
      for (;;) {
        spinUntil([&] {
          return rounds.opened.value.load(std::memory_order_acquire) != seen ||
                 rounds.stop.value.load(std::memory_order_acquire);
        });
        if (rounds.stop.value.load(std::memory_order_acquire)) {
          return;
        }
        ++seen;
        std::uint64_t succeeded = 0;
        for (int i = 0; i < CYCLES; ++i) {
          succeeded += op() ? 1U : 0U;
        }
        rounds.succeeded.value.fetch_add(succeeded, std::memory_order_relaxed);
        rounds.reported.value.fetch_add(1, std::memory_order_release);
      }
    });
  }

  const auto ROUND = [&rounds, THREADS] {
    rounds.reported.value.store(0, std::memory_order_release);
    rounds.opened.value.fetch_add(1, std::memory_order_release);
    spinUntil([&] { return rounds.reported.value.load(std::memory_order_acquire) == THREADS; });
  };

  ROUND(); // warmup
  ContendedResult result;
  result.perf = perf.measured(ROUND, label);

  rounds.stop.value.store(true, std::memory_order_release);
  for (std::thread& member : crew) {
    member.join();
  }
  result.attempted = static_cast<std::uint64_t>(THREADS) * static_cast<std::uint64_t>(CYCLES) *
                     (static_cast<std::uint64_t>(perf.repeats()) + 1);
  result.succeeded = rounds.succeeded.value.load(std::memory_order_acquire);
  return result;
}

} // namespace perf
} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_PTST_SUPPORT_CONTENDED_HPP
