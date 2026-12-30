/**
 * @file MosfetBsim3Charge_uTest.cpp
 * @brief Unit tests for a BSIM3 device's stored charge over a step in time: the currents
 *        into its terminals by an integration's rule, what a step leaves for the next,
 *        and their stamp.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3Charge.hpp"

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <set>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::devices::nonlinear::declareMosfetEntries;
using sim::electronics::devices::nonlinear::declareMosfetGateEntries;
using sim::electronics::devices::nonlinear::MosfetBsim3;
using sim::electronics::devices::nonlinear::MosfetBsim3ChargeCarried;
using sim::electronics::devices::nonlinear::mosfetBsim3ChargeCarryOn;
using sim::electronics::devices::nonlinear::mosfetBsim3ChargeHistory;
using sim::electronics::devices::nonlinear::MosfetBsim3ChargeState;
using sim::electronics::devices::nonlinear::mosfetBsim3ChargeStep;
using sim::electronics::devices::nonlinear::MosfetBsim3ChargeStep;
using sim::electronics::devices::nonlinear::MosfetBsim3Device;
using sim::electronics::devices::nonlinear::MosfetBsim3Instance;
using sim::electronics::devices::nonlinear::MosfetBsim3Model;
using sim::electronics::devices::nonlinear::MosfetBsim3Stored;
using sim::electronics::devices::nonlinear::MosfetBsim3Terminals;
using sim::electronics::devices::nonlinear::MosfetChargeRule;
using sim::electronics::devices::nonlinear::MosfetEntries;
using sim::electronics::devices::nonlinear::MosfetFoldedStamp;
using sim::electronics::devices::nonlinear::MosfetGateEntries;
using sim::electronics::devices::nonlinear::MosfetOperatingPoint;
using sim::electronics::devices::nonlinear::stampMosfetBsim3Charge;
using sim::electronics::devices::nonlinear::stampMosfetBsim3ChargeInto;
using sim::electronics::devices::nonlinear::stampMosfetFolded;
using sim::electronics::devices::nonlinear::stampMosfetOperatingPoint;

namespace {

/// Terminal voltages in the order drain, gate, source, bulk: MosfetEntries::Column's.
using Volts = std::array<double, 4>;

/// A device of a card of defaults, 1 um by 0.5 um with a diffusion at each end.
MosfetBsim3Device deviceOf(bool pChannel) {
  MosfetBsim3Model card;
  card.pChannel = pChannel;
  MosfetBsim3Instance instance;
  instance.w = 1.0e-6;
  instance.l = 0.5e-6;
  instance.ad = 0.6e-12;
  instance.as = 0.9e-12;
  instance.pd = 2.2e-6;
  instance.ps = 2.8e-6;
  MosfetBsim3Device device;
  EXPECT_TRUE(MosfetBsim3::prepare(card, instance, device));
  return device;
}

MosfetBsim3Stored storedAt(const Volts& v, const MosfetBsim3Device& device) {
  return MosfetBsim3::stored(v[0], v[1], v[2], v[3], device);
}

/// The current into a terminal by a step's linear form, at a set of voltages.
double into(const MosfetBsim3ChargeStep& step, MosfetBsim3ChargeStep::Terminal terminal,
            const Volts& v) {
  double amperes = step.amperes[terminal];
  for (std::size_t column = 0; column < v.size(); ++column) {
    amperes += step.siemens[terminal][column] * v[column];
  }
  return amperes;
}

Volts reversed(const Volts& v) { return {-v[0], -v[1], -v[2], -v[3]}; }

constexpr std::array<MosfetBsim3ChargeStep::Terminal, 3> TERMINALS = {
    MosfetBsim3ChargeStep::GATE, MosfetBsim3ChargeStep::BULK, MosfetBsim3ChargeStep::DRAIN};

double of(const MosfetBsim3Stored& stored, MosfetBsim3ChargeStep::Terminal terminal) {
  return terminal == MosfetBsim3ChargeStep::GATE
             ? stored.gate
             : (terminal == MosfetBsim3ChargeStep::BULK ? stored.bulk : stored.drain);
}

double of(const MosfetBsim3Terminals& values, MosfetBsim3ChargeStep::Terminal terminal) {
  return terminal == MosfetBsim3ChargeStep::GATE
             ? values.gate
             : (terminal == MosfetBsim3ChargeStep::BULK ? values.bulk : values.drain);
}

/// Off with the drain up, and on with the body below the source and the drain a tenth of
/// a volt up, well under the voltage at which the charge saturates.
constexpr Volts OFF = {1.0, 0.5, 0.1, -0.2};
constexpr Volts ON = {0.1, 3.0, 0.0, -0.5};

/// One over a step of 20 ps.
constexpr double WEIGHT = 5.0e10;

} // namespace

/* ----------------------------- A step ----------------------------- */

/**
 * @test At the voltages a step is linearized at, the current into each terminal is the
 *       charge the step moved onto it times the weight: the model's charge there less
 *       its charge at the step's start.
 */
TEST(MosfetBsim3ChargeTest, StepsCurrentIsTheChargeMovedTimesTheWeight) {
  const MosfetBsim3Device DEVICE = deviceOf(false);
  const MosfetBsim3Stored LAST = storedAt(OFF, DEVICE);
  const MosfetBsim3Stored NOW = storedAt(ON, DEVICE);
  const MosfetBsim3ChargeStep STEP =
      mosfetBsim3ChargeStep(LAST, NOW, ON[0], ON[1], ON[2], ON[3], DEVICE.sign, WEIGHT, {});
  for (const auto TERMINAL : TERMINALS) {
    const double MOVED = of(NOW, TERMINAL) - of(LAST, TERMINAL);
    EXPECT_GT(std::abs(MOVED), 1.0e-16) << TERMINAL;
    EXPECT_NEAR(into(STEP, TERMINAL, ON), WEIGHT * MOVED, 1.0e-12 * std::abs(WEIGHT * MOVED))
        << TERMINAL;
  }
}

