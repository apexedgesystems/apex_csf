/**
 * @file MosfetOperatingPoint_uTest.cpp
 * @brief Unit tests for the sparse stamp of a MOSFET operating point.
 *
 * The operating points are written out here with every term present: a
 * channel with its three conductances, a substrate current with its three,
 * and both junctions. The references are the model's terminal currents at
 * the point (drainCurrent(), bulkCurrent(), no gate current) and the dense
 * stamp of the same point away from it.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetCharge.hpp"
#include "src/sim/electronics/devices/nonlinear/utst/StampProbe.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::devices::nonlinear::declareMosfetEntries;
using sim::electronics::devices::nonlinear::declareMosfetGateEntries;
using sim::electronics::devices::nonlinear::JunctionDepletion;
using sim::electronics::devices::nonlinear::MosfetEntries;
using sim::electronics::devices::nonlinear::MosfetFoldedStamp;
using sim::electronics::devices::nonlinear::MosfetGateEntries;
using sim::electronics::devices::nonlinear::MosfetOperatingPoint;
using sim::electronics::devices::nonlinear::MosfetSpicePhysics;
using sim::electronics::devices::nonlinear::MosfetTies;
using sim::electronics::devices::nonlinear::stampMosfetFolded;
using sim::electronics::devices::nonlinear::stampMosfetOperatingPoint;
using sim::electronics::devices::nonlinear::test::expectCurrent;
using sim::electronics::devices::nonlinear::test::pinTerminals;
using sim::electronics::devices::nonlinear::test::terminalNet;

namespace {

/** @brief A device at four terminal voltages: drain, gate, source, bulk. */
struct Case {
  const char* name;
  MosfetOperatingPoint at;
  std::array<double, 4> volts;
};

/** @brief An operating point with every term the stamp writes, none equal to another. */
MosfetOperatingPoint everyTerm(bool reversed, double sign) {
  MosfetOperatingPoint at;
  at.channel.id = 1.3e-3;
  at.channel.gm = 2.1e-3;
  at.channel.gds = 4.0e-4;
  at.channel.gmbs = 3.0e-4;
  at.channel.isub = 2.0e-5;
  at.channel.gsubGate = 1.0e-5;
  at.channel.gsubDrain = 3.0e-5;
  at.channel.gsubBulk = 2.0e-6;
  at.reversed = reversed;
  at.ibs = 3.0e-6;
  at.gbs = 2.0e-5;
  at.ibd = -1.0e-6;
  at.gbd = 5.0e-6;
  at.sign = sign;
  return at;
}

/** @brief The four cases: either end acting as the drain, of either polarity. */
std::array<Case, 4> cases() {
  return {Case{"forward", everyTerm(false, 1.0), {4.0, 2.8, 0.8, 0.3}},
          Case{"reversed", everyTerm(true, 1.0), {0.5, 3.0, 2.5, 0.1}},
          Case{"P-channel", everyTerm(false, -1.0), {1.0, 2.0, 4.5, 4.8}},
          Case{"P-channel reversed", everyTerm(true, -1.0), {4.0, 1.0, 2.0, 4.5}}};
}

/**
 * @brief Current into each terminal of the device stamped sparse, with its
 *        terminals on four nets held at @p held.
 */
std::vector<double> pinnedSparse(const Case& c, const std::array<double, 4>& held) {
  MnaSystemSparse mna(5);
  const MosfetEntries ENTRIES =
      declareMosfetEntries(mna, terminalNet(0), terminalNet(1), terminalNet(2), terminalNet(3));
  stampMosfetOperatingPoint(mna, ENTRIES, terminalNet(0), terminalNet(2), terminalNet(3),
                            c.volts[0], c.volts[1], c.volts[2], c.volts[3], c.at);
  for (std::size_t k = 0; k < held.size(); ++k) {
    mna.addVoltageSource(terminalNet(k), 0, held[k]);
  }
  EXPECT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  EXPECT_TRUE(RESULT.success);
  std::vector<double> into;
  for (std::size_t k = 0; k < held.size() && k < RESULT.branchCurrents.size(); ++k) {
    into.push_back(-RESULT.branchCurrents[k]);
  }
  return into;
}

} // namespace

/**
 * @test Held at its operating point, the device stamped sparse carries the
 *       model's currents: drainCurrent() into the drain, bulkCurrent() into
 *       the bulk, none into the gate, and the rest out of the source.
 */
