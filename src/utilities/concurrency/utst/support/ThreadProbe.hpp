#ifndef APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_THREAD_PROBE_HPP
#define APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_THREAD_PROBE_HPP
/**
 * @file ThreadProbe.hpp
 * @brief What can be learned about a thread from outside the code under test:
 *        the CPUs it may run on and its name, which a task or thread body
 *        records about itself, and whether it is asleep in a futex wait on a
 *        given object, or on which word one thread is, read from the kernel's
 *        record of its system call.
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace apex {
namespace concurrency {
namespace test {

/// The first CPUs, `most` at the most, that the calling thread may run on and an affinity setting
/// can name. The affinity field holds CPU numbers as uint8_t, so only CPUs 0 to 255 qualify.
/// Empty when the thread may run only on higher-numbered CPUs or its mask cannot be read: a test
/// then has no affinity it can request and expect to see applied.
inline std::vector<std::uint8_t> nameableAllowedCpus(std::size_t most) {
  std::vector<std::uint8_t> cpus;
  cpu_set_t allowed;
  CPU_ZERO(&allowed);
  if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
    return cpus;
  }
  for (int cpu = 0; cpu <= std::numeric_limits<std::uint8_t>::max() && cpus.size() < most; ++cpu) {
    if (CPU_ISSET(cpu, &allowed)) {
      cpus.push_back(static_cast<std::uint8_t>(cpu));
    }
  }
  return cpus;
}

/// A CPU number from 0 to 255 that this host cannot have: one outside the set the kernel lists
/// as possible ("0-15", "0-3,8-11"). An affinity naming only that CPU is refused, whatever
/// cpuset or mask the process runs under. Empty when every number up to 255 is possible or the
/// list cannot be read: a test then has no affinity it knows the kernel will refuse.
inline std::optional<std::uint8_t> nameableAbsentCpu() {
  std::ifstream list("/sys/devices/system/cpu/possible");
  std::array<bool, 256> possible{};
  bool parsed = false;
  unsigned first = 0;
  while (list >> first) {
    unsigned last = first;
    if (list.peek() == '-') {
      list.get();
      if (!(list >> last)) {
        return std::nullopt;
      }
    }
    for (unsigned cpu = first; cpu <= last && cpu < possible.size(); ++cpu) {
      possible[cpu] = true;
    }
    parsed = true;
    if (list.peek() == ',') {
      list.get();
    }
  }
  if (!parsed) {
    return std::nullopt;
  }
  for (std::size_t cpu = 0; cpu < possible.size(); ++cpu) {
    if (!possible[cpu]) {
      return static_cast<std::uint8_t>(cpu);
    }
  }
  return std::nullopt;
}

/// A thread's own account of itself. Whoever reads it waits for the thread or for a signal the
/// thread gives after recording.
struct ThreadIdentity {
  cpu_set_t allowed{};         ///< The CPUs the thread may run on, when allowedCpus is not -1.
  int allowedCpus{-1};         ///< How many CPUs the thread may run on.
  std::array<char, 16> name{}; ///< The thread's name.

  /// Fill from the calling thread.
  void recordHere() noexcept {
    CPU_ZERO(&allowed);
    if (pthread_getaffinity_np(pthread_self(), sizeof(allowed), &allowed) == 0) {
      allowedCpus = CPU_COUNT(&allowed);
    }
    pthread_getname_np(pthread_self(), name.data(), name.size());
  }

  /// True when both records read their CPU set and the two sets are the same.
  [[nodiscard]] bool sameCpusAs(const ThreadIdentity& other) const noexcept {
    return allowedCpus >= 0 && other.allowedCpus >= 0 && CPU_EQUAL(&allowed, &other.allowed) != 0;
  }

  /// True when the record read its CPU set and the set is exactly `cpus`, each named once.
  [[nodiscard]] bool runsOnExactly(const std::vector<std::uint8_t>& cpus) const noexcept {
    if (allowedCpus < 0 || static_cast<std::size_t>(allowedCpus) != cpus.size()) {
      return false;
    }
    for (const std::uint8_t CPU : cpus) {
      if (!CPU_ISSET(CPU, &allowed)) {
        return false;
      }
    }
    return true;
  }
};

/// How many of this process's threads are asleep in a futex wait on a word inside the `size`
/// bytes at `object`, read from each thread's /proc syscall record ("<number> <arguments in hex>
/// ..." while the thread is blocked in a system call). With `value`, only the threads waiting
/// against that expected word count. A thread counted here is inside the wait, past whatever its
/// code checked before deciding to block. -1 when the host does not expose the records.
inline int threadsAsleepIn(const void* object, std::size_t size,
                           std::optional<std::uint32_t> value = std::nullopt) {
  std::error_code failed;
  std::filesystem::directory_iterator tasks("/proc/self/task", failed);
  if (failed) {
    return -1;
  }
  const auto BEGIN = reinterpret_cast<std::uintptr_t>(object);
  bool readable = false;
  int asleep = 0;
  for (const auto& entry : tasks) {
    std::ifstream record(entry.path() / "syscall");
    std::string line;
    if (!std::getline(record, line)) {
      continue;
    }
    readable = true;
    unsigned long long number = 0;
    unsigned long long address = 0;
    unsigned long long operation = 0;
    unsigned long long expected = 0;
    if (std::sscanf(line.c_str(), "%llu %llx %llx %llx", &number, &address, &operation,
                    &expected) != 4) {
      continue; // "running", or a record without arguments
    }
    if (number == static_cast<unsigned long long>(SYS_futex) && address >= BEGIN &&
        address < BEGIN + size &&
        (!value.has_value() || static_cast<std::uint32_t>(expected) == *value)) {
      ++asleep;
    }
  }
  return readable ? asleep : -1;
}

/// The calling thread's kernel thread id, which futexWordOf() takes.
inline long threadIdHere() noexcept { return ::syscall(SYS_gettid); }

/// The address of the word that thread `tid` of this process is in a futex system call on, read
/// from its /proc syscall record. 0 when the thread is not in one or the record cannot be read.
/// A thread that stays on one word from one look to the next is asleep on it; a thread that
/// only contends for a lock does not stay.
inline std::uintptr_t futexWordOf(long tid) {
  std::ifstream record("/proc/self/task/" + std::to_string(tid) + "/syscall");
  std::string line;
  unsigned long long number = 0;
  unsigned long long address = 0;
  if (!std::getline(record, line) ||
      std::sscanf(line.c_str(), "%llu %llx", &number, &address) != 2 ||
      number != static_cast<unsigned long long>(SYS_futex)) {
    return 0;
  }
  return static_cast<std::uintptr_t>(address);
}

} // namespace test
} // namespace concurrency
} // namespace apex

#endif // APEX_UTILITIES_CONCURRENCY_UTST_SUPPORT_THREAD_PROBE_HPP
