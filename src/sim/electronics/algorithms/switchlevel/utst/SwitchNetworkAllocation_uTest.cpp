/**
 * @file SwitchNetworkAllocation_uTest.cpp
 * @brief Unit tests that driving and settling a finished SwitchNetwork allocate nothing.
 *
 * Notes:
 *  - The global operator new of this binary counts while a test has it
 *    armed. These tests are a binary of their own for that reason.
 */

#include "src/sim/electronics/algorithms/switchlevel/inc/SwitchNetwork.hpp"

#include "src/sim/electronics/algorithms/mna/utst/support/CountedAllocation.hpp"

#include <gtest/gtest.h>

#include <cstddef>

using sim::electronics::algorithms::switchlevel::SwitchNetwork;
using sim::electronics::testing::AllocationCount;

namespace {

constexpr SwitchNetwork::Node GROUND = SwitchNetwork::GROUND;
constexpr SwitchNetwork::Node SUPPLY = 1;

} // namespace

/* ----------------------------- SwitchNetwork Method Tests ----------------------------- */

/**
 * @test hold(), release(), settle() and level() allocate nothing on a
 *       network that settles: a chain of sixty-four inverters driven both
 *       ways, from the first drive after finish().
 */
TEST(SwitchNetworkAllocationTest, DrivingASettlingNetworkAllocatesNothing) {
  constexpr SwitchNetwork::Node INPUT = 2;
  constexpr SwitchNetwork::Node STAGES = 64;
  SwitchNetwork net(INPUT + 1 + STAGES, SUPPLY);
  for (SwitchNetwork::Node stage = 0; stage < STAGES; ++stage) {
    net.addSwitch(SUPPLY, SUPPLY, INPUT + 1 + stage);
    net.addSwitch(INPUT + stage, INPUT + 1 + stage, GROUND);
  }
  net.finish();

  bool settled = true;
  bool last = false;
  AllocationCount count;
  for (int pass = 0; pass < 8; ++pass) {
    net.hold(INPUT, pass % 2 == 0);
    settled = net.settle() && settled;
    last = net.level(INPUT + STAGES);
  }
  net.release(INPUT);
  settled = net.settle() && settled;
  const std::size_t allocations = AllocationCount::stop();

  EXPECT_EQ(allocations, 0U);
  EXPECT_TRUE(settled);
  // Eight passes end with the input low; sixty-four inversions leave the end low.
  EXPECT_FALSE(last);
}

/**
 * @test settle() allocates nothing on a network that never settles,
 *       through a thousand calls that each stop at the event limit.
 */
TEST(SwitchNetworkAllocationTest, SettlingANetworkThatKeepsChangingAllocatesNothing) {
  SwitchNetwork net(5, SUPPLY);
  for (SwitchNetwork::Node stage = 0; stage < 3; ++stage) {
    net.addSwitch(SUPPLY, SUPPLY, 2 + stage);
    net.addSwitch(2 + (stage + 2) % 3, 2 + stage, GROUND);
  }
  net.finish();

  std::size_t settledCalls = 0;
  const std::size_t eventsBefore = net.eventCount();
  AllocationCount count;
  for (int call = 0; call < 1000; ++call) {
    settledCalls += net.settle() ? 1U : 0U;
  }
  const std::size_t allocations = AllocationCount::stop();

  EXPECT_EQ(allocations, 0U);
  EXPECT_EQ(settledCalls, 0U);
  EXPECT_EQ(net.eventCount() - eventsBefore, 1000U * (200U * 5U + 1U));
}