/**
 * @test A P-channel device holds the negative of an N-channel one's charges at reversed
 *       voltages, so the same step with every voltage reversed draws the reversed
 *       currents; its slopes are the same.
 */
TEST(MosfetBsim3ChargeTest, PChannelStepDrawsTheReversedCurrents) {
  const MosfetBsim3Device N = deviceOf(false);
  const MosfetBsim3Device P = deviceOf(true);
  ASSERT_EQ(P.sign, -1.0);
  const Volts P_ON = reversed(ON);
  const MosfetBsim3ChargeStep OF_N = mosfetBsim3ChargeStep(storedAt(OFF, N), storedAt(ON, N), ON[0],
                                                           ON[1], ON[2], ON[3], N.sign, WEIGHT, {});
  const MosfetBsim3ChargeStep OF_P =
      mosfetBsim3ChargeStep(storedAt(reversed(OFF), P), storedAt(P_ON, P), P_ON[0], P_ON[1],
                            P_ON[2], P_ON[3], P.sign, WEIGHT, {});
  for (const auto TERMINAL : TERMINALS) {
    const double OF_N_INTO = into(OF_N, TERMINAL, ON);
    EXPECT_GT(std::abs(OF_N_INTO), 1.0e-6) << TERMINAL;
    EXPECT_NEAR(into(OF_P, TERMINAL, P_ON), -OF_N_INTO, 1.0e-12 * std::abs(OF_N_INTO)) << TERMINAL;
    for (std::size_t column = 0; column < 4; ++column) {
      EXPECT_NEAR(OF_P.siemens[TERMINAL][column], OF_N.siemens[TERMINAL][column],
                  1.0e-12 * std::abs(OF_N.siemens[TERMINAL][column]))
          << TERMINAL << ", column " << column;
    }
  }
}

/**
 * @test A step's slopes are the model's capacitances at the weight, each in its
 *       voltage's column, and with the bulk voltage minus the other three's sum.
 */
TEST(MosfetBsim3ChargeTest, StepsSlopesAreTheCapacitancesAtTheWeight) {
  const MosfetBsim3Device DEVICE = deviceOf(false);
  const MosfetBsim3Stored NOW = storedAt(ON, DEVICE);
  const MosfetBsim3ChargeStep STEP = mosfetBsim3ChargeStep(storedAt(OFF, DEVICE), NOW, ON[0], ON[1],
                                                           ON[2], ON[3], DEVICE.sign, WEIGHT, {});
  struct Row {
    MosfetBsim3ChargeStep::Terminal terminal;
    double withGate;
    double withDrain;
    double withSource;
  };
  const std::array<Row, 3> ROWS = {
      Row{MosfetBsim3ChargeStep::GATE, NOW.cgg, NOW.cgd, NOW.cgs},
      Row{MosfetBsim3ChargeStep::BULK, NOW.cbg, NOW.cbd, NOW.cbs},
      Row{MosfetBsim3ChargeStep::DRAIN, NOW.cdg, NOW.cdd, NOW.cds},
  };
  for (const Row& row : ROWS) {
    const auto& slope = STEP.siemens[row.terminal];
    EXPECT_NE(row.withGate, row.withDrain) << row.terminal;
    EXPECT_NE(row.withGate, row.withSource) << row.terminal;
    EXPECT_NE(row.withDrain, row.withSource) << row.terminal;
    EXPECT_DOUBLE_EQ(slope[MosfetEntries::COLUMN_GATE], WEIGHT * row.withGate) << row.terminal;
    EXPECT_DOUBLE_EQ(slope[MosfetEntries::COLUMN_DRAIN], WEIGHT * row.withDrain) << row.terminal;
    EXPECT_DOUBLE_EQ(slope[MosfetEntries::COLUMN_SOURCE], WEIGHT * row.withSource) << row.terminal;
    EXPECT_DOUBLE_EQ(slope[MosfetEntries::COLUMN_BULK],
                     -WEIGHT * (row.withGate + row.withDrain + row.withSource))
        << row.terminal;
  }
}

/**
 * @test A step linearized at one set of voltages gives the currents at voltages near it:
 *       with each terminal moved by 0.1 mV in turn, its linear form is within a part in
 *       a thousand of the change the model's charges give there. The bias is under the
 *       charge's saturation voltage with the body below the source, where the model's
 *       capacitances are the slopes of its charges with all four voltages.
 */
TEST(MosfetBsim3ChargeTest, StepsLinearFormFollowsTheChargesNearby) {
  const MosfetBsim3Device DEVICE = deviceOf(false);
  const MosfetBsim3Stored LAST = storedAt(OFF, DEVICE);
  const MosfetBsim3ChargeStep STEP = mosfetBsim3ChargeStep(LAST, storedAt(ON, DEVICE), ON[0], ON[1],
                                                           ON[2], ON[3], DEVICE.sign, WEIGHT, {});
  constexpr double MOVE = 1.0e-4;
  for (std::size_t moved = 0; moved < 4; ++moved) {
    Volts near = ON;
    near[moved] += MOVE;
    const MosfetBsim3Stored THERE = storedAt(near, DEVICE);
    for (const auto TERMINAL : TERMINALS) {
      const double CHANGE = WEIGHT * (of(THERE, TERMINAL) - of(storedAt(ON, DEVICE), TERMINAL));
      const double BY_THE_FORM = into(STEP, TERMINAL, near) - into(STEP, TERMINAL, ON);
      EXPECT_NEAR(BY_THE_FORM, CHANGE, 1.0e-3 * std::abs(CHANGE) + 1.0e-12)
          << "terminal " << TERMINAL << ", voltage " << moved;
    }
  }
}

/**
 * @test The charges along the line through what a device stored at one set of voltages
 *       are those a step's currents are of. At voltages off by tens of millivolts, each
 *       terminal by its own amount, the step linearized at the first set draws the weight
 *       of the charge along the line there less the charge at the step's start. At the
 *       line's own voltages the charges are what was stored there, and the capacitances
 *       are as they were anywhere along it. A P-channel device's are those of its
 *       polarity.
 */
