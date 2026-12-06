/**
 * @file SwitchNetwork_uTest.cpp
 * @brief Unit tests for sim::electronics::algorithms::switchlevel::SwitchNetwork.
 *
 * Small circuits whose levels follow from how ratioed logic works: a path
 * to ground beats a load, a floating node keeps its level, and when two
 * floating nodes are joined the larger capacitance decides.
 *
 * Notes:
 *  - Tests are platform-agnostic: every expected level follows from the
 *    circuit's own rules.
 */

#include "src/sim/electronics/algorithms/switchlevel/inc/SwitchNetwork.hpp"

#include <gtest/gtest.h>

#include <cstddef>

#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

using sim::electronics::algorithms::switchlevel::SwitchNetwork;

// A network is moved, not copied: a copy would come without the room finish() sets aside.
static_assert(!std::is_copy_constructible_v<SwitchNetwork>);
static_assert(!std::is_copy_assignable_v<SwitchNetwork>);
static_assert(std::is_nothrow_move_constructible_v<SwitchNetwork>);
static_assert(std::is_nothrow_move_assignable_v<SwitchNetwork>);

namespace {

constexpr SwitchNetwork::Node GROUND = SwitchNetwork::GROUND;
constexpr SwitchNetwork::Node SUPPLY = 1;

/** @brief Add a load: a transistor from the supply to @p node whose gate is the supply. */
void addLoad(SwitchNetwork& net, SwitchNetwork::Node node) { net.addSwitch(SUPPLY, SUPPLY, node); }

} // namespace

/* ----------------------------- Default Construction ----------------------------- */

/** @test A network with no transistors settles with every node low and the supply high. */
TEST(SwitchNetworkDefaultTest, NodesStartLowAndTheSupplyHigh) {
  SwitchNetwork net(5, SUPPLY);
  net.finish();
  EXPECT_TRUE(net.settle());
  EXPECT_FALSE(net.everUnsettled());
  EXPECT_TRUE(net.level(SUPPLY));
  EXPECT_FALSE(net.level(GROUND));
  for (SwitchNetwork::Node node = 2; node < 5; ++node) {
    EXPECT_FALSE(net.level(node)) << "node " << node;
  }
}

/* ----------------------------- SwitchNetwork Method Tests ----------------------------- */

/** @test A load and one pull-down invert: the output is high unless the input is. */
TEST(SwitchNetworkTest, InverterInverts) {
  constexpr SwitchNetwork::Node IN = 2;
  constexpr SwitchNetwork::Node OUT = 3;
  SwitchNetwork net(4, SUPPLY);
  addLoad(net, OUT);
  net.addSwitch(IN, OUT, GROUND);
  net.finish();
  net.hold(IN, false);
  ASSERT_TRUE(net.settle());
  EXPECT_TRUE(net.level(OUT));
  net.hold(IN, true);
  ASSERT_TRUE(net.settle());
  EXPECT_FALSE(net.level(OUT));
}

/** @test Two pull-downs side by side make a NOR; two in series make a NAND. */
TEST(SwitchNetworkTest, ParallelPullDownsAreNorSeriesAreNand) {
  constexpr SwitchNetwork::Node A = 2;
  constexpr SwitchNetwork::Node B = 3;
  constexpr SwitchNetwork::Node NOR = 4;
  constexpr SwitchNetwork::Node NAND = 5;
  constexpr SwitchNetwork::Node MID = 6;
  SwitchNetwork net(7, SUPPLY);
  addLoad(net, NOR);
  net.addSwitch(A, NOR, GROUND);
  net.addSwitch(B, NOR, GROUND);
  addLoad(net, NAND);
  net.addSwitch(A, NAND, MID);
  net.addSwitch(B, MID, GROUND);
  net.finish();
  for (const bool a : {false, true}) {
    for (const bool b : {false, true}) {
      net.hold(A, a);
      net.hold(B, b);
      ASSERT_TRUE(net.settle());
      EXPECT_EQ(net.level(NOR), !(a || b)) << a << b;
      EXPECT_EQ(net.level(NAND), !(a && b)) << a << b;
    }
  }
}