TEST(MosfetOperatingPointTest, SparseStampCarriesTheModelsCurrentsAtThePoint) {
  for (const Case& c : cases()) {
    SCOPED_TRACE(c.name);
    const std::vector<double> INTO = pinnedSparse(c, c.volts);
    ASSERT_EQ(INTO.size(), 4U);
    expectCurrent(INTO[0], c.at.drainCurrent(), "drain");
    expectCurrent(INTO[1], 0.0, "gate");
    expectCurrent(INTO[2], -c.at.drainCurrent() - c.at.bulkCurrent(), "source");
    expectCurrent(INTO[3], c.at.bulkCurrent(), "bulk");
    EXPECT_GT(std::abs(INTO[0]), 1e-4);
    EXPECT_GT(std::abs(INTO[3]), 1e-6);
  }
}

/**
 * @test Away from the operating point by a step on each terminal, the
 *       device stamped sparse carries the currents of the dense stamp: each
 *       conductance is in its entry.
 */
TEST(MosfetOperatingPointTest, SparseStampIsTheDenseStampAwayFromThePoint) {
  constexpr double DV = 0.05;
  for (const Case& c : cases()) {
    SCOPED_TRACE(c.name);
    for (std::size_t stepped = 0; stepped < 4; ++stepped) {
      SCOPED_TRACE(stepped);
      std::array<double, 4> held = c.volts;
      held[stepped] += DV;
      const auto DENSE = pinTerminals({held[0], held[1], held[2], held[3]}, [&](MnaSystem& mna) {
        stampMosfetOperatingPoint(mna, terminalNet(0), terminalNet(1), terminalNet(2),
                                  terminalNet(3), c.volts[0], c.volts[1], c.volts[2], c.volts[3],
                                  c.at);
      });
      ASSERT_TRUE(DENSE.solved);
      const std::vector<double> SPARSE = pinnedSparse(c, held);
      ASSERT_EQ(SPARSE.size(), 4U);
      const std::vector<double> AT_POINT = pinnedSparse(c, c.volts);
      bool moved = false;
      for (std::size_t k = 0; k < 4; ++k) {
        expectCurrent(SPARSE[k], DENSE.into[k], "terminal");
        moved = moved || std::abs(SPARSE[k] - AT_POINT[k]) > 1e-8;
      }
      EXPECT_TRUE(moved);
    }
  }
}

/**
 * @test With terminals on one net and on ground, the dense stamp and the
 *       sparse one solve to the voltages of the device on four nets of its
 *       own, each tied to its place by a source of zero volts: a device
 *       with its gate on its drain and its bulk and source on ground, one
 *       with its bulk on its source above ground, one with its drain on
 *       ground, one with its drain on its source, and one with its bulk on
 *       its drain.
 */