TEST(MosfetBsim3ChargeTest, ChargesAlongALineAreThoseTheStepsCurrentsAreOf) {
  using sim::electronics::devices::nonlinear::mosfetBsim3StoredAlong;
  for (const bool P_CHANNEL : {false, true}) {
    const MosfetBsim3Device DEVICE = deviceOf(P_CHANNEL);
    const Volts FROM = P_CHANNEL ? reversed(OFF) : OFF;
    const Volts AT = P_CHANNEL ? reversed(ON) : ON;
    const Volts THERE = {AT[0] + 0.10, AT[1] - 0.07, AT[2] + 0.04, AT[3] - 0.02};
    const MosfetBsim3Stored LAST = storedAt(FROM, DEVICE);
    const MosfetBsim3Stored NOW = storedAt(AT, DEVICE);
    const MosfetBsim3ChargeStep STEP =
        mosfetBsim3ChargeStep(LAST, NOW, AT[0], AT[1], AT[2], AT[3], DEVICE.sign, WEIGHT, {});
    const MosfetBsim3Stored ALONG = mosfetBsim3StoredAlong(
        NOW, AT[0], AT[1], AT[2], AT[3], THERE[0], THERE[1], THERE[2], THERE[3], DEVICE.sign);
    const MosfetBsim3Stored SAME = mosfetBsim3StoredAlong(NOW, AT[0], AT[1], AT[2], AT[3], AT[0],
                                                          AT[1], AT[2], AT[3], DEVICE.sign);
    for (const auto TERMINAL : TERMINALS) {
      SCOPED_TRACE(testing::Message() << "P-channel " << P_CHANNEL << ", terminal " << TERMINAL);
      const double MOVED = DEVICE.sign * WEIGHT * (of(ALONG, TERMINAL) - of(LAST, TERMINAL));
      EXPECT_NEAR(into(STEP, TERMINAL, THERE), MOVED, 1.0e-9 * std::abs(MOVED) + 1.0e-14);
      EXPECT_GT(std::abs(of(ALONG, TERMINAL) - of(NOW, TERMINAL)), 1.0e-18)
          << "the line leaves where it started";
      EXPECT_EQ(of(SAME, TERMINAL), of(NOW, TERMINAL));
    }
    EXPECT_EQ(ALONG.cgg, NOW.cgg);
    EXPECT_EQ(ALONG.cdd, NOW.cdd);
    EXPECT_EQ(ALONG.cbs, NOW.cbs);
  }
}

/* ----------------------------- A step by a rule ----------------------------- */

/**
 * @test A device's history is minus the rule's weights of the charge the step before
 *       moved and of the current at the step's start, terminal by terminal. By backward
 *       Euler it is nothing.
 */
TEST(MosfetBsim3ChargeTest, HistoryIsTheRulesWeightsOfWhatMovedAndWhatFlowed) {
  MosfetBsim3ChargeCarried carried;
  carried.moved = {1.0e-15, -2.0e-15, 3.0e-15};
  carried.amperes = {4.0e-6, 5.0e-6, -6.0e-6};
  const MosfetChargeRule RULE{7.0e10, 2.0e10, 0.5};
  const MosfetBsim3Terminals HISTORY = mosfetBsim3ChargeHistory(carried, RULE);
  EXPECT_DOUBLE_EQ(HISTORY.gate, -(2.0e10 * 1.0e-15 + 0.5 * 4.0e-6));
  EXPECT_DOUBLE_EQ(HISTORY.bulk, -(2.0e10 * -2.0e-15 + 0.5 * 5.0e-6));
  EXPECT_DOUBLE_EQ(HISTORY.drain, -(2.0e10 * 3.0e-15 + 0.5 * -6.0e-6));

  const MosfetBsim3Terminals EULER = mosfetBsim3ChargeHistory(carried, {5.0e10, 0.0, 0.0});
  EXPECT_EQ(EULER.gate, 0.0);
  EXPECT_EQ(EULER.bulk, 0.0);
  EXPECT_EQ(EULER.drain, 0.0);
}

/**
 * @test A step adds the device's history to each terminal's current and leaves the
 *       slopes as they are.
 */
TEST(MosfetBsim3ChargeTest, StepAddsTheHistoryToEachTerminalsCurrent) {
  const MosfetBsim3Device DEVICE = deviceOf(false);
  const MosfetBsim3Stored LAST = storedAt(OFF, DEVICE);
  const MosfetBsim3Stored NOW = storedAt(ON, DEVICE);
  const MosfetBsim3Terminals HISTORY{1.5e-6, -2.5e-6, 4.0e-6};
  const MosfetBsim3ChargeStep PLAIN =
      mosfetBsim3ChargeStep(LAST, NOW, ON[0], ON[1], ON[2], ON[3], DEVICE.sign, WEIGHT, {});
  const MosfetBsim3ChargeStep HELD =
      mosfetBsim3ChargeStep(LAST, NOW, ON[0], ON[1], ON[2], ON[3], DEVICE.sign, WEIGHT, HISTORY);
  for (const auto TERMINAL : TERMINALS) {
    EXPECT_NEAR(into(HELD, TERMINAL, ON) - into(PLAIN, TERMINAL, ON), of(HISTORY, TERMINAL),
                1.0e-15)
        << TERMINAL;
    EXPECT_EQ(HELD.siemens[TERMINAL], PLAIN.siemens[TERMINAL]) << TERMINAL;
  }
}

/**
 * @test Carried on over a solved step, a device is where the step ended, and it keeps
 *       the charge the step moved onto each terminal and the current into each at the
 *       step's end, which is the step's own current there. A P-channel device's are
 *       those of its polarity.
 */