/** @test A complementary inverter: a P-channel transistor to the supply and an N-channel one
 * to ground on one gate. Exactly one conducts, so the output is at the opposite rail. */
TEST(SwitchNetworkTest, ComplementaryInverterInverts) {
  constexpr SwitchNetwork::Node IN = 2;
  constexpr SwitchNetwork::Node OUT = 3;
  SwitchNetwork net(4, SUPPLY);
  net.addSwitch(IN, SUPPLY, OUT, true);
  net.addSwitch(IN, OUT, GROUND);
  net.finish();
  EXPECT_TRUE(net.level(OUT)); // every node starts low: the P-channel transistor conducts

  net.hold(IN, true);
  EXPECT_TRUE(net.settle());
  EXPECT_FALSE(net.level(OUT));
  net.hold(IN, false);
  EXPECT_TRUE(net.settle());
  EXPECT_TRUE(net.level(OUT));
}

/** @test A complementary NAND: two P-channel transistors in parallel to the supply, two
 * N-channel ones in series to ground. */
TEST(SwitchNetworkTest, ComplementaryNandFollowsItsTruthTable) {
  constexpr SwitchNetwork::Node A = 2;
  constexpr SwitchNetwork::Node B = 3;
  constexpr SwitchNetwork::Node OUT = 4;
  constexpr SwitchNetwork::Node MID = 5;
  SwitchNetwork net(6, SUPPLY);
  net.addSwitch(A, SUPPLY, OUT, true);
  net.addSwitch(B, SUPPLY, OUT, true);
  net.addSwitch(A, OUT, MID);
  net.addSwitch(B, MID, GROUND);
  net.finish();
  for (const bool a : {false, true}) {
    for (const bool b : {false, true}) {
      net.hold(A, a);
      net.hold(B, b);
      EXPECT_TRUE(net.settle());
      EXPECT_EQ(net.level(OUT), !(a && b)) << a << b;
    }
  }
}

/** @test A P-channel transistor gated by the supply never conducts, and one gated by ground
 * always does. */
TEST(SwitchNetworkTest, PChannelGatedByARail) {
  constexpr SwitchNetwork::Node IN = 2;
  constexpr SwitchNetwork::Node BLOCKED = 3;
  constexpr SwitchNetwork::Node PASSED = 4;
  SwitchNetwork net(5, SUPPLY);
  net.addSwitch(SUPPLY, IN, BLOCKED, true);
  net.addSwitch(GROUND, IN, PASSED, true);
  net.finish();
  net.hold(IN, true);
  EXPECT_TRUE(net.settle());
  EXPECT_FALSE(net.level(BLOCKED));
  EXPECT_TRUE(net.level(PASSED));
}

/** @test A chain of eight inverters carries its input to its end, inverted an even number of times.
 */
TEST(SwitchNetworkTest, InverterChainPropagates) {
  SwitchNetwork net(11, SUPPLY);
  for (SwitchNetwork::Node stage = 0; stage < 8; ++stage) {
    addLoad(net, 3 + stage);
    net.addSwitch(2 + stage, 3 + stage, GROUND);
  }
  net.finish();
  for (const bool input : {true, false, true}) {
    net.hold(2, input);
    ASSERT_TRUE(net.settle());
    EXPECT_EQ(net.level(10), input);
  }
}

/** @test A node behind a pass transistor follows its source while the gate is high and keeps
 * its level after the gate closes. */