TEST(MosfetOperatingPointTest, StampsOnSharedNetsSolveLikeTheDeviceTiedThere) {
  struct Wiring {
    const char* name;
    NetID drain;
    NetID gate;
    NetID source;
    NetID bulk;
  };
  const auto LOAD = [](auto& mna) {
    mna.addVoltageSource(1, 0, 5.0);
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 3, 2e-3);
    mna.addConductance(3, 0, 5e-4);
  };
  for (const Wiring& w :
       {Wiring{"gate on drain, source and bulk on ground", 2, 2, 0, 0},
        Wiring{"bulk on source", 2, 1, 3, 3}, Wiring{"drain on ground", 0, 1, 2, 3},
        Wiring{"drain on source", 2, 1, 2, 3}, Wiring{"bulk on drain", 2, 1, 3, 2}}) {
    SCOPED_TRACE(w.name);
    for (const Case& c : cases()) {
      SCOPED_TRACE(c.name);
      // The device on nets 4 to 7 of its own, tied to where the wiring puts it.
      MnaSystem tied(8);
      LOAD(tied);
      stampMosfetOperatingPoint(tied, 4, 5, 6, 7, c.volts[0], c.volts[1], c.volts[2], c.volts[3],
                                c.at);
      tied.addVoltageSource(4, w.drain, 0.0);
      tied.addVoltageSource(5, w.gate, 0.0);
      tied.addVoltageSource(6, w.source, 0.0);
      tied.addVoltageSource(7, w.bulk, 0.0);
      const auto TIED = tied.solve();
      ASSERT_TRUE(TIED.success);

      MnaSystem dense(4);
      LOAD(dense);
      stampMosfetOperatingPoint(dense, w.drain, w.gate, w.source, w.bulk, c.volts[0], c.volts[1],
                                c.volts[2], c.volts[3], c.at);
      const auto DENSE = dense.solve();
      ASSERT_TRUE(DENSE.success);

      MnaSystemSparse sparse(4);
      const MosfetEntries ENTRIES = declareMosfetEntries(sparse, w.drain, w.gate, w.source, w.bulk);
      LOAD(sparse);
      stampMosfetOperatingPoint(sparse, ENTRIES, w.drain, w.source, w.bulk, c.volts[0], c.volts[1],
                                c.volts[2], c.volts[3], c.at);
      ASSERT_TRUE(sparse.factorize());
      const auto SPARSE = sparse.solve();
      ASSERT_TRUE(SPARSE.success);

      for (std::size_t net = 1; net < 4; ++net) {
        const double TOLERANCE = 1e-9 * std::abs(TIED.nodeVoltages[net]) + 1e-12;
        EXPECT_NEAR(DENSE.nodeVoltages[net], TIED.nodeVoltages[net], TOLERANCE)
            << "dense, net " << net;
        EXPECT_NEAR(SPARSE.nodeVoltages[net], TIED.nodeVoltages[net], TOLERANCE)
            << "sparse, net " << net;
      }
    }
  }
}

/* ----------------------------- Terminals on one net ----------------------------- */

namespace {

/** @brief A device's four nets, drain, gate, source, bulk, among ground and nets 1 to 3. */
struct Wired {
  const char* name;
  std::array<NetID, 4> nets;
};

/** @brief Voltage of ground and of nets 1 to 3 where the wired devices are linearized (V). */
constexpr std::array<double, 4> NET_VOLTS = {0.0, 1.5, 0.7, 0.2};

/** @brief Conductance to ground of each net (S) and current into it (A), beside the device. */
constexpr double LOAD = 1.0e-6;

/**
 * @brief An operating point with the terms scaled that a wiring makes nothing of: the
 *        channel with its ends on one net, what the gate or the bulk controls from the
 *        acting source's net, the substrate current with the bulk on the acting drain,
 *        and a junction with the bulk on its end.
 */
MosfetOperatingPoint withTiedTerms(MosfetOperatingPoint at, const std::array<NetID, 4>& nets,
                                   double scale) {
  enum : std::size_t { DRAIN, GATE, SOURCE, BULK };
  const std::size_t HIGH = at.reversed ? SOURCE : DRAIN;
  const std::size_t LOW = at.reversed ? DRAIN : SOURCE;
  auto& c = at.channel;
  if (nets[HIGH] == nets[LOW]) {
    c.id *= scale;
    c.gm *= scale;
    c.gds *= scale;
    c.gmbs *= scale;
    c.gsubDrain *= scale;
  }
  if (nets[GATE] == nets[LOW]) {
    c.gm *= scale;
    c.gsubGate *= scale;
  }
  if (nets[BULK] == nets[LOW]) {
    c.gmbs *= scale;
    c.gsubBulk *= scale;
  }
  if (nets[HIGH] == nets[BULK]) {
    c.isub *= scale;
    c.gsubGate *= scale;
    c.gsubDrain *= scale;
    c.gsubBulk *= scale;
  }
  if (nets[BULK] == nets[SOURCE]) {
    at.ibs *= scale;
    at.gbs *= scale;
  }
  if (nets[BULK] == nets[DRAIN]) {
    at.ibd *= scale;
    at.gbd *= scale;
  }
  return at;
}

enum class Route { DENSE, SPARSE, FOLDED };

/**
 * @brief Voltages of nets 1 to 3, each with LOAD to ground and LOAD into it, and the
 *        device stamped by a route at NET_VOLTS. With @p at null nothing is stamped.
 */
std::array<double, 3> wiredSolve(const Wired& w, const MosfetOperatingPoint* at, Route route) {
  const std::array<double, 4> V = {NET_VOLTS[w.nets[0]], NET_VOLTS[w.nets[1]], NET_VOLTS[w.nets[2]],
                                   NET_VOLTS[w.nets[3]]};
  std::vector<double> volts;
  if (route == Route::DENSE) {
    MnaSystem mna(4);
    for (NetID net = 1; net < 4; ++net) {
      mna.addConductance(net, 0, LOAD);
      mna.addCurrent(net, 0, LOAD);
    }
    if (at != nullptr) {
      stampMosfetOperatingPoint(mna, w.nets[0], w.nets[1], w.nets[2], w.nets[3], V[0], V[1], V[2],
                                V[3], *at);
    }
    const auto RESULT = mna.solve();
    EXPECT_TRUE(RESULT.success);
    volts = RESULT.nodeVoltages;
  } else {
    MnaSystemSparse mna(4);
    const MosfetEntries ENTRIES =
        declareMosfetEntries(mna, w.nets[0], w.nets[1], w.nets[2], w.nets[3]);
    const MosfetGateEntries GATE_ROW =
        declareMosfetGateEntries(mna, w.nets[0], w.nets[1], w.nets[2], w.nets[3]);
    // The loads go through declared entries, so they share the device's.
    for (NetID net = 1; net < 4; ++net) {
      mna.addConductance(mna.declareConductance(net, 0), LOAD);
      mna.addCurrentInto(net, LOAD);
    }
    if (at != nullptr && route == Route::SPARSE) {
      stampMosfetOperatingPoint(mna, ENTRIES, w.nets[0], w.nets[2], w.nets[3], V[0], V[1], V[2],
                                V[3], *at);
    } else if (at != nullptr) {
      MosfetFoldedStamp folded;
      stampMosfetOperatingPoint(folded, ENTRIES.ties, V[0], V[1], V[2], V[3], *at);
      stampMosfetFolded(mna, ENTRIES, GATE_ROW, w.nets[0], w.nets[1], w.nets[2], w.nets[3], folded);
    }
    EXPECT_TRUE(mna.factorize());
    const auto RESULT = mna.solve();
    EXPECT_TRUE(RESULT.success);
    volts = RESULT.nodeVoltages;
  }
  if (volts.size() < 4) {
    return {};
  }
  return {volts[1], volts[2], volts[3]};
}

} // namespace