TEST(MosfetBsim3ChargeTest, CarriedOnIsWhatTheStepMovedAndItsCurrentAtTheEnd) {
  for (const bool P_CHANNEL : {false, true}) {
    const MosfetBsim3Device DEVICE = deviceOf(P_CHANNEL);
    const Volts FROM = P_CHANNEL ? reversed(OFF) : OFF;
    const Volts TO = P_CHANNEL ? reversed(ON) : ON;
    const MosfetBsim3Stored START = storedAt(FROM, DEVICE);
    const MosfetBsim3Stored END = storedAt(TO, DEVICE);
    const MosfetBsim3Terminals HISTORY{1.5e-6, -2.5e-6, 4.0e-6};
    MosfetBsim3ChargeState state{FROM[0], FROM[1], FROM[2], FROM[3], START};
    MosfetBsim3ChargeCarried carried;
    mosfetBsim3ChargeCarryOn(state, carried, END, TO[0], TO[1], TO[2], TO[3], DEVICE.sign, WEIGHT,
                             HISTORY);
    EXPECT_EQ(state.vd, TO[0]);
    EXPECT_EQ(state.vg, TO[1]);
    EXPECT_EQ(state.vs, TO[2]);
    EXPECT_EQ(state.vb, TO[3]);
    const MosfetBsim3ChargeStep STEP =
        mosfetBsim3ChargeStep(START, END, TO[0], TO[1], TO[2], TO[3], DEVICE.sign, WEIGHT, HISTORY);
    for (const auto TERMINAL : TERMINALS) {
      SCOPED_TRACE(testing::Message() << "P-channel " << P_CHANNEL << ", terminal " << TERMINAL);
      EXPECT_EQ(of(state.stored, TERMINAL), of(END, TERMINAL));
      const double MOVED = DEVICE.sign * (of(END, TERMINAL) - of(START, TERMINAL));
      EXPECT_GT(std::abs(MOVED), 1.0e-16);
      EXPECT_DOUBLE_EQ(of(carried.moved, TERMINAL), MOVED);
      EXPECT_DOUBLE_EQ(of(carried.amperes, TERMINAL), WEIGHT * MOVED + of(HISTORY, TERMINAL));
      EXPECT_NEAR(into(STEP, TERMINAL, TO), of(carried.amperes, TERMINAL),
                  1.0e-12 * std::abs(of(carried.amperes, TERMINAL)));
    }
  }
}

/**
 * @test By the trapezoidal rule the currents at the ends of each step average to the
 *       charge the step moved over its length, so over three steps of unequal length
 *       from rest the currents' trapezoids sum to the change of each terminal's charge.
 */
TEST(MosfetBsim3ChargeTest, TrapezoidalStepsSumToTheChargesChange) {
  const MosfetBsim3Device DEVICE = deviceOf(false);
  const std::array<Volts, 4> PATH = {OFF, Volts{0.8, 1.6, 0.05, -0.3}, Volts{0.5, 2.4, 0.0, -0.4},
                                     ON};
  const std::array<double, 3> SECONDS = {20.0e-12, 35.0e-12, 10.0e-12};
  MosfetBsim3ChargeState state{PATH[0][0], PATH[0][1], PATH[0][2], PATH[0][3],
                               storedAt(PATH[0], DEVICE)};
  MosfetBsim3ChargeCarried carried;
  MosfetBsim3Terminals sum;
  for (std::size_t step = 0; step < SECONDS.size(); ++step) {
    const MosfetChargeRule RULE{2.0 / SECONDS[step], 0.0, 1.0};
    const MosfetBsim3Terminals HISTORY = mosfetBsim3ChargeHistory(carried, RULE);
    const MosfetBsim3Terminals BEFORE = carried.amperes;
    const Volts& to = PATH[step + 1];
    mosfetBsim3ChargeCarryOn(state, carried, storedAt(to, DEVICE), to[0], to[1], to[2], to[3],
                             DEVICE.sign, RULE.now, HISTORY);
    sum.gate += 0.5 * SECONDS[step] * (BEFORE.gate + carried.amperes.gate);
    sum.bulk += 0.5 * SECONDS[step] * (BEFORE.bulk + carried.amperes.bulk);
    sum.drain += 0.5 * SECONDS[step] * (BEFORE.drain + carried.amperes.drain);
  }
  const MosfetBsim3Stored START = storedAt(OFF, DEVICE);
  const MosfetBsim3Stored END = storedAt(ON, DEVICE);
  for (const auto TERMINAL : TERMINALS) {
    const double CHANGE = of(END, TERMINAL) - of(START, TERMINAL);
    EXPECT_NEAR(of(sum, TERMINAL), CHANGE, 1.0e-12 * std::abs(CHANGE)) << TERMINAL;
  }
}

/* ----------------------------- Stamping ----------------------------- */

namespace {

/// A step with a value of its own in every place.
MosfetBsim3ChargeStep distinctStep() {
  MosfetBsim3ChargeStep step;
  double value = 1.0e-3;
  for (const auto TERMINAL : TERMINALS) {
    for (std::size_t column = 0; column < 4; ++column) {
      step.siemens[TERMINAL][column] = value;
      value = -1.3 * value + 2.0e-4;
    }
  }
  step.amperes = {2.0e-4, -5.0e-4, 1.1e-3};
  return step;
}

} // namespace

/**
 * @test Stamped between four held nets, a step carries into the gate, the bulk and the
 *       drain what its linear form gives at the nets' voltages, and out of the source
 *       their sum.
 */