TEST(SwitchNetworkTest, PassTransistorStoresItsLevel) {
  constexpr SwitchNetwork::Node DATA = 2;
  constexpr SwitchNetwork::Node STROBE = 3;
  constexpr SwitchNetwork::Node STORED = 4;
  SwitchNetwork net(5, SUPPLY);
  net.addSwitch(STROBE, DATA, STORED);
  net.finish();
  net.hold(DATA, true);
  net.hold(STROBE, true);
  ASSERT_TRUE(net.settle());
  EXPECT_TRUE(net.level(STORED));
  net.hold(STROBE, false);
  net.hold(DATA, false);
  ASSERT_TRUE(net.settle());
  EXPECT_TRUE(net.level(STORED));
  net.hold(STROBE, true);
  ASSERT_TRUE(net.settle());
  EXPECT_FALSE(net.level(STORED));
}

/** @test When two floating nodes are joined, the one with more capacitance sets the level of
 * both, whichever of them is high. */
TEST(SwitchNetworkTest, LargerCapacitanceWinsSharedCharge) {
  constexpr SwitchNetwork::Node BIG_SOURCE = 2;
  constexpr SwitchNetwork::Node SMALL_SOURCE = 3;
  constexpr SwitchNetwork::Node LOAD_BOTH = 4;
  constexpr SwitchNetwork::Node JOIN = 5;
  constexpr SwitchNetwork::Node BIG = 6;
  constexpr SwitchNetwork::Node SMALL = 7;
  for (const bool bigHigh : {true, false}) {
    SwitchNetwork net(8, SUPPLY);
    net.addSwitch(LOAD_BOTH, BIG_SOURCE, BIG);
    net.addSwitch(LOAD_BOTH, SMALL_SOURCE, SMALL);
    net.addSwitch(JOIN, BIG, SMALL);
    net.setCapacitance(BIG, 7.0);
    net.setCapacitance(SMALL, 2.0);
    net.finish();
    // Write opposite levels into the two nodes, isolate them, then join them.
    net.hold(JOIN, false);
    net.hold(BIG_SOURCE, bigHigh);
    net.hold(SMALL_SOURCE, !bigHigh);
    net.hold(LOAD_BOTH, true);
    ASSERT_TRUE(net.settle());
    net.hold(LOAD_BOTH, false);
    ASSERT_TRUE(net.settle());
    ASSERT_EQ(net.level(BIG), bigHigh);
    ASSERT_EQ(net.level(SMALL), !bigHigh);
    net.hold(JOIN, true);
    ASSERT_TRUE(net.settle());
    EXPECT_EQ(net.level(BIG), bigHigh);
    EXPECT_EQ(net.level(SMALL), bigHigh);
  }
}

/**
 * @test Four floating nodes, two high and two low at three quarters of their capacitance,
 *       joined, are all high at every scale of capacitance the network takes
 *
 * At the largest capacitance a node takes the sums are still finite numbers. Beyond it they
 * are not, and two infinite sums compare as a tie, which is low.
 */
TEST(SwitchNetworkTest, SharedChargeIsTheSameAtEveryScaleOfCapacitance) {
  constexpr SwitchNetwork::Node HIGH_SOURCE = 2;
  constexpr SwitchNetwork::Node LOW_SOURCE = 3;
  constexpr SwitchNetwork::Node WRITE = 4;
  constexpr SwitchNetwork::Node JOIN = 5;
  constexpr SwitchNetwork::Node FIRST = 6;
  for (const double scale :
       {1.0, SwitchNetwork::MAX_CAPACITANCE, 4.0 * std::numeric_limits<double>::min(), 1.0e-15}) {
    SCOPED_TRACE(scale);
    SwitchNetwork net(10, SUPPLY);
    for (SwitchNetwork::Node i = 0; i < 4; ++i) {
      const bool high = i < 2;
      net.addSwitch(WRITE, high ? HIGH_SOURCE : LOW_SOURCE, FIRST + i);
      net.setCapacitance(FIRST + i, high ? scale : 0.75 * scale);
      if (i > 0) {
        net.addSwitch(JOIN, FIRST + i - 1, FIRST + i);
      }
    }
    net.finish();
    net.hold(JOIN, false);
    net.hold(HIGH_SOURCE, true);
    net.hold(LOW_SOURCE, false);
    net.hold(WRITE, true);
    ASSERT_TRUE(net.settle());
    net.hold(WRITE, false);
    ASSERT_TRUE(net.settle());
    ASSERT_TRUE(net.level(FIRST));
    ASSERT_FALSE(net.level(FIRST + 3));

    net.hold(JOIN, true);
    ASSERT_TRUE(net.settle());
    for (SwitchNetwork::Node i = 0; i < 4; ++i) {
      EXPECT_TRUE(net.level(FIRST + i)) << "node " << i;
    }
  }
}