/** @test The ties of four nets say of each pair of terminals whether the two are on one net. */
TEST(MosfetOperatingPointTest, TiesSayWhichTerminalsAreOnOneNet) {
  // Every wiring of four terminals over ground and three nets.
  for (NetID drain = 0; drain < 4; ++drain) {
    for (NetID gate = 0; gate < 4; ++gate) {
      for (NetID source = 0; source < 4; ++source) {
        for (NetID bulk = 0; bulk < 4; ++bulk) {
          const std::array<NetID, 4> NETS = {drain, gate, source, bulk};
          const MosfetTies TIES = MosfetTies::of(drain, gate, source, bulk);
          bool none = true;
          for (std::size_t a = 0; a < 4; ++a) {
            for (std::size_t b = 0; b < 4; ++b) {
              if (a != b) {
                EXPECT_EQ(TIES.same(a, b), NETS[a] == NETS[b])
                    << "nets " << drain << gate << source << bulk << ", terminals " << a << b;
                none = none && NETS[a] != NETS[b];
              }
            }
          }
          EXPECT_EQ(TIES.none(), none) << "nets " << drain << gate << source << bulk;
        }
      }
    }
  }

  MnaSystemSparse mna(4);
  const MosfetEntries BULK_ON_SOURCE = declareMosfetEntries(mna, 1, 2, 3, 3);
  EXPECT_EQ(BULK_ON_SOURCE.ties.pairs, MosfetTies::of(1, 2, 3, 3).pairs);
  EXPECT_TRUE(BULK_ON_SOURCE.ties.same(MosfetEntries::COLUMN_SOURCE, MosfetEntries::COLUMN_BULK));
  EXPECT_TRUE(declareMosfetEntries(mna, 1, 2, 3, 0).ties.none());
}

/**
 * @test With terminals on one net, what the wiring makes nothing of adds nothing to the
 *       system, however large it is beside the rest. Each operating point is stamped
 *       twice: with those terms a thousand million times the others, and without them.
 *       The dense stamp, the sparse one and the folded one each solve to the same
 *       voltages bit for bit, and the three routes agree. The loads are a microsiemens
 *       to ground and a microampere into each net, through the entries the device
 *       shares, and the device moves a net by a millivolt at least.
 */