TEST(MosfetBsim3ChargeTest, StampCarriesEachTerminalsCurrentAndReturnsThemByTheSource) {
  constexpr NetID DRAIN = 1;
  constexpr NetID GATE = 2;
  constexpr NetID SOURCE = 3;
  constexpr NetID BULK = 4;
  const std::array<double, 5> HELD = {0.0, 4.0, 2.8, 0.8, 0.3};
  const MosfetBsim3ChargeStep STEP = distinctStep();

  MnaSystemSparse mna(5);
  const MosfetEntries ENTRIES = declareMosfetEntries(mna, DRAIN, GATE, SOURCE, BULK);
  const MosfetGateEntries GATE_ROW = declareMosfetGateEntries(mna, DRAIN, GATE, SOURCE, BULK);
  stampMosfetBsim3Charge(mna, ENTRIES, GATE_ROW, DRAIN, GATE, SOURCE, BULK, STEP);
  for (const NetID NET : {DRAIN, GATE, SOURCE, BULK}) {
    mna.addVoltageSource(NET, 0, HELD[NET]);
  }
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success);
  ASSERT_EQ(RESULT.branchCurrents.size(), 4U);
  // What each source feeds into its terminal of the device.
  const auto INTO = [&RESULT](NetID net) { return -RESULT.branchCurrents[net - 1]; };

  const Volts AT = {HELD[DRAIN], HELD[GATE], HELD[SOURCE], HELD[BULK]};
  const double OF_GATE = into(STEP, MosfetBsim3ChargeStep::GATE, AT);
  const double OF_BULK = into(STEP, MosfetBsim3ChargeStep::BULK, AT);
  const double OF_DRAIN = into(STEP, MosfetBsim3ChargeStep::DRAIN, AT);
  EXPECT_NEAR(INTO(GATE), OF_GATE, 1e-14);
  EXPECT_NEAR(INTO(BULK), OF_BULK, 1e-14);
  EXPECT_NEAR(INTO(DRAIN), OF_DRAIN, 1e-14);
  EXPECT_NEAR(INTO(SOURCE), -(OF_GATE + OF_BULK + OF_DRAIN), 1e-14);
  EXPECT_GT(std::abs(OF_GATE - OF_BULK), 1e-4);
  EXPECT_GT(std::abs(OF_GATE - OF_DRAIN), 1e-4);
  EXPECT_GT(std::abs(OF_BULK - OF_DRAIN), 1e-4);
}

/**
 * @test A folded stamp of a BSIM3 device added to a system is the stamps it sums: a step's
 *       terminal currents and the device's linearization, summed and added through
 *       stampMosfetFolded(), solve to the nets of a system the two were stamped into one
 *       after the other, on four nets of its own, with the bulk on the source, with the
 *       source and the bulk on ground, and with the gate on the drain. The device moves
 *       a net by a millivolt at least.
 */
TEST(MosfetBsim3ChargeTest, FoldedStampSolvesLikeTheStampsItSums) {
  struct Wiring {
    const char* name;
    NetID drain;
    NetID gate;
    NetID source;
    NetID bulk;
  };
  constexpr NetID SUPPLY = 5;
  const auto LOAD = [](MnaSystemSparse& mna) {
    mna.addVoltageSource(SUPPLY, 0, 5.0);
    mna.addConductance(SUPPLY, 1, 1.0e-3);
    mna.addConductance(SUPPLY, 2, 2.0e-3);
    mna.addConductance(1, 0, 5.0e-4);
    mna.addConductance(2, 3, 1.0e-3);
    mna.addConductance(3, 0, 2.0e-3);
    mna.addConductance(4, 0, 1.0e-3);
    mna.addConductance(4, SUPPLY, 3.0e-4);
  };
  const MosfetBsim3ChargeStep STEP = distinctStep();
  MosfetOperatingPoint at;
  at.channel.id = 2.0e-4;
  at.channel.gm = 3.0e-3;
  at.channel.gds = 5.0e-4;
  at.channel.gmbs = 7.0e-4;
  at.channel.isub = 1.0e-5;
  at.channel.gsubGate = 2.0e-4;
  at.channel.gsubDrain = 3.0e-4;
  at.channel.gsubBulk = 1.0e-4;
  at.ibs = -1.0e-6;
  at.gbs = 2.0e-4;
  at.ibd = -3.0e-6;
  at.gbd = 4.0e-4;
  const Volts AT = {1.5, 2.0, 0.2, -0.1};

  for (const Wiring& w :
       {Wiring{"four nets", 1, 2, 3, 4}, Wiring{"bulk on source", 1, 2, 3, 3},
        Wiring{"source and bulk on ground", 1, 2, 0, 0}, Wiring{"gate on drain", 2, 2, 3, 4},
        Wiring{"gate on drain and bulk on source", 1, 1, 3, 3}}) {
    SCOPED_TRACE(w.name);
    MnaSystemSparse alone(6);
    LOAD(alone);
    ASSERT_TRUE(alone.factorize());
    const auto ALONE = alone.solve();
    ASSERT_TRUE(ALONE.success);

    MnaSystemSparse apart(6);
    const MosfetEntries APART_ENTRIES =
        declareMosfetEntries(apart, w.drain, w.gate, w.source, w.bulk);
    const MosfetGateEntries APART_GATE =
        declareMosfetGateEntries(apart, w.drain, w.gate, w.source, w.bulk);
    LOAD(apart);
    stampMosfetBsim3Charge(apart, APART_ENTRIES, APART_GATE, w.drain, w.gate, w.source, w.bulk,
                           STEP);
    stampMosfetOperatingPoint(apart, APART_ENTRIES, w.drain, w.source, w.bulk, AT[0], AT[1], AT[2],
                              AT[3], at);
    ASSERT_TRUE(apart.factorize());
    const auto APART = apart.solve();
    ASSERT_TRUE(APART.success);

    MnaSystemSparse summed(6);
    const MosfetEntries ENTRIES = declareMosfetEntries(summed, w.drain, w.gate, w.source, w.bulk);
    const MosfetGateEntries GATE_ROW =
        declareMosfetGateEntries(summed, w.drain, w.gate, w.source, w.bulk);
    LOAD(summed);
    MosfetFoldedStamp folded;
    stampMosfetOperatingPoint(folded, ENTRIES.ties, AT[0], AT[1], AT[2], AT[3], at);
    stampMosfetBsim3Charge(folded, ENTRIES.ties, STEP);
    stampMosfetFolded(summed, ENTRIES, GATE_ROW, w.drain, w.gate, w.source, w.bulk, folded);
    ASSERT_TRUE(summed.factorize());
    const auto SUMMED = summed.solve();
    ASSERT_TRUE(SUMMED.success);

    double moved = 0.0;
    for (NetID net = 1; net <= SUPPLY; ++net) {
      EXPECT_NEAR(SUMMED.nodeVoltages[net], APART.nodeVoltages[net],
                  1.0e-12 * std::abs(APART.nodeVoltages[net]) + 1.0e-15)
          << "net " << net;
      moved = std::max(moved, std::abs(APART.nodeVoltages[net] - ALONE.nodeVoltages[net]));
    }
    EXPECT_GT(moved, 1.0e-3);
  }
}