/** @test A held node drives what a closed transistor joins it to; released, it keeps its level
 * until something else drives it. */
TEST(SwitchNetworkTest, HeldNodeDrivesAndReleasedNodeKeeps) {
  constexpr SwitchNetwork::Node PIN = 2;
  constexpr SwitchNetwork::Node ENABLE = 3;
  constexpr SwitchNetwork::Node INSIDE = 4;
  constexpr SwitchNetwork::Node PULL = 5;
  SwitchNetwork net(6, SUPPLY);
  net.addSwitch(ENABLE, PIN, INSIDE);
  net.addSwitch(PULL, PIN, GROUND);
  net.finish();
  net.hold(ENABLE, true);
  net.hold(PULL, false);
  net.hold(PIN, true);
  ASSERT_TRUE(net.settle());
  EXPECT_TRUE(net.level(INSIDE));
  net.release(PIN);
  ASSERT_TRUE(net.settle());
  EXPECT_TRUE(net.level(PIN));
  net.hold(PULL, true);
  ASSERT_TRUE(net.settle());
  EXPECT_FALSE(net.level(PIN));
  EXPECT_FALSE(net.level(INSIDE));
}

/**
 * @test A path to ground beats a node held high in the same group, and the
 *       held node goes on showing the level it is held at.
 *
 * PIN is held high and joined to INSIDE, which a pull-down takes to ground.
 * INSIDE is low; PIN reads high all the same, as a pin driven from outside
 * does. With the pull-down off, INSIDE follows the pin.
 */
TEST(SwitchNetworkTest, GroundBeatsAHeldHighNodeWhichKeepsItsOwnLevel) {
  constexpr SwitchNetwork::Node PIN = 2;
  constexpr SwitchNetwork::Node INSIDE = 3;
  constexpr SwitchNetwork::Node PULL = 4;
  SwitchNetwork net(5, SUPPLY);
  net.addSwitch(SUPPLY, PIN, INSIDE);
  net.addSwitch(PULL, INSIDE, GROUND);
  net.finish();
  net.hold(PIN, true);
  net.hold(PULL, true);
  ASSERT_TRUE(net.settle());
  EXPECT_FALSE(net.level(INSIDE));
  EXPECT_TRUE(net.level(PIN));

  net.hold(PULL, false);
  ASSERT_TRUE(net.settle());
  EXPECT_TRUE(net.level(INSIDE));
}

/**
 * @test A node held low takes its group low against a load, and a node
 *       parted from it by a transistor that opens is looked at again.
 *
 * OUT has a load. While the pass transistor joins it to PIN, held low, it
 * is low. When the transistor opens, OUT is on its load alone and goes
 * high, whichever end of the transistor it was given as.
 */
TEST(SwitchNetworkTest, HeldLowNodeBeatsALoadUntilItIsParted) {
  constexpr SwitchNetwork::Node PIN = 2;
  constexpr SwitchNetwork::Node PASS = 3;
  constexpr SwitchNetwork::Node OUT = 4;
  for (const bool outFirst : {false, true}) {
    SCOPED_TRACE(outFirst);
    SwitchNetwork net(5, SUPPLY);
    addLoad(net, OUT);
    if (outFirst) {
      net.addSwitch(PASS, OUT, PIN);
    } else {
      net.addSwitch(PASS, PIN, OUT);
    }
    net.finish();
    net.hold(PIN, false);
    net.hold(PASS, true);
    ASSERT_TRUE(net.settle());
    EXPECT_FALSE(net.level(OUT));

    net.hold(PASS, false);
    ASSERT_TRUE(net.settle());
    EXPECT_TRUE(net.level(OUT));
  }
}

