/**
 * @file SwitchNetwork_pTest.cpp
 * @brief What the switch network's events cost.
 *
 * Coverage:
 *  - A change carried down a chain of 256 ratioed inverters: one group of
 *    one node per event.
 *  - A bus joined to 64 storage nodes through pass transistors, driven
 *    both ways: one group of 65 nodes per event on the bus.
 *
 * Each case checks the level it ends at and prints the events an
 * operation takes, so that a time is of the work the name says.
 *
 * Usage:
 *   ./SwitchNetwork_PTEST --quick --analyze
 */

#include "src/bench/inc/Perf.hpp"

#include "src/sim/electronics/algorithms/switchlevel/inc/SwitchNetwork.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdio>

namespace ub = vernier::bench;

using sim::electronics::algorithms::switchlevel::SwitchNetwork;

namespace {

constexpr SwitchNetwork::Node GROUND = SwitchNetwork::GROUND;
constexpr SwitchNetwork::Node SUPPLY = 1;

} // namespace

/* ----------------------------- Inverter Chain ----------------------------- */

PERF_TEST(SwitchNetworkPerf, InverterChain_256) {
  UB_PERF_GUARD(perf);
  constexpr SwitchNetwork::Node INPUT = 2;
  constexpr SwitchNetwork::Node STAGES = 256;
  SwitchNetwork net(INPUT + 1 + STAGES, SUPPLY);
  for (SwitchNetwork::Node stage = 0; stage < STAGES; ++stage) {
    net.addSwitch(SUPPLY, SUPPLY, INPUT + 1 + stage);
    net.addSwitch(INPUT + stage, INPUT + 1 + stage, GROUND);
  }
  net.finish();

  bool input = false;
  bool settled = true;
  // One operation: the input changes and the change runs to the end.
  const auto BODY = [&] {
    input = !input;
    net.hold(INPUT, input);
    settled = net.settle() && settled;
  };
  perf.warmup(BODY);
  const std::size_t EVENTS_BEFORE = net.eventCount();
  std::size_t operations = 0;
  const auto COUNTED = [&] {
    BODY();
    ++operations;
  };
  const auto RESULT = perf.throughputLoop(COUNTED, "inverter-chain-256");

  ASSERT_TRUE(settled);
  // An even number of inversions: the end follows the input.
  ASSERT_EQ(net.level(INPUT + STAGES), input);
  const double EVENTS =
      static_cast<double>(net.eventCount() - EVENTS_BEFORE) / static_cast<double>(operations);
  std::printf("  a change down 256 inverters: %.3f us, %.1f events, %.1f ns an event\n",
              RESULT.stats.median, EVENTS, 1e3 * RESULT.stats.median / EVENTS);
}

/* ----------------------------- Shared Bus ----------------------------- */

PERF_TEST(SwitchNetworkPerf, BusJoinedToStorage_64) {
  UB_PERF_GUARD(perf);
  constexpr SwitchNetwork::Node SELECT = 2;
  constexpr SwitchNetwork::Node BUS = 3;
  constexpr SwitchNetwork::Node CELLS = 64;
  SwitchNetwork net(BUS + 1 + CELLS, SUPPLY);
  for (SwitchNetwork::Node cell = 0; cell < CELLS; ++cell) {
    net.addSwitch(SELECT, BUS, BUS + 1 + cell);
  }
  net.finish();
  net.hold(SELECT, true);
  ASSERT_TRUE(net.settle());

  bool level = false;
  bool settled = true;
  // One operation: the bus is driven the other way, with every cell joined to it.
  const auto BODY = [&] {
    level = !level;
    net.hold(BUS, level);
    settled = net.settle() && settled;
  };
  perf.warmup(BODY);
  const std::size_t EVENTS_BEFORE = net.eventCount();
  std::size_t operations = 0;
  const auto COUNTED = [&] {
    BODY();
    ++operations;
  };
  const auto RESULT = perf.throughputLoop(COUNTED, "bus-joined-to-64");

  ASSERT_TRUE(settled);
  ASSERT_EQ(net.level(BUS + CELLS), level);
  ASSERT_EQ(net.level(BUS + 1), level);
  const double EVENTS =
      static_cast<double>(net.eventCount() - EVENTS_BEFORE) / static_cast<double>(operations);
  std::printf("  a bus with 64 cells joined, driven the other way: %.3f us, %.1f events\n",
              RESULT.stats.median, EVENTS);
}

PERF_MAIN()