/**
 * @test With its source and bulk on ground a device stamps as it does anywhere: the gate
 *       and the drain take what the step's linear form gives with those two at zero.
 */
TEST(MosfetBsim3ChargeTest, StampWithSourceAndBulkOnGroundCarriesTheOtherTwo) {
  constexpr NetID DRAIN = 1;
  constexpr NetID GATE = 2;
  constexpr NetID GROUND = 0;
  const MosfetBsim3ChargeStep STEP = distinctStep();

  MnaSystemSparse mna(3);
  const MosfetEntries ENTRIES = declareMosfetEntries(mna, DRAIN, GATE, GROUND, GROUND);
  const MosfetGateEntries GATE_ROW = declareMosfetGateEntries(mna, DRAIN, GATE, GROUND, GROUND);
  stampMosfetBsim3Charge(mna, ENTRIES, GATE_ROW, DRAIN, GATE, GROUND, GROUND, STEP);
  mna.addVoltageSource(DRAIN, 0, 1.7);
  mna.addVoltageSource(GATE, 0, -0.6);
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success);
  ASSERT_EQ(RESULT.branchCurrents.size(), 2U);
  const Volts AT = {1.7, -0.6, 0.0, 0.0};
  EXPECT_NEAR(-RESULT.branchCurrents[0], into(STEP, MosfetBsim3ChargeStep::DRAIN, AT), 1e-14);
  EXPECT_NEAR(-RESULT.branchCurrents[1], into(STEP, MosfetBsim3ChargeStep::GATE, AT), 1e-14);
}

/* ----------------------------- Terminals on one net ----------------------------- */

namespace {

/// The row a step holds for a terminal, by MosfetEntries::Column; none for the source.
constexpr int NO_ROW = -1;
constexpr int rowOf(std::size_t terminal) {
  switch (terminal) {
  case MosfetEntries::COLUMN_GATE:
    return MosfetBsim3ChargeStep::GATE;
  case MosfetEntries::COLUMN_BULK:
    return MosfetBsim3ChargeStep::BULK;
  case MosfetEntries::COLUMN_DRAIN:
    return MosfetBsim3ChargeStep::DRAIN;
  default:
    return NO_ROW;
  }
}

/// A step that is one branch between two terminals: into the first and out of the
/// second, siemens times the voltage from the first to the second, plus amperes.
MosfetBsim3ChargeStep branchStep(std::size_t from, std::size_t to, double siemens, double amperes) {
  MosfetBsim3ChargeStep step;
  if (rowOf(from) != NO_ROW) {
    const auto ROW = static_cast<std::size_t>(rowOf(from));
    step.siemens[ROW][from] = siemens;
    step.siemens[ROW][to] = -siemens;
    step.amperes[ROW] = amperes;
  }
  if (rowOf(to) != NO_ROW) {
    const auto ROW = static_cast<std::size_t>(rowOf(to));
    step.siemens[ROW][from] = -siemens;
    step.siemens[ROW][to] = siemens;
    step.amperes[ROW] = -amperes;
  }
  return step;
}

/// A step with a value of its own in every place a step is free in: each current's
/// slope with the bulk voltage is minus its other three, as mosfetBsim3ChargeStep() has it.
MosfetBsim3ChargeStep freeStep() {
  MosfetBsim3ChargeStep step = distinctStep();
  for (const auto TERMINAL : TERMINALS) {
    step.siemens[TERMINAL][MosfetEntries::COLUMN_BULK] =
        -(step.siemens[TERMINAL][MosfetEntries::COLUMN_DRAIN] +
          step.siemens[TERMINAL][MosfetEntries::COLUMN_GATE] +
          step.siemens[TERMINAL][MosfetEntries::COLUMN_SOURCE]);
  }
  return step;
}

/// How a step reaches a system.
enum class Route { NOTHING, DIRECT, FOLDED };

/// Nets 1 to 3 each with a load to ground and the current that puts a volt across it,
/// and a device's step between four of the nets by a route. The three nets' voltages.
std::array<double, 3> loadedSolve(const std::array<NetID, 4>& nets, double load,
                                  const MosfetBsim3ChargeStep& step, Route route) {
  MnaSystemSparse mna(4);
  const MosfetEntries ENTRIES = declareMosfetEntries(mna, nets[0], nets[1], nets[2], nets[3]);
  const MosfetGateEntries GATE_ROW =
      declareMosfetGateEntries(mna, nets[0], nets[1], nets[2], nets[3]);
  for (NetID net = 1; net < 4; ++net) {
    mna.addConductance(mna.declareConductance(net, 0), load);
    mna.addCurrentInto(net, load);
  }
  if (route == Route::DIRECT) {
    stampMosfetBsim3Charge(mna, ENTRIES, GATE_ROW, nets[0], nets[1], nets[2], nets[3], step);
  } else if (route == Route::FOLDED) {
    MosfetFoldedStamp folded;
    stampMosfetBsim3Charge(folded, ENTRIES.ties, step);
    stampMosfetFolded(mna, ENTRIES, GATE_ROW, nets[0], nets[1], nets[2], nets[3], folded);
  }
  if (!mna.factorize()) {
    ADD_FAILURE() << "not factorized";
    return {};
  }
  const auto RESULT = mna.solve();
  if (!RESULT.success || RESULT.nodeVoltages.size() < 4) {
    ADD_FAILURE() << "not solved";
    return {};
  }
  return {RESULT.nodeVoltages[1], RESULT.nodeVoltages[2], RESULT.nodeVoltages[3]};
}

} // namespace