/**
 * @test A released node is looked at again: held high over a closed
 *       pull-down it reads high, and released it falls to ground.
 */
TEST(SwitchNetworkTest, ReleasedNodeTakesWhatDrivesIt) {
  constexpr SwitchNetwork::Node PIN = 2;
  SwitchNetwork net(3, SUPPLY);
  net.addSwitch(SUPPLY, PIN, GROUND);
  net.finish();
  net.hold(PIN, true);
  ASSERT_TRUE(net.settle());
  EXPECT_TRUE(net.level(PIN));
  net.release(PIN);
  ASSERT_TRUE(net.settle());
  EXPECT_FALSE(net.level(PIN));
}

/**
 * @test Two floating nodes of equal capacitance and opposite levels, joined,
 *       are both low: the group is high only where its high nodes outweigh
 *       its low ones.
 */
TEST(SwitchNetworkTest, EqualSharedChargeIsLow) {
  constexpr SwitchNetwork::Node HIGH_SOURCE = 2;
  constexpr SwitchNetwork::Node LOW_SOURCE = 3;
  constexpr SwitchNetwork::Node WRITE = 4;
  constexpr SwitchNetwork::Node JOIN = 5;
  constexpr SwitchNetwork::Node WAS_HIGH = 6;
  constexpr SwitchNetwork::Node WAS_LOW = 7;
  SwitchNetwork net(8, SUPPLY);
  net.addSwitch(WRITE, HIGH_SOURCE, WAS_HIGH);
  net.addSwitch(WRITE, LOW_SOURCE, WAS_LOW);
  net.addSwitch(JOIN, WAS_HIGH, WAS_LOW);
  net.setCapacitance(WAS_HIGH, 3.0);
  net.setCapacitance(WAS_LOW, 3.0);
  net.finish();
  net.hold(JOIN, false);
  net.hold(HIGH_SOURCE, true);
  net.hold(LOW_SOURCE, false);
  net.hold(WRITE, true);
  ASSERT_TRUE(net.settle());
  net.hold(WRITE, false);
  ASSERT_TRUE(net.settle());
  ASSERT_TRUE(net.level(WAS_HIGH));
  ASSERT_FALSE(net.level(WAS_LOW));

  net.hold(JOIN, true);
  ASSERT_TRUE(net.settle());
  EXPECT_FALSE(net.level(WAS_HIGH));
  EXPECT_FALSE(net.level(WAS_LOW));
}

/**
 * @test A group is every node a closed transistor reaches, however many
 *       there are between: a level held at one end of five storage nodes in
 *       a row arrives at the other, both ways.
 */
TEST(SwitchNetworkTest, GroupReachesThroughARowOfClosedTransistors) {
  constexpr SwitchNetwork::Node PASS = 2;
  constexpr SwitchNetwork::Node FIRST = 3;
  constexpr SwitchNetwork::Node LENGTH = 5;
  SwitchNetwork net(FIRST + LENGTH, SUPPLY);
  for (SwitchNetwork::Node i = 0; i + 1 < LENGTH; ++i) {
    net.addSwitch(PASS, FIRST + i, FIRST + i + 1);
  }
  net.finish();
  net.hold(PASS, true);
  for (const bool level : {true, false, true}) {
    net.hold(FIRST, level);
    ASSERT_TRUE(net.settle());
    for (SwitchNetwork::Node i = 0; i < LENGTH; ++i) {
      EXPECT_EQ(net.level(FIRST + i), level) << "node " << i;
    }
  }
}

