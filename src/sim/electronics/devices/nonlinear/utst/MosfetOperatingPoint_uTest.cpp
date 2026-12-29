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
#include "src/sim/electronics/devices/nonlinear/utst/StampProbe.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::devices::nonlinear::declareMosfetEntries;
using sim::electronics::devices::nonlinear::MosfetEntries;
using sim::electronics::devices::nonlinear::MosfetOperatingPoint;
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
