/**
 * @file ThreadConfig_uTest.cpp
 * @brief Unit tests for the thread configuration helpers in ThreadConfig.hpp.
 *
 * Notes:
 *  - Each case configures a thread of its own, so the test runner's thread
 *    keeps its affinity, name and timer slack.
 */

#include "src/utilities/concurrency/inc/ThreadConfig.hpp"
#include "src/utilities/concurrency/utst/support/ThreadProbe.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <thread>

using apex::concurrency::applyThreadConfig;
using apex::concurrency::setThreadTimerSlackNs;
using apex::concurrency::ThreadConfig;
using apex::concurrency::test::nameableAbsentCpu;
using apex::concurrency::test::nameableAllowedCpus;
using apex::concurrency::test::ThreadIdentity;

/* ----------------------------- applyThreadConfig Tests ----------------------------- */

/** @test An affinity and a name are applied to the calling thread: it then runs on exactly the
 * CPUs named, two where the thread is allowed two, and reports that name, and the call returns
 * true. On a host where the thread may run only on CPUs the affinity field cannot name, the name
 * half runs and the case reports a skip. */
TEST(ThreadConfigTest, AppliesAffinityAndName) {
  ThreadConfig config;
  config.affinity = nameableAllowedCpus(2);

  bool applied = false;
  ThreadIdentity identity;
  std::thread configured([&]() {
    applied = applyThreadConfig(config, "cfg_probe");
    identity.recordHere();
  });
  configured.join();

  EXPECT_TRUE(applied);
  EXPECT_STREQ(identity.name.data(), "cfg_probe");
  if (config.affinity.empty()) {
    GTEST_SKIP() << "no allowed CPU below 256: the affinity half did not run";
  }
  EXPECT_TRUE(identity.runsOnExactly(config.affinity))
      << "asked for " << config.affinity.size() << " CPUs, allowed " << identity.allowedCpus;
}

/** @test A setting the kernel refuses makes the call return false: a scheduling policy that does
 * not exist, given with no priority; a priority under the ordinary policy, which takes none; and
 * an affinity naming only a CPU number the host cannot have. Each scheduling field is set alone,
 * so a call that hands the kernel the scheduling only when the other field is set reports
 * success. Where every nameable CPU number is possible on the host, the scheduling half runs and
 * the case reports a skip. */
TEST(ThreadConfigTest, ReportsARefusedSetting) {
  const std::optional<std::uint8_t> ABSENT_CPU = nameableAbsentCpu();
  ThreadConfig noSuchCpu;
  if (ABSENT_CPU) {
    noSuchCpu.affinity = {*ABSENT_CPU};
  }
  ThreadConfig noSuchPolicy;
  noSuchPolicy.policy = 99;
  ThreadConfig priorityUnderOrdinaryPolicy;
  priorityUnderOrdinaryPolicy.priority = 5;

  bool affinityApplied = true;
  bool policyApplied = true;
  bool priorityApplied = true;
  std::thread configured([&]() {
    policyApplied = applyThreadConfig(noSuchPolicy, nullptr);
    priorityApplied = applyThreadConfig(priorityUnderOrdinaryPolicy, nullptr);
    if (ABSENT_CPU) {
      affinityApplied = applyThreadConfig(noSuchCpu, nullptr);
    }
  });
  configured.join();

  EXPECT_FALSE(policyApplied);
  EXPECT_FALSE(priorityApplied);
  if (!ABSENT_CPU) {
    GTEST_SKIP() << "every CPU number below 256 is possible here: the affinity half did not run";
  }
  EXPECT_FALSE(affinityApplied);
}

/** @test A thread name longer than the kernel takes, fifteen characters, makes the call return
 * false and leaves the thread's name as it was. */
TEST(ThreadConfigTest, ReportsANameTheKernelRefuses) {
  bool applied = true;
  ThreadIdentity before;
  ThreadIdentity after;
  std::thread named([&]() {
    before.recordHere();
    applied = applyThreadConfig(ThreadConfig{}, "sixteen-letters-");
    after.recordHere();
  });
  named.join();

  EXPECT_FALSE(applied);
  EXPECT_STREQ(after.name.data(), before.name.data());
}

/** @test An empty configuration changes nothing and succeeds. */
TEST(ThreadConfigTest, EmptyConfigurationIsANoOp) {
  bool applied = false;
  ThreadIdentity before;
  ThreadIdentity after;
  std::thread configured([&]() {
    before.recordHere();
    applied = applyThreadConfig(ThreadConfig{}, nullptr);
    after.recordHere();
  });
  configured.join();

  EXPECT_TRUE(applied);
  EXPECT_TRUE(after.sameCpusAs(before));
  EXPECT_STREQ(after.name.data(), before.name.data());
}

/* ----------------------------- setThreadTimerSlackNs Tests ----------------------------- */

/** @test The timer slack setter returns the slack it replaced: a first call reports the thread's
 * default, and a second reports the value the first one set. */
TEST(ThreadConfigTest, TimerSlackSetterReturnsThePreviousValue) {
  long first = -2;
  long second = -2;
  long third = -2;
  std::thread configured([&]() {
    first = setThreadTimerSlackNs(1);
    second = setThreadTimerSlackNs(2000);
    third = setThreadTimerSlackNs(0);
  });
  configured.join();

#if defined(__linux__)
  EXPECT_GT(first, 0) << "the thread's default slack";
  EXPECT_EQ(second, 1);
  EXPECT_EQ(third, 2000);
#else
  EXPECT_EQ(first, -1);
  EXPECT_EQ(second, -1);
  EXPECT_EQ(third, -1);
#endif
}