/**
 * @test A current between two terminals on one net adds nothing to a system. Beside a
 *       picosiemens and a picoampere on each net, a branch of 100 S and of 16384 S
 *       with 3 A between each pair of terminals, the pair on one net, leaves every net
 *       at the volt its load gives it, bit for bit, through the entries and folded.
 */
TEST(MosfetBsim3ChargeTest, CurrentBetweenTerminalsOnOneNetAddsNothing) {
  struct Tie {
    const char* name;
    std::array<NetID, 4> nets; // Drain, gate, source, bulk.
    std::size_t from;
    std::size_t to;
  };
  constexpr std::size_t D = MosfetEntries::COLUMN_DRAIN;
  constexpr std::size_t G = MosfetEntries::COLUMN_GATE;
  constexpr std::size_t S = MosfetEntries::COLUMN_SOURCE;
  constexpr std::size_t B = MosfetEntries::COLUMN_BULK;
  constexpr double LOAD = 1.0e-12;
  for (const Tie& tie :
       {Tie{"gate on source, drain and bulk on ground", {0, 1, 1, 0}, G, S},
        Tie{"gate on drain", {2, 2, 1, 3}, G, D}, Tie{"gate on bulk", {1, 2, 3, 2}, G, B},
        Tie{"bulk on source", {1, 3, 2, 2}, B, S}, Tie{"drain on source", {2, 1, 2, 3}, D, S},
        Tie{"drain on bulk", {2, 1, 3, 2}, D, B},
        Tie{"every terminal on one net", {2, 2, 2, 2}, G, D}}) {
    SCOPED_TRACE(tie.name);
    const auto WITHOUT = loadedSolve(tie.nets, LOAD, {}, Route::NOTHING);
    for (const double SIEMENS : {100.0, 16384.0}) {
      const MosfetBsim3ChargeStep STEP = branchStep(tie.from, tie.to, SIEMENS, 3.0);
      for (const Route ROUTE : {Route::DIRECT, Route::FOLDED}) {
        SCOPED_TRACE(ROUTE == Route::DIRECT ? "through the entries" : "folded");
        const auto WITH = loadedSolve(tie.nets, LOAD, STEP, ROUTE);
        for (std::size_t k = 0; k < 3; ++k) {
          EXPECT_EQ(WITH[k], WITHOUT[k]) << SIEMENS << " S, net " << k + 1;
          EXPECT_DOUBLE_EQ(WITHOUT[k], 1.0);
        }
      }
    }
  }

  // Every term of a step, a million times its size, with every terminal on one net.
  MosfetBsim3ChargeStep large = freeStep();
  for (const auto TERMINAL : TERMINALS) {
    for (double& siemens : large.siemens[TERMINAL]) {
      siemens *= 1.0e9;
    }
    large.amperes[TERMINAL] *= 1.0e6;
  }
  for (const Route ROUTE : {Route::DIRECT, Route::FOLDED}) {
    const auto WITH = loadedSolve({2, 2, 2, 2}, LOAD, large, ROUTE);
    for (std::size_t k = 0; k < 3; ++k) {
      EXPECT_DOUBLE_EQ(WITH[k], 1.0) << "net " << k + 1;
    }
  }
}

/**
 * @test A step stamped with terminals on shared nets solves like the same step on four
 *       nets of its own that ideal sources tie to those nets: through the entries and
 *       folded, with one pair, two pairs and three terminals on a net and with
 *       terminals on ground. In each the device moves a net by a millivolt at least.
 */