/**
 * @test Ground and the supply are what they are: holding either at the
 *       other level, and releasing it, changes neither its level nor what
 *       it drives or gates, and takes no evaluation.
 *
 * The inverter's load is gated by the supply, and a P-channel transistor
 * gated by ground passes the inverter's output on. A rail that took the
 * level it was held at would show at the rail, at the output and at the
 * node behind the pass transistor.
 */
TEST(SwitchNetworkTest, HoldingARailChangesNothing) {
  constexpr SwitchNetwork::Node IN = 2;
  constexpr SwitchNetwork::Node OUT = 3;
  constexpr SwitchNetwork::Node PASSED = 4;
  SwitchNetwork net(5, SUPPLY);
  addLoad(net, OUT);
  net.addSwitch(IN, OUT, GROUND);
  net.addSwitch(GROUND, OUT, PASSED, true);
  net.finish();
  const auto EXPECT_RAILS_AND_INVERTER = [&net]() {
    for (const bool in : {true, false}) {
      SCOPED_TRACE(in);
      net.hold(IN, in);
      EXPECT_TRUE(net.settle());
      EXPECT_FALSE(net.level(GROUND));
      EXPECT_TRUE(net.level(SUPPLY));
      EXPECT_EQ(net.level(OUT), !in);
      EXPECT_EQ(net.level(PASSED), !in);
    }
  };
  EXPECT_RAILS_AND_INVERTER();

  std::size_t events = net.eventCount();
  net.hold(GROUND, true);
  net.hold(SUPPLY, false);
  EXPECT_TRUE(net.settle());
  EXPECT_EQ(net.eventCount(), events);
  EXPECT_RAILS_AND_INVERTER();

  events = net.eventCount();
  net.release(GROUND);
  net.release(SUPPLY);
  EXPECT_TRUE(net.settle());
  EXPECT_EQ(net.eventCount(), events);
  EXPECT_RAILS_AND_INVERTER();
}

/** @test A cross-coupled pair takes one of its two states by itself, and can be set either way. */
TEST(SwitchNetworkTest, CrossCoupledPairTakesAState) {
  constexpr SwitchNetwork::Node Q = 2;
  constexpr SwitchNetwork::Node NOT_Q = 3;
  constexpr SwitchNetwork::Node SET = 4;
  constexpr SwitchNetwork::Node CLEAR = 5;
  SwitchNetwork net(6, SUPPLY);
  addLoad(net, Q);
  addLoad(net, NOT_Q);
  net.addSwitch(NOT_Q, Q, GROUND);
  net.addSwitch(Q, NOT_Q, GROUND);
  net.addSwitch(SET, NOT_Q, GROUND);
  net.addSwitch(CLEAR, Q, GROUND);
  net.finish();
  EXPECT_FALSE(net.everUnsettled());
  EXPECT_NE(net.level(Q), net.level(NOT_Q));

  for (const bool set : {true, false, true}) {
    net.hold(set ? SET : CLEAR, true);
    ASSERT_TRUE(net.settle());
    net.hold(set ? SET : CLEAR, false);
    ASSERT_TRUE(net.settle());
    EXPECT_EQ(net.level(Q), set);
    EXPECT_EQ(net.level(NOT_Q), !set);
  }
}

/** @test A ring of three inverters never settles, and the network says so instead of hanging. */
TEST(SwitchNetworkTest, RingOfThreeInvertersIsReportedUnsettled) {
  SwitchNetwork net(5, SUPPLY);
  for (SwitchNetwork::Node stage = 0; stage < 3; ++stage) {
    addLoad(net, 2 + stage);
    net.addSwitch(2 + (stage + 2) % 3, 2 + stage, GROUND);
  }
  net.finish();
  EXPECT_TRUE(net.everUnsettled());
}

