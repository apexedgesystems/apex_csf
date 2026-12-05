/**
 * @file SwitchNetworkAllocation_uTest.cpp
 * @brief Unit tests that driving and settling a finished SwitchNetwork allocate nothing.
 *
 * Notes:
 *  - The global operator new of this binary counts while a test has it
 *    armed. These tests are a binary of their own for that reason.
 *  - The thread sanitizer supplies the global allocation functions itself.
 *    In that build nothing is counted, allocationCountAvailable() is false
 *    and every case skips.
 */

#include "src/sim/electronics/algorithms/switchlevel/inc/SwitchNetwork.hpp"

#include "src/sim/electronics/algorithms/mna/utst/support/CountedAllocation.hpp"

#include <gtest/gtest.h>

#include <cstddef>

#include <utility>
#include <vector>

using sim::electronics::algorithms::switchlevel::SwitchNetwork;
using sim::electronics::testing::AllocationCount;
using sim::electronics::testing::allocationCountAvailable;

namespace {

constexpr SwitchNetwork::Node GROUND = SwitchNetwork::GROUND;
constexpr SwitchNetwork::Node SUPPLY = 1;

/// A bus and @p cells storage nodes, each joined to the bus by a transistor that one node
/// gates: until that node is driven high every node is a group of its own, and then all of
/// them are one.
constexpr SwitchNetwork::Node BUS_SELECT = 2;
constexpr SwitchNetwork::Node BUS = 3;
SwitchNetwork busWithCells(SwitchNetwork::Node cells) {
  SwitchNetwork net(BUS + 1 + cells, SUPPLY);
  for (SwitchNetwork::Node cell = 0; cell < cells; ++cell) {
    net.addSwitch(BUS_SELECT, BUS, BUS + 1 + cell);
  }
  net.finish();
  return net;
}

/// Drive the select node high, which makes one group of the bus and its cells for the first
/// time, and return the allocations that took.
std::size_t allocationsOfTheFirstLargeGroup(SwitchNetwork& net, bool& settled) {
  AllocationCount count;
  net.hold(BUS_SELECT, true);
  settled = net.settle();
  return AllocationCount::stop();
}

} // namespace

/* ----------------------------- Counted Allocation ----------------------------- */

/** @test The count sees an allocation, where this binary counts at all */
TEST(SwitchNetworkAllocationTest, CountSeesAnAllocation) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  std::vector<int> grown;
  AllocationCount count;
  grown.reserve(64);
  const std::size_t allocations = AllocationCount::stop();
  EXPECT_EQ(allocations, 1U);
  EXPECT_GE(grown.capacity(), 64U);
}

/* ----------------------------- SwitchNetwork Method Tests ----------------------------- */

/**
 * @test hold(), release(), settle() and level() allocate nothing on a
 *       network that settles: a chain of sixty-four inverters driven both
 *       ways, from the first drive after finish().
 */
TEST(SwitchNetworkAllocationTest, DrivingASettlingNetworkAllocatesNothing) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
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
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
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
  EXPECT_EQ(net.eventCount() - eventsBefore, 1000U * SwitchNetwork::EVALUATIONS_PER_NODE * 5U);
}

/**
 * @test The first group larger than one node allocates nothing: a bus joined to sixty-four
 *       cells for the first time after finish()
 */
TEST(SwitchNetworkAllocationTest, FirstLargeGroupAllocatesNothing) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  constexpr SwitchNetwork::Node CELLS = 64;
  SwitchNetwork net = busWithCells(CELLS);
  bool settled = false;
  EXPECT_EQ(allocationsOfTheFirstLargeGroup(net, settled), 0U);
  EXPECT_TRUE(settled);
}

/**
 * @test A network that was moved, by construction or by assignment, allocates nothing for
 *       its first large group either: the room finish() set aside moves with it
 */
TEST(SwitchNetworkAllocationTest, MovedNetworkAllocatesNothing) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  constexpr SwitchNetwork::Node CELLS = 64;
  SwitchNetwork source = busWithCells(CELLS);
  SwitchNetwork constructed(std::move(source));
  SwitchNetwork other = busWithCells(CELLS);
  SwitchNetwork assigned(2, SUPPLY);
  assigned = std::move(other);

  bool settled = false;
  EXPECT_EQ(allocationsOfTheFirstLargeGroup(constructed, settled), 0U);
  EXPECT_TRUE(settled);
  EXPECT_EQ(allocationsOfTheFirstLargeGroup(assigned, settled), 0U);
  EXPECT_TRUE(settled);
}