TEST(MosfetBsim3ChargeTest, StepOnSharedNetsSolvesLikeTheDeviceTiedThere) {
  struct Wiring {
    const char* name;
    std::array<NetID, 4> nets; // Drain, gate, source, bulk.
  };
  const auto LOAD = [](auto& mna) {
    mna.addVoltageSource(1, 0, 5.0);
    mna.addConductance(1, 2, 1.0e-3);
    mna.addConductance(2, 3, 2.0e-3);
    mna.addConductance(3, 0, 5.0e-4);
  };
  const MosfetBsim3ChargeStep STEP = freeStep();

  MnaSystem alone(4);
  LOAD(alone);
  const auto ALONE = alone.solve();
  ASSERT_TRUE(ALONE.success);

  for (const Wiring& w :
       {Wiring{"bulk on source", {2, 1, 3, 3}},
        Wiring{"bulk on source, drain on the supply", {1, 2, 3, 3}},
        Wiring{"gate on drain, source and bulk on ground", {2, 2, 0, 0}},
        Wiring{"gate on source", {2, 3, 3, 1}}, Wiring{"gate on drain", {2, 2, 3, 1}},
        Wiring{"drain on source", {2, 1, 2, 3}}, Wiring{"bulk on drain", {2, 1, 3, 2}},
        Wiring{"gate on bulk", {1, 2, 3, 2}},
        Wiring{"gate on drain and bulk on source", {2, 2, 3, 3}},
        Wiring{"gate, source and bulk on one net", {2, 3, 3, 3}},
        Wiring{"drain, gate and bulk on one net", {2, 2, 3, 2}},
        Wiring{"drain on ground", {0, 1, 2, 3}}}) {
    SCOPED_TRACE(w.name);
    // The device on nets 4 to 7 of its own, each current written out as what its
    // slopes and its constant say, and the four nets tied to where the wiring puts them.
    MnaSystem tied(8);
    LOAD(tied);
    constexpr NetID OWN_SOURCE = 4 + MosfetEntries::COLUMN_SOURCE;
    for (const auto TERMINAL : TERMINALS) {
      const NetID OWN =
          TERMINAL == MosfetBsim3ChargeStep::GATE
              ? 4 + MosfetEntries::COLUMN_GATE
              : (TERMINAL == MosfetBsim3ChargeStep::BULK ? 4 + MosfetEntries::COLUMN_BULK
                                                         : 4 + MosfetEntries::COLUMN_DRAIN);
      for (std::size_t column = 0; column < 4; ++column) {
        tied.addTransconductance(OWN, OWN_SOURCE, static_cast<NetID>(4 + column), 0,
                                 STEP.siemens[TERMINAL][column]);
      }
      tied.addCurrent(OWN, OWN_SOURCE, -STEP.amperes[TERMINAL]);
    }
    for (std::size_t terminal = 0; terminal < 4; ++terminal) {
      tied.addVoltageSource(static_cast<NetID>(4 + terminal), w.nets[terminal], 0.0);
    }
    const auto TIED = tied.solve();
    ASSERT_TRUE(TIED.success);

    double moved = 0.0;
    for (const Route ROUTE : {Route::DIRECT, Route::FOLDED}) {
      SCOPED_TRACE(ROUTE == Route::DIRECT ? "through the entries" : "folded");
      MnaSystemSparse mna(4);
      const MosfetEntries ENTRIES =
          declareMosfetEntries(mna, w.nets[0], w.nets[1], w.nets[2], w.nets[3]);
      const MosfetGateEntries GATE_ROW =
          declareMosfetGateEntries(mna, w.nets[0], w.nets[1], w.nets[2], w.nets[3]);
      LOAD(mna);
      if (ROUTE == Route::DIRECT) {
        stampMosfetBsim3Charge(mna, ENTRIES, GATE_ROW, w.nets[0], w.nets[1], w.nets[2], w.nets[3],
                               STEP);
      } else {
        MosfetFoldedStamp folded;
        stampMosfetBsim3Charge(folded, ENTRIES.ties, STEP);
        stampMosfetFolded(mna, ENTRIES, GATE_ROW, w.nets[0], w.nets[1], w.nets[2], w.nets[3],
                          folded);
      }
      ASSERT_TRUE(mna.factorize());
      const auto RESULT = mna.solve();
      ASSERT_TRUE(RESULT.success);
      for (std::size_t net = 1; net < 4; ++net) {
        EXPECT_NEAR(RESULT.nodeVoltages[net], TIED.nodeVoltages[net],
                    1.0e-9 * std::abs(TIED.nodeVoltages[net]) + 1.0e-12)
            << "net " << net;
        moved = std::max(moved, std::abs(RESULT.nodeVoltages[net] - ALONE.nodeVoltages[net]));
      }
    }
    EXPECT_GT(moved, 1.0e-3);
  }
}

/** A system that keeps what a stamp writes to it. */
struct Written {
  struct Current {
    NetID from;
    NetID to;
  };
  std::vector<MnaSystemSparse::EntryId> entries;
  std::vector<Current> currents;

  void addToEntry(MnaSystemSparse::EntryId entry, double /*value*/) { entries.push_back(entry); }
  void addCurrent(NetID from, NetID to, double /*amperes*/) { currents.push_back({from, to}); }
};

/**
 * @test A device with terminals on shared nets writes one value for each pair of its
 *       nets, each to an entry of its own, and one current from each net that does not
 *       hold the source to the one that does: none from a net to itself.
 */
TEST(MosfetBsim3ChargeTest, StepOnSharedNetsIsWrittenOnceForEachPairOfNets) {
  struct Wiring {
    const char* name;
    std::array<NetID, 4> nets; // Drain, gate, source, bulk.
  };
  const MosfetBsim3ChargeStep STEP = freeStep();

  for (const Wiring& w :
       {Wiring{"bulk on source", {2, 1, 3, 3}}, Wiring{"gate on source", {2, 3, 3, 1}},
        Wiring{"gate on drain", {2, 2, 3, 1}}, Wiring{"drain on source", {2, 1, 2, 3}},
        Wiring{"bulk on drain", {2, 1, 3, 2}}, Wiring{"gate on bulk", {1, 2, 3, 2}},
        Wiring{"gate on drain and bulk on source", {2, 2, 3, 3}},
        Wiring{"gate, source and bulk on one net", {2, 3, 3, 3}},
        Wiring{"drain, gate and bulk on one net", {2, 2, 3, 2}},
        Wiring{"every terminal on one net", {2, 2, 2, 2}}}) {
    SCOPED_TRACE(w.name);
    MnaSystemSparse mna(4);
    const MosfetEntries ENTRIES =
        declareMosfetEntries(mna, w.nets[0], w.nets[1], w.nets[2], w.nets[3]);
    const MosfetGateEntries GATE_ROW =
        declareMosfetGateEntries(mna, w.nets[0], w.nets[1], w.nets[2], w.nets[3]);
    const std::size_t NETS = std::set<NetID>(w.nets.begin(), w.nets.end()).size();
    const NetID SOURCE_NET = w.nets[MosfetEntries::COLUMN_SOURCE];

    Written written;
    stampMosfetBsim3ChargeInto(written, ENTRIES, GATE_ROW, ENTRIES.ties, w.nets[0], w.nets[1],
                               w.nets[2], w.nets[3], STEP);

    EXPECT_EQ(written.entries.size(), NETS * NETS);
    EXPECT_EQ(
        std::set<MnaSystemSparse::EntryId>(written.entries.begin(), written.entries.end()).size(),
        NETS * NETS);
    ASSERT_EQ(written.currents.size(), NETS - 1);
    std::set<NetID> left;
    for (const Written::Current& current : written.currents) {
      EXPECT_EQ(current.to, SOURCE_NET);
      EXPECT_NE(current.from, SOURCE_NET);
      left.insert(current.from);
    }
    EXPECT_EQ(left.size(), NETS - 1);
  }
}