TEST(MosfetOperatingPointTest, TermsBetweenTerminalsOnOneNetAddNothing) {
  for (const Wired& w :
       {Wired{"drain on source", {1, 2, 1, 3}}, Wired{"gate on source", {1, 2, 2, 3}},
        Wired{"gate on drain", {2, 2, 1, 3}}, Wired{"bulk on source", {1, 2, 3, 3}},
        Wired{"bulk on drain", {3, 2, 1, 3}}, Wired{"gate, source and bulk", {1, 2, 2, 2}},
        Wired{"source and bulk on ground", {1, 2, 0, 0}}}) {
    SCOPED_TRACE(w.name);
    for (const bool REVERSED : {false, true}) {
      for (const double SIGN : {1.0, -1.0}) {
        SCOPED_TRACE(REVERSED ? "reversed" : "forward");
        SCOPED_TRACE(SIGN > 0.0 ? "N-channel" : "P-channel");
        const MosfetOperatingPoint LARGE = withTiedTerms(everyTerm(REVERSED, SIGN), w.nets, 1.0e9);
        const MosfetOperatingPoint ABSENT = withTiedTerms(everyTerm(REVERSED, SIGN), w.nets, 0.0);

        const auto DENSE = wiredSolve(w, &ABSENT, Route::DENSE);
        const auto SPARSE = wiredSolve(w, &ABSENT, Route::SPARSE);
        const auto FOLDED = wiredSolve(w, &ABSENT, Route::FOLDED);
        const auto DENSE_LARGE = wiredSolve(w, &LARGE, Route::DENSE);
        const auto SPARSE_LARGE = wiredSolve(w, &LARGE, Route::SPARSE);
        const auto FOLDED_LARGE = wiredSolve(w, &LARGE, Route::FOLDED);
        const auto NO_DEVICE = wiredSolve(w, nullptr, Route::SPARSE);
        double moved = 0.0;
        for (std::size_t k = 0; k < 3; ++k) {
          EXPECT_EQ(DENSE_LARGE[k], DENSE[k]) << "dense, net " << k + 1;
          EXPECT_EQ(SPARSE_LARGE[k], SPARSE[k]) << "sparse, net " << k + 1;
          EXPECT_EQ(FOLDED_LARGE[k], FOLDED[k]) << "folded, net " << k + 1;
          EXPECT_NEAR(DENSE[k], SPARSE[k], 1.0e-9 * std::abs(SPARSE[k])) << "net " << k + 1;
          EXPECT_NEAR(FOLDED[k], SPARSE[k], 1.0e-9 * std::abs(SPARSE[k])) << "net " << k + 1;
          moved = std::max(moved, std::abs(SPARSE[k] - NO_DEVICE[k]));
        }
        EXPECT_GT(moved, 1.0e-3);
      }
    }
  }
}

/**
 * @test A device with every terminal on one net adds nothing: the system solves to the
 *       volt its loads give each net, bit for bit, by each route and with every term a
 *       thousand million times its size.
 */
TEST(MosfetOperatingPointTest, DeviceWithEveryTerminalOnOneNetAddsNothing) {
  const Wired ALL{"every terminal on net 2", {2, 2, 2, 2}};
  for (const bool REVERSED : {false, true}) {
    const MosfetOperatingPoint LARGE = withTiedTerms(everyTerm(REVERSED, 1.0), ALL.nets, 1.0e9);
    for (const Route ROUTE : {Route::DENSE, Route::SPARSE, Route::FOLDED}) {
      const auto STAMPED = wiredSolve(ALL, &LARGE, ROUTE);
      const auto NO_DEVICE = wiredSolve(ALL, nullptr, ROUTE);
      for (std::size_t k = 0; k < 3; ++k) {
        EXPECT_EQ(STAMPED[k], NO_DEVICE[k]) << "net " << k + 1;
        EXPECT_DOUBLE_EQ(NO_DEVICE[k], 1.0);
      }
    }
  }
}

/* ----------------------------- Temperatures ----------------------------- */