/**
 * @test settle() with a number of evaluations makes that many and no more: one too few
 *       leaves a node waiting and says so, the exact number settles, and none at all
 *       changes nothing
 *
 * A change at the input of eight inverters is one evaluation for the input and one for
 * each stage.
 */
TEST(SwitchNetworkTest, SettleMakesExactlyTheEvaluationsItIsAllowed) {
  constexpr SwitchNetwork::Node INPUT = 2;
  constexpr SwitchNetwork::Node STAGES = 8;
  constexpr std::size_t NEEDED = STAGES + 1;
  const auto chain = [] {
    SwitchNetwork net(INPUT + 1 + STAGES, SUPPLY);
    for (SwitchNetwork::Node stage = 0; stage < STAGES; ++stage) {
      addLoad(net, INPUT + 1 + stage);
      net.addSwitch(INPUT + stage, INPUT + 1 + stage, GROUND);
    }
    net.finish();
    net.hold(INPUT, false);
    EXPECT_TRUE(net.settle());
    return net;
  };

  // The exact number: settled on the last evaluation allowed.
  SwitchNetwork exact = chain();
  ASSERT_FALSE(exact.everUnsettled());
  std::size_t before = exact.eventCount();
  exact.hold(INPUT, true);
  EXPECT_TRUE(exact.settle(NEEDED));
  EXPECT_EQ(exact.eventCount() - before, NEEDED);
  EXPECT_FALSE(exact.everUnsettled());
  EXPECT_TRUE(exact.level(INPUT + STAGES));

  // One too few: the last stage is still waiting, and one more evaluation finishes it.
  SwitchNetwork oneShort = chain();
  before = oneShort.eventCount();
  oneShort.hold(INPUT, true);
  EXPECT_FALSE(oneShort.settle(NEEDED - 1));
  EXPECT_EQ(oneShort.eventCount() - before, NEEDED - 1);
  EXPECT_TRUE(oneShort.everUnsettled());
  EXPECT_FALSE(oneShort.level(INPUT + STAGES));
  EXPECT_FALSE(oneShort.settle(0));
  EXPECT_EQ(oneShort.eventCount() - before, NEEDED - 1);
  EXPECT_TRUE(oneShort.settle(1));
  EXPECT_EQ(oneShort.eventCount() - before, NEEDED);
  EXPECT_TRUE(oneShort.level(INPUT + STAGES));

  // Nothing waiting: settled whatever the number, and nothing is evaluated.
  EXPECT_TRUE(oneShort.settle(0));
  EXPECT_TRUE(oneShort.settle());
  EXPECT_EQ(oneShort.eventCount() - before, NEEDED);
}

/**
 * @test A network that is moved goes on where it was, by construction and by assignment
 */
TEST(SwitchNetworkTest, MovedNetworkGoesOnWhereItWas) {
  constexpr SwitchNetwork::Node IN = 2;
  constexpr SwitchNetwork::Node OUT = 3;
  SwitchNetwork first(4, SUPPLY);
  addLoad(first, OUT);
  first.addSwitch(IN, OUT, GROUND);
  first.finish();
  first.hold(IN, true);
  ASSERT_TRUE(first.settle());
  ASSERT_FALSE(first.level(OUT));
  const std::size_t events = first.eventCount();

  SwitchNetwork constructed(std::move(first));
  EXPECT_FALSE(constructed.level(OUT));
  EXPECT_EQ(constructed.eventCount(), events);
  constructed.hold(IN, false);
  EXPECT_TRUE(constructed.settle());
  EXPECT_TRUE(constructed.level(OUT));

  SwitchNetwork assigned(2, SUPPLY);
  assigned = std::move(constructed);
  EXPECT_TRUE(assigned.level(OUT));
  assigned.hold(IN, true);
  EXPECT_TRUE(assigned.settle());
  EXPECT_FALSE(assigned.level(OUT));
}

