/**
 * @file MosfetBsim3Charge_uTest.cpp
 * @brief Unit tests for a BSIM3 device's stored charge over a step in time: the currents
 *        into its terminals by an integration's rule, what a step leaves for the next,
 *        and their stamp.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3Charge.hpp"

#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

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
 *       after the other, on four nets of its own, with the bulk on the source, and with
 *       the source and the bulk on ground. The device moves a net by a millivolt at least.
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

  for (const Wiring& w : {Wiring{"four nets", 1, 2, 3, 4}, Wiring{"bulk on source", 1, 2, 3, 3},
                          Wiring{"source and bulk on ground", 1, 2, 0, 0}}) {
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
    stampMosfetBsim3Charge(folded, STEP);
    stampMosfetOperatingPoint(folded, ENTRIES.ties, AT[0], AT[1], AT[2], AT[3], at);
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