/** @test A temperature is a finite number of kelvin above zero. */
TEST(MosfetSpicePhysicsTest, TemperatureIsFiniteAndAboveZero) {
  constexpr double INF = std::numeric_limits<double>::infinity();
  EXPECT_TRUE(MosfetSpicePhysics::isTemperature(300.15));
  EXPECT_TRUE(MosfetSpicePhysics::isTemperature(std::numeric_limits<double>::denorm_min()));
  EXPECT_TRUE(MosfetSpicePhysics::isTemperature(std::numeric_limits<double>::max()));
  EXPECT_FALSE(MosfetSpicePhysics::isTemperature(0.0));
  EXPECT_FALSE(MosfetSpicePhysics::isTemperature(-0.0));
  EXPECT_FALSE(MosfetSpicePhysics::isTemperature(-300.15));
  EXPECT_FALSE(MosfetSpicePhysics::isTemperature(INF));
  EXPECT_FALSE(MosfetSpicePhysics::isTemperature(-INF));
  EXPECT_FALSE(MosfetSpicePhysics::isTemperature(std::numeric_limits<double>::quiet_NaN()));
}

/**
 * @test A junction at the temperature its card was measured at has the card's potential
 *       and capacitance, at the reference temperature and away from it, and the straight
 *       continuation's three constants are those of the card's FC and grading.
 */
TEST(MosfetSpicePhysicsTest, JunctionAtItsNominalTemperatureIsTheCards) {
  for (const double KELVIN : {300.15, 248.15, 398.15}) {
    JunctionDepletion shape;
    shape.grading = 0.4;
    const double FARADS =
        MosfetSpicePhysics::junctionAtTemperature(3.0e-12, 0.8, 0.5, KELVIN, KELVIN, shape);
    EXPECT_NEAR(FARADS, 3.0e-12, 1e-13 * 3.0e-12) << KELVIN;
    EXPECT_NEAR(shape.potential, 0.8, 1e-13) << KELVIN;
    EXPECT_NEAR(shape.straightFrom, 0.4, 1e-13) << KELVIN;
    EXPECT_NEAR(shape.f1, 0.8 * (1.0 - std::pow(0.5, 0.6)) / 0.6, 1e-13) << KELVIN;
    EXPECT_NEAR(shape.f2, std::pow(0.5, 1.4), 1e-14) << KELVIN;
    EXPECT_NEAR(shape.f3, 1.0 - 0.5 * 1.4, 1e-15) << KELVIN;
    EXPECT_EQ(shape.grading, 0.4);
  }
}

/**
 * @test Heating a junction lowers its potential by one to two and a half millivolts a
 *       kelvin and raises its capacitance, more for a steeper grading; and the law
 *       undoes itself: the heated junction as a card measured hot, cooled to where it
 *       came from, is the first card.
 */
TEST(MosfetSpicePhysicsTest, JunctionMovesWithTemperatureAndBack) {
  constexpr double COLD = 300.15;
  constexpr double HOT = 360.15;
  double rise = 0.0;
  for (const double GRADING : {0.33, 0.5}) {
    JunctionDepletion hot;
    hot.grading = GRADING;
    const double FARADS_HOT =
        MosfetSpicePhysics::junctionAtTemperature(3.0e-12, 0.75, 0.5, HOT, COLD, hot);
    const double PER_KELVIN = (hot.potential - 0.75) / (HOT - COLD);
    EXPECT_LT(PER_KELVIN, -1.0e-3);
    EXPECT_GT(PER_KELVIN, -2.5e-3);
    EXPECT_GT(FARADS_HOT, 3.0e-12 * 1.02);
    EXPECT_LT(FARADS_HOT, 3.0e-12 * 1.2);
    EXPECT_GT(FARADS_HOT - 3.0e-12, rise);
    rise = FARADS_HOT - 3.0e-12;
    EXPECT_NEAR(hot.straightFrom, 0.5 * hot.potential, 1e-15);
    EXPECT_NEAR(hot.f1, hot.potential * (1.0 - std::pow(0.5, 1.0 - GRADING)) / (1.0 - GRADING),
                1e-14);

    JunctionDepletion back;
    back.grading = GRADING;
    const double FARADS_BACK =
        MosfetSpicePhysics::junctionAtTemperature(FARADS_HOT, hot.potential, 0.5, COLD, HOT, back);
    EXPECT_NEAR(FARADS_BACK, 3.0e-12, 1e-13 * 3.0e-12);
    EXPECT_NEAR(back.potential, 0.75, 1e-13);
  }
}