/**
 * @test A network that keeps changing goes on from where it stopped at
 *       each settle(), however many times, and settles once it can.
 *
 * The ring of three inverters is evaluated through two thousand calls,
 * each of which stops at its limit of 200 evaluations per node, no more:
 * the nodes still waiting are carried to the next call. Then the
 * ring's first node is held low, which leaves nothing to chase: the second
 * is high, the third low, and the network has settled.
 */
TEST(SwitchNetworkTest, NetworkThatKeepsChangingGoesOnAndSettlesWhenItCan) {
  constexpr SwitchNetwork::Node FIRST = 2;
  SwitchNetwork net(5, SUPPLY);
  for (SwitchNetwork::Node stage = 0; stage < 3; ++stage) {
    addLoad(net, FIRST + stage);
    net.addSwitch(FIRST + (stage + 2) % 3, FIRST + stage, GROUND);
  }
  net.finish();
  constexpr std::size_t PER_CALL = SwitchNetwork::EVALUATIONS_PER_NODE * 5;
  ASSERT_EQ(PER_CALL, 1000U);
  for (int call = 0; call < 2000; ++call) {
    const std::size_t before = net.eventCount();
    ASSERT_FALSE(net.settle()) << "call " << call;
    ASSERT_EQ(net.eventCount() - before, PER_CALL) << "call " << call;
  }

  net.hold(FIRST, false);
  EXPECT_TRUE(net.settle());
  EXPECT_FALSE(net.level(FIRST));
  EXPECT_TRUE(net.level(FIRST + 1));
  EXPECT_FALSE(net.level(FIRST + 2));
  EXPECT_TRUE(net.everUnsettled());
}

/* ----------------------------- Determinism Tests ----------------------------- */

/**
 * @test The same network driven through the same sequence twice ends at
 *       the same levels after the same number of evaluations.
 *
 * A cross-coupled pair with a storage node behind a pass transistor, set,
 * cleared and strobed: nothing in the evaluation depends on anything but
 * the network and the sequence.
 */
TEST(SwitchNetworkDeterminismTest, SameSequenceGivesSameLevelsAndEvents) {
  constexpr SwitchNetwork::Node Q = 2;
  constexpr SwitchNetwork::Node NOT_Q = 3;
  constexpr SwitchNetwork::Node SET = 4;
  constexpr SwitchNetwork::Node CLEAR = 5;
  constexpr SwitchNetwork::Node STROBE = 6;
  constexpr SwitchNetwork::Node STORED = 7;
  constexpr SwitchNetwork::Node COUNT = 8;
  const auto run = [&](std::vector<bool>& levels) {
    SwitchNetwork net(COUNT, SUPPLY);
    addLoad(net, Q);
    addLoad(net, NOT_Q);
    net.addSwitch(NOT_Q, Q, GROUND);
    net.addSwitch(Q, NOT_Q, GROUND);
    net.addSwitch(CLEAR, Q, GROUND);
    net.addSwitch(SET, NOT_Q, GROUND);
    net.addSwitch(STROBE, Q, STORED);
    net.finish();
    for (const bool set : {true, false, true, true, false}) {
      net.hold(SET, set);
      net.hold(CLEAR, !set);
      net.hold(STROBE, set);
      EXPECT_TRUE(net.settle());
      net.hold(SET, false);
      net.hold(CLEAR, false);
      net.hold(STROBE, false);
      EXPECT_TRUE(net.settle());
    }
    for (SwitchNetwork::Node node = 0; node < COUNT; ++node) {
      levels.push_back(net.level(node));
    }
    return net.eventCount();
  };
  std::vector<bool> first;
  std::vector<bool> second;
  const std::size_t firstEvents = run(first);
  const std::size_t secondEvents = run(second);
  EXPECT_EQ(first, second);
  EXPECT_EQ(firstEvents, secondEvents);
  EXPECT_GT(firstEvents, 0U);
  // The last pass cleared the pair.
  EXPECT_FALSE(first[Q]);
  EXPECT_TRUE(first[NOT_Q]);
}
