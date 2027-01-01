/**
 * @file NonlinearStepConvergence_uTest.cpp
 * @brief Small nonlinear circuits the transient solver's Newton loop has to settle.
 *
 * Each circuit is a piece of what a dynamic-logic chip is made of, small
 * enough that its backward-Euler solution is known from outside the library.
 * A case steps the circuit with step cutting on, then requires the reference
 * value and that no step was accepted without converging. Each runs with a
 * stamp linearized at the iterate and with the stamp the 4004 grid uses.
 */

#include "src/sim/electronics/algorithms/transient/inc/TransientSolver.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::algorithms::transient::TransientSolver;
using sim::electronics::algorithms::transient::TransientState;
using sim::electronics::algorithms::transient::TransientStatus;
using sim::electronics::devices::nonlinear::MosfetLevel1;
using sim::electronics::devices::nonlinear::MosfetLevel1Params;

namespace {

/// The 4004 grid's Level 1 device and step: a wide pass transistor, 10 fF
/// on every net, 25 ns sub-steps.
constexpr MosfetLevel1Params WIDE_FET{.Kp = 0.0162, .Vth = 1.17, .lambda = 0.03};
constexpr double C_NODE = 10e-15;
constexpr double DT = 25e-9;
constexpr double G_MIN = 1e-12;

/** @brief One N-channel device with its limiting memory. */
struct Fet {
  NetID drain;
  NetID gate;
  NetID source;
  MosfetLevel1Params params = WIDE_FET;
  double prevVgs = 0.0;
  double prevVds = 0.0;
};

/** @brief Linearize at the iterate itself; positions fixed, values by mode. */
void stampPlain(MnaSystemSparse& mna, Fet& fet, const std::vector<double>& v) {
  const bool NORMAL = v[fet.drain] >= v[fet.source];
  const double VGS = NORMAL ? v[fet.gate] - v[fet.source] : v[fet.gate] - v[fet.drain];
  const double VDS = std::abs(v[fet.drain] - v[fet.source]);
  const auto SV = MosfetLevel1::stampValues(VGS, VDS, fet.params);
  const double IEQ = SV.id - SV.gm * VGS - SV.gds * VDS;
  const double GM_N = NORMAL ? SV.gm : 0.0;
  const double GM_R = NORMAL ? 0.0 : SV.gm;
  mna.addConductance(fet.drain, fet.source, std::max(SV.gds, G_MIN));
  mna.addMatrixEntry(fet.drain, fet.drain, GM_R);
  mna.addMatrixEntry(fet.source, fet.source, GM_N);
  mna.addMatrixEntry(fet.drain, fet.gate, GM_N - GM_R);
  mna.addMatrixEntry(fet.drain, fet.source, -GM_N);
  mna.addMatrixEntry(fet.source, fet.gate, GM_R - GM_N);
  mna.addMatrixEntry(fet.source, fet.drain, -GM_R);
  mna.addCurrent(fet.drain, fet.source, NORMAL ? -IEQ : IEQ);
}

/**
 * @brief The 4004 grid's Level 1 stamp, term for term, for an N-channel device.
 *
 * Step limiting against the previous linearization point (fetlim, limvds),
 * mode by the limited drain-source voltage, evaluation voltages clamped at
 * zero, and the equivalent current formed as the grid forms it.
 */
void stampAsGrid(MnaSystemSparse& mna, Fet& fet, const std::vector<double>& v) {
  const double VD = v[fet.drain];
  const double VG = v[fet.gate];
  const double VS = v[fet.source];
  double vgs = VG - VS;
  double vds = VD - VS;
  vgs = MosfetLevel1::fetlim(vgs, fet.prevVgs, fet.params.Vth);
  vds = MosfetLevel1::limvds(vds, fet.prevVds);
  fet.prevVgs = vgs;
  fet.prevVds = vds;

  int xnrm = 1;
  int xrev = 0;
  double evalVgs = vgs;
  double evalVds = vds;
  if (vds < 0.0) {
    xnrm = 0;
    xrev = 1;
    evalVgs = MosfetLevel1::fetlim(VG - VD, fet.prevVgs, fet.params.Vth);
    evalVds = MosfetLevel1::limvds(VS - VD, fet.prevVds);
  }
  const auto SV =
      MosfetLevel1::stampValues(std::max(evalVgs, 0.0), std::max(evalVds, 0.0), fet.params);
  const double GM = SV.gm;
  const double IEQ =
      xnrm == 1 ? SV.id - SV.gds * vds - GM * vgs : -(SV.id - SV.gds * (-vds) - GM * (VG - VD));

  mna.addConductance(fet.drain, fet.source, std::max(SV.gds, G_MIN));
  mna.addMatrixEntry(fet.drain, fet.drain, xrev * GM);
  mna.addMatrixEntry(fet.source, fet.source, xnrm * GM);
  mna.addMatrixEntry(fet.drain, fet.gate, (xnrm - xrev) * GM);
  mna.addMatrixEntry(fet.drain, fet.source, -static_cast<double>(xnrm) * GM);
  mna.addMatrixEntry(fet.source, fet.gate, -(xnrm - xrev) * GM);
  mna.addMatrixEntry(fet.source, fet.drain, -static_cast<double>(xrev) * GM);
  mna.addCurrent(fet.drain, fet.source, -IEQ);
}

using StampFn = void (*)(MnaSystemSparse&, Fet&, const std::vector<double>&);

/** @brief Outcome of stepping a circuit. */
struct Outcome {
  std::vector<double> v;
  std::size_t iterations = 0;
  std::size_t unconverged = 0;
  std::size_t rejected = 0;
  std::size_t failed = 0;
};

/**
 * @brief Step a circuit of held nets, devices and a capacitor on every free net.
 * @param held   (net, volts) pairs held by ideal sources.
 * @param start  Voltage of every net before the first step.
 */
Outcome run(std::size_t netCount, const std::vector<std::pair<NetID, double>>& held,
            std::vector<Fet> fets, std::vector<double> start, StampFn stamp, int steps,
            bool stepCutting = true, double nodeCapacitance = C_NODE) {
  TransientSolver solver(netCount);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(stepCutting);
  for (Fet& fet : fets) {
    fet.prevVgs = start[fet.gate] - start[fet.source];
    fet.prevVds = start[fet.drain] - start[fet.source];
  }
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& v) {
        for (const auto& [net, volts] : held) {
          mna.addVoltageSource(net, 0, volts);
        }
        for (Fet& fet : fets) {
          stamp(mna, fet, v);
        }
      });
  std::vector<bool> isHeld(netCount, false);
  for (const auto& [net, volts] : held) {
    isHeld[net] = true;
  }
  for (NetID net = 1; net < netCount; ++net) {
    if (!isHeld[net]) {
      solver.companions().addCapacitor(net, 0, nodeCapacitance);
    }
  }
  solver.prevVoltages() = start;
  solver.companions().initializeFromDC(start);
  TransientState state;
  state.resize(netCount, held.size());
  state.nodeVoltages = start;

  Outcome outcome;
  for (int k = 0; k < steps; ++k) {
    if (solver.step(DT, state) != TransientStatus::SUCCESS) {
      ++outcome.failed;
    }
  }
  outcome.v.assign(state.nodeVoltages.begin(),
                   state.nodeVoltages.begin() + static_cast<long>(netCount));
  outcome.iterations = solver.newtonIterationCount();
  outcome.unconverged = solver.unconvergedStepCount();
  outcome.rejected = solver.rejectedAttemptCount();
  return outcome;
}

} // namespace

/* ----------------------------- One Device ----------------------------- */

/**
 * @test A hard-on device discharges a storage node in one step.
 *
 * Gate held at 3.84 V, source grounded, drain on a 10 fF node starting at
 * 4.18 V: 65 mA into 10 fF, about 1e5 time constants per step. Reference:
 * the root of C*(V - V0)/dt + Id(V) = 0 by bisection, 3.8655e-5 V.
 */
TEST(NonlinearStepConvergenceTest, HardOnDeviceDischargesStorageNode) {
  for (const auto& [name, stamp] :
       {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
    const Outcome O =
        run(3, {{1, 3.84}}, {Fet{.drain = 2, .gate = 1, .source = 0}}, {0.0, 3.84, 4.18}, stamp, 1);
    EXPECT_EQ(O.failed, 0U) << name;
    EXPECT_EQ(O.unconverged, 0U) << name;
    EXPECT_NEAR(O.v[2], 3.8655261992523394e-05, 1e-6) << name;
  }
}

/**
 * @test The same discharge with the device's terminals named the other way round.
 *
 * A pass transistor conducts in whichever direction its terminals are
 * biased. Here the netlist calls the grounded terminal the drain, so the
 * device conducts in reverse; the circuit and its reference are those of
 * the case above.
 */
TEST(NonlinearStepConvergenceTest, ReversedDeviceDischargesStorageNode) {
  for (const auto& [name, stamp] :
       {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
    const Outcome O =
        run(3, {{1, 3.84}}, {Fet{.drain = 0, .gate = 1, .source = 2}}, {0.0, 3.84, 4.18}, stamp, 1);
    EXPECT_EQ(O.failed, 0U) << name;
    EXPECT_EQ(O.unconverged, 0U) << name;
    EXPECT_NEAR(O.v[2], 3.8655261992523394e-05, 1e-6) << name;
  }
}

/* ----------------------------- Two Devices ----------------------------- */

/**
 * @test Two hard-on devices in series discharge a storage node through a mid-node.
 *
 * Storage node (net 3) -- device -- mid-node (net 2) -- device -- ground,
 * both gates at 3.84 V, both nodes on 10 fF, starting at 4.18 V and 0.8 V.
 * After one step both are within a millivolt of ground.
 */
TEST(NonlinearStepConvergenceTest, SeriesPairDischargesThroughMidNode) {
  for (const auto& [name, stamp] :
       {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
    const Outcome O =
        run(4, {{1, 3.84}},
            {Fet{.drain = 3, .gate = 1, .source = 2}, Fet{.drain = 2, .gate = 1, .source = 0}},
            {0.0, 3.84, 0.8, 4.18}, stamp, 1);
    EXPECT_EQ(O.failed, 0U) << name;
    EXPECT_EQ(O.unconverged, 0U) << name;
    EXPECT_NEAR(O.v[3], 0.0, 1e-3) << name;
    EXPECT_NEAR(O.v[2], 0.0, 1e-3) << name;
  }
}

/* ----------------------------- Floating Node ----------------------------- */

/**
 * @test A storage node behind an off device keeps its voltage.
 *
 * Gate at 0 V: the device is off and the node has only its capacitor. Ten
 * steps later it is where it started.
 */
TEST(NonlinearStepConvergenceTest, StorageNodeBehindOffDeviceHolds) {
  for (const auto& [name, stamp] :
       {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
    const Outcome O =
        run(3, {{1, 0.0}}, {Fet{.drain = 2, .gate = 1, .source = 0}}, {0.0, 0.0, 4.18}, stamp, 10);
    EXPECT_EQ(O.failed, 0U) << name;
    EXPECT_EQ(O.unconverged, 0U) << name;
    EXPECT_NEAR(O.v[2], 4.18, 1e-3) << name;
  }
}

/* ----------------------------- Ratioed Logic ----------------------------- */

namespace {

/// A load a tenth as wide as the driver, as in ratioed logic.
constexpr MosfetLevel1Params NARROW_FET{.Kp = 0.00162, .Vth = 1.17, .lambda = 0.03};
constexpr NetID SUPPLY = 1;

/** @brief Driver to ground and diode-connected load to the supply, on @p out. */
void addInverter(std::vector<Fet>& fets, NetID in, NetID out) {
  fets.push_back(Fet{.drain = SUPPLY, .gate = SUPPLY, .source = out, .params = NARROW_FET});
  fets.push_back(Fet{.drain = out, .gate = in, .source = 0});
}

} // namespace

/**
 * @test A ratioed inverter leaves a wrong starting voltage in one step.
 *
 * Output on 10 fF starting at 0.8 V. Reference: the root of the backward
 * Euler equation by bisection, 0.20079280 V with the input high and
 * 3.79223784 V with it low (the diode-connected load approaches 3.83 V
 * slowly).
 */
TEST(NonlinearStepConvergenceTest, RatioedInverterLeavesWrongStart) {
  struct Case {
    double vin;
    double vout;
  };
  for (const Case& c : {Case{5.0, 0.2007927985610975}, Case{0.0, 3.792237837191993}}) {
    for (const auto& [name, stamp] :
         {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
      std::vector<Fet> fets;
      addInverter(fets, 2, 3);
      const Outcome O = run(4, {{SUPPLY, 5.0}, {2, c.vin}}, fets, {0.0, 5.0, c.vin, 0.8}, stamp, 1);
      EXPECT_EQ(O.failed, 0U) << name;
      EXPECT_EQ(O.unconverged, 0U) << name << ", input " << c.vin;
      EXPECT_NEAR(O.v[3], c.vout, 1e-5) << name << ", input " << c.vin;
    }
  }
}

/**
 * @test A chain of ratioed inverters settles from every output at 0.8 V.
 *
 * The state a switch-level warm-up leaves behind: every node between the
 * logic levels. Input high. Reference: each stage's operating point from
 * the previous one, by bisection: 0.200789 V, then 3.83 V and 0.282751 V
 * alternating. Forty steps.
 */
TEST(NonlinearStepConvergenceTest, InverterChainSettlesFromMidLevels) {
  for (const std::size_t STAGES : {std::size_t{8}, std::size_t{64}}) {
    for (const auto& [name, stamp] :
         {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
      const NetID INPUT = 2;
      const std::size_t NETS = STAGES + 3;
      std::vector<Fet> fets;
      std::vector<double> start(NETS, 0.8);
      start[0] = 0.0;
      start[SUPPLY] = 5.0;
      start[INPUT] = 5.0;
      for (std::size_t k = 0; k < STAGES; ++k) {
        addInverter(fets, static_cast<NetID>(k == 0 ? INPUT : 2 + k), static_cast<NetID>(3 + k));
      }
      const Outcome O = run(NETS, {{SUPPLY, 5.0}, {INPUT, 5.0}}, fets, start, stamp, 40);
      EXPECT_EQ(O.failed, 0U) << name;
      EXPECT_EQ(O.unconverged, 0U) << name << ", " << STAGES << " stages";
      for (std::size_t k = 0; k < STAGES; ++k) {
        const double EXPECTED = k == 0 ? 0.200789197 : (k % 2 == 1 ? 3.83 : 0.282750979);
        EXPECT_NEAR(O.v[3 + k], EXPECTED, 1e-3) << name << ", stage " << k << " of " << STAGES;
      }
    }
  }
}

/**
 * @test Without step cutting the same chain is accepted unconverged, and the solver says so.
 */
TEST(NonlinearStepConvergenceTest, ChainWithoutStepCuttingIsReportedUnconverged) {
  const NetID INPUT = 2;
  const std::size_t STAGES = 8;
  std::vector<Fet> fets;
  std::vector<double> start(STAGES + 3, 0.8);
  start[0] = 0.0;
  start[SUPPLY] = 5.0;
  start[INPUT] = 5.0;
  for (std::size_t k = 0; k < STAGES; ++k) {
    addInverter(fets, static_cast<NetID>(k == 0 ? INPUT : 2 + k), static_cast<NetID>(3 + k));
  }
  const Outcome O =
      run(STAGES + 3, {{SUPPLY, 5.0}, {INPUT, 5.0}}, fets, start, stampPlain, 40, false);
  EXPECT_EQ(O.failed, 0U);
  EXPECT_EQ(O.rejected, 0U);
  EXPECT_EQ(O.unconverged, 40U);
  EXPECT_EQ(O.iterations, 400U);
}

/**
 * @test With node time constants near the step, the same chain converges at full steps.
 *
 * Devices a thousandth as strong on a hundred times the capacitance: a node
 * time constant of about 23 ns against the 25 ns step, where the chain above
 * has 0.2 ps. Nothing else differs. No step is cut and none is left
 * unconverged, which places the difficulty of the chain above in the ratio
 * of step to time constant and not in the circuit's shape.
 */
TEST(NonlinearStepConvergenceTest, ChainWithStepNearTimeConstantNeedsNoCutting) {
  const NetID INPUT = 2;
  const std::size_t STAGES = 8;
  std::vector<Fet> fets;
  std::vector<double> start(STAGES + 3, 0.8);
  start[0] = 0.0;
  start[SUPPLY] = 5.0;
  start[INPUT] = 5.0;
  for (std::size_t k = 0; k < STAGES; ++k) {
    addInverter(fets, static_cast<NetID>(k == 0 ? INPUT : 2 + k), static_cast<NetID>(3 + k));
  }
  for (Fet& fet : fets) {
    fet.params.Kp /= 1000.0;
  }
  for (const bool CUTTING : {false, true}) {
    const Outcome O = run(STAGES + 3, {{SUPPLY, 5.0}, {INPUT, 5.0}}, fets, start, stampPlain, 40,
                          CUTTING, 100.0 * C_NODE);
    EXPECT_EQ(O.failed, 0U);
    EXPECT_EQ(O.unconverged, 0U);
    EXPECT_EQ(O.rejected, 0U);
    // The first stage is driven low and every later stage is on its way to its level.
    EXPECT_NEAR(O.v[3], 0.200789197, 1e-3);
  }
}

/* ----------------------------- A Step That Cannot Converge ----------------------------- */

namespace {

/**
 * @brief A capacitor charged through a megohm from a 1 V source that, from a given time on,
 * changes sign at every Newton iterate, so no attempt that ends at or after that time can
 * converge whatever its length.
 */
struct Unsettling {
  static constexpr NetID STORED = 1;
  static constexpr NetID SOURCE = 2;
  static constexpr double R_C = 1.0e6 * C_NODE; // 10 ns

  explicit Unsettling(double unsettledFrom) : solver(3) {
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(true);
    solver.setStatefulStampCallbackSparse(
        [this, unsettledFrom](MnaSystemSparse& mna, double time, const std::vector<double>&) {
          if (time >= unsettledFrom) {
            sign = -sign;
          }
          mna.addVoltageSource(SOURCE, 0, sign);
          mna.addConductance(SOURCE, STORED, 1.0e-6);
        });
    solver.companions().addCapacitor(STORED, 0, C_NODE);
    const std::vector<double> START = {0.0, 0.0, 1.0};
    solver.prevVoltages() = START;
    solver.companions().initializeFromDC(START);
    state.resize(3, 1);
    state.nodeVoltages = START;
  }

  TransientSolver solver;
  TransientState state;
  double sign = 1.0;
};

} // namespace

/**
 * @test A step no attempt of which converges ends where it began: six cuts to the floor,
 * then ERROR_CONVERGENCE with the voltages and the time untouched and the net named.
 */
TEST(NonlinearStepConvergenceTest, StepThatNeverConvergesEndsWhereItBegan) {
  Unsettling rig(0.0);
  EXPECT_EQ(rig.solver.step(DT, rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(rig.solver.rejectedAttemptCount(), 6U); // dt / 8^6 is the floor
  EXPECT_EQ(rig.solver.newtonIterationCount(), 70U);
  EXPECT_EQ(rig.solver.unconvergedStepCount(), 0U);
  EXPECT_EQ(rig.solver.failedStepCount(), 1U);
  EXPECT_DOUBLE_EQ(rig.solver.time(), 0.0);
  EXPECT_DOUBLE_EQ(rig.state.time, 0.0);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[Unsettling::STORED], 0.0);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[Unsettling::SOURCE], 1.0);
  EXPECT_EQ(rig.solver.unsettledNet(), Unsettling::SOURCE);
  EXPECT_DOUBLE_EQ(rig.solver.unsettledVolts(), 2.0);
}

/**
 * @test A first-attempt cap longer than the step leaves the step as it is: its first attempt
 * is the step, and its shortest is that fraction of the step, six cuts below it.
 */
TEST(NonlinearStepConvergenceTest, CapLongerThanTheStepLeavesItsShortestAttemptAlone) {
  Unsettling rig(0.0);
  rig.solver.setFirstAttempt(8.0 * DT);
  EXPECT_EQ(rig.solver.step(DT, rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(rig.solver.rejectedAttemptCount(), 6U);
}

/**
 * @test A step that cannot get past a time ends at the last attempt that converged: time
 * has moved up to within a floor attempt of that time, the voltages are that attempt's, and
 * a further step fails from the same place.
 */
TEST(NonlinearStepConvergenceTest, StepEndsAtTheLastAttemptThatConverged) {
  const double WALL = 0.5 * DT;
  const double FLOOR = DT / 262144.0;
  Unsettling rig(WALL);
  EXPECT_EQ(rig.solver.step(DT, rig.state), TransientStatus::ERROR_CONVERGENCE);
  const double REACHED = rig.solver.time();
  EXPECT_LT(REACHED, WALL);
  EXPECT_GE(REACHED, WALL - FLOOR);
  EXPECT_DOUBLE_EQ(rig.state.time, REACHED);

  // The capacitor has charged for that long (1.25 time constants). Backward Euler, in the
  // few attempts the way took, lags the exponential.
  const double STORED = rig.state.nodeVoltages[Unsettling::STORED];
  EXPECT_LT(STORED, 1.0 - std::exp(-REACHED / Unsettling::R_C));
  EXPECT_GT(STORED, 0.6);
  EXPECT_DOUBLE_EQ(rig.solver.prevVoltages()[Unsettling::STORED], STORED);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[Unsettling::SOURCE], 1.0);
  EXPECT_EQ(rig.solver.unsettledNet(), Unsettling::SOURCE);

  EXPECT_EQ(rig.solver.step(DT, rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_DOUBLE_EQ(rig.solver.time(), REACHED);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[Unsettling::STORED], STORED);
  EXPECT_EQ(rig.solver.failedStepCount(), 2U);
}

/**
 * @test An operating point whose Newton iteration will not converge names the net too, after
 * both ways to it have been tried: the first stage of stepping the added conductance (100
 * iterations), then the sources raised by a tenth and by a quarter of the last stride nine
 * times over, until the stride is under a millionth. The sources are at their values again
 * afterwards.
 */
TEST(NonlinearStepConvergenceTest, OperatingPointThatCannotConvergeNamesTheNet) {
  Unsettling rig(0.0);
  EXPECT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(rig.solver.newtonIterationCount(), 100U + 9U * 100U);
  EXPECT_DOUBLE_EQ(rig.solver.sourceScale(), 1.0);
  EXPECT_EQ(rig.solver.unsettledNet(), Unsettling::SOURCE);
  EXPECT_DOUBLE_EQ(rig.solver.unsettledVolts(), 2.0);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[Unsettling::STORED], 0.0);
}

/**
 * @test Where stepping the added conductance fails, the sources are stepped: from every net
 * at 0 V and the sources at a tenth, then by twice the last stride after each stage that
 * converges, each stage from the solution of the one before; then the conductance is
 * removed with the sources whole.
 *
 * A 2 V source behind 1 kOhm on a net with 1 kOhm to ground, whose stamp changes the
 * source's sign at every call for as long as it has only ever been asked for whole sources.
 */
TEST(NonlinearStepConvergenceTest, OperatingPointFallsBackToSteppingTheSources) {
  constexpr NetID DIVIDED = 1;
  constexpr NetID SOURCE = 2;
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  bool stepped = false;
  double sign = 1.0;
  std::vector<double> scales;
  std::vector<double> firstIterates; // the iterate each stage of stepped sources began from
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& iterate) {
        const double SCALE = solver.sourceScale();
        stepped = stepped || SCALE < 1.0;
        if (!stepped) {
          sign = -sign;
        } else if (scales.empty() || scales.back() != SCALE) {
          scales.push_back(SCALE);
          firstIterates.push_back(iterate[DIVIDED]);
        }
        mna.addVoltageSource(SOURCE, 0, (stepped ? 1.0 : sign) * SCALE * 2.0);
        mna.addConductance(SOURCE, DIVIDED, 1.0e-3);
        mna.addConductance(DIVIDED, 0, 1.0e-3);
      });
  TransientState state;
  state.resize(3, 1);

  ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS);

  ASSERT_EQ(scales.size(), 4U);
  EXPECT_DOUBLE_EQ(scales[0], 0.1);
  EXPECT_DOUBLE_EQ(scales[1], 0.1 + 0.2);
  EXPECT_DOUBLE_EQ(scales[2], 0.1 + 0.2 + 0.4);
  EXPECT_DOUBLE_EQ(scales[3], 1.0);
  // The divider's net at the start of each stage: 0 V, then half the source of the stage before.
  ASSERT_EQ(firstIterates.size(), 4U);
  EXPECT_DOUBLE_EQ(firstIterates[0], 0.0);
  EXPECT_NEAR(firstIterates[1], 0.1, 1e-9);
  EXPECT_NEAR(firstIterates[2], 0.3, 1e-9);
  EXPECT_NEAR(firstIterates[3], 0.7, 1e-9);
  EXPECT_DOUBLE_EQ(solver.sourceScale(), 1.0);
  EXPECT_NEAR(state.nodeVoltages[SOURCE], 2.0, 1e-12);
  EXPECT_NEAR(state.nodeVoltages[DIVIDED], 1.0, 1e-9);
  EXPECT_NEAR(solver.prevVoltages()[DIVIDED], 1.0, 1e-9);
}

/**
 * @test A stage of stepped sources that does not converge is not taken: the next stage starts
 * from the last solution again, a quarter of the stride on from it.
 *
 * The divider above, whose stamp also turns the source's sign at every call of a stage
 * between 0.28 and 0.32 of the sources. The stage at 0.3 fails; the sources go to 0.15 from
 * the solution at 0.1, and on by twice the last stride from there.
 */
TEST(NonlinearStepConvergenceTest, SourceStageThatFailsIsRetriedFromTheLastSolution) {
  constexpr NetID DIVIDED = 1;
  constexpr NetID SOURCE = 2;
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  bool stepped = false;
  double sign = 1.0;
  std::vector<double> scales;
  std::vector<double> firstIterates; // the iterate each stage of stepped sources began from
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& iterate) {
        const double SCALE = solver.sourceScale();
        stepped = stepped || SCALE < 1.0;
        const bool TURNING = !stepped || (SCALE > 0.28 && SCALE < 0.32);
        if (TURNING) {
          sign = -sign;
        }
        if (stepped && (scales.empty() || scales.back() != SCALE)) {
          scales.push_back(SCALE);
          firstIterates.push_back(iterate[DIVIDED]);
        }
        mna.addVoltageSource(SOURCE, 0, (TURNING ? sign : 1.0) * SCALE * 2.0);
        mna.addConductance(SOURCE, DIVIDED, 1.0e-3);
        mna.addConductance(DIVIDED, 0, 1.0e-3);
      });
  TransientState state;
  state.resize(3, 1);

  ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS);

  const std::vector<double> SCALES = {0.1, 0.3, 0.15, 0.25, 0.45, 0.85, 1.0};
  const std::vector<double> FIRST_ITERATES = {0.0, 0.1, 0.1, 0.15, 0.25, 0.45, 0.85};
  ASSERT_EQ(scales.size(), SCALES.size());
  ASSERT_EQ(firstIterates.size(), SCALES.size());
  for (std::size_t i = 0; i < SCALES.size(); ++i) {
    EXPECT_DOUBLE_EQ(scales[i], SCALES[i]) << i;
    EXPECT_NEAR(firstIterates[i], FIRST_ITERATES[i], 1e-9) << i;
  }
  EXPECT_DOUBLE_EQ(solver.sourceScale(), 1.0);
  EXPECT_NEAR(state.nodeVoltages[DIVIDED], 1.0, 1e-9);
}

/**
 * @test A stage that cannot be solved at all names no net, whatever an earlier stage named:
 * the first stage will not converge (its source changes sign at every iterate), and the
 * stages of stepped sources that follow stamp a conductance that is not a number.
 */
TEST(NonlinearStepConvergenceTest, OperatingPointThatCannotBeSolvedNamesNoNet) {
  constexpr NetID SOURCE = 2;
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  double sign = 1.0;
  solver.setStatefulStampCallbackSparse([&](MnaSystemSparse& mna, double /*time*/,
                                            const std::vector<double>&) {
    sign = -sign;
    mna.addVoltageSource(SOURCE, 0, sign);
    mna.addConductance(
        SOURCE, 1, solver.sourceScale() < 1.0 ? std::numeric_limits<double>::quiet_NaN() : 1.0e-3);
    mna.addConductance(1, 0, 1.0e-3);
  });
  TransientState state;
  state.resize(3, 1);

  EXPECT_EQ(solver.computeOperatingPoint(state), TransientStatus::ERROR_DC_FAILED);
  EXPECT_EQ(solver.unsettledNet(), 0U);
  EXPECT_DOUBLE_EQ(solver.unsettledVolts(), 0.0);
  EXPECT_DOUBLE_EQ(solver.sourceScale(), 1.0);
}

/**
 * @test With a limit on a net's move, no iterate of the operating point is further from the
 * last than the limit, and the operating point is the same: a 2 V source and its divider
 * are reached in steps of 0.25 V. Without a limit the first iterate is the solution.
 */
TEST(NonlinearStepConvergenceTest, OperatingPointMoveLimitBoundsEveryIterate) {
  constexpr NetID DIVIDED = 1;
  constexpr NetID SOURCE = 2;
  for (const double LIMIT : {0.0, 0.25}) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setOperatingPointMoveLimit(LIMIT);
    std::vector<double> sourceIterates;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& iterate) {
          sourceIterates.push_back(iterate[SOURCE]);
          mna.addVoltageSource(SOURCE, 0, 2.0);
          mna.addConductance(SOURCE, DIVIDED, 1.0e-3);
          mna.addConductance(DIVIDED, 0, 1.0e-3);
        });
    TransientState state;
    state.resize(3, 1);

    ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS) << LIMIT;
    EXPECT_NEAR(state.nodeVoltages[SOURCE], 2.0, 1e-12) << LIMIT;
    EXPECT_NEAR(state.nodeVoltages[DIVIDED], 1.0, 1e-9) << LIMIT;
    ASSERT_GE(sourceIterates.size(), 10U) << LIMIT;
    if (LIMIT == 0.0) {
      EXPECT_DOUBLE_EQ(sourceIterates[1], 2.0);
    } else {
      for (std::size_t i = 0; i <= 8; ++i) {
        EXPECT_DOUBLE_EQ(sourceIterates[i], 0.25 * static_cast<double>(i)) << i;
      }
      EXPECT_DOUBLE_EQ(sourceIterates[9], 2.0);
    }
  }
}

/* ----------------------------- Operating Point ----------------------------- */

namespace {

/** @brief Operating point of a circuit of held nets and devices, by gmin stepping. */
struct OperatingPoint {
  TransientStatus status;
  std::vector<double> v;
};

OperatingPoint operatingPoint(std::size_t netCount,
                              const std::vector<std::pair<NetID, double>>& held,
                              std::vector<Fet> fets, const std::vector<double>& start,
                              StampFn stamp) {
  TransientSolver solver(netCount);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  for (Fet& fet : fets) {
    fet.prevVgs = start[fet.gate] - start[fet.source];
    fet.prevVds = start[fet.drain] - start[fet.source];
  }
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& v) {
        for (const auto& [net, volts] : held) {
          mna.addVoltageSource(net, 0, volts);
        }
        for (Fet& fet : fets) {
          stamp(mna, fet, v);
        }
      });
  solver.prevVoltages() = start;
  TransientState state;
  const TransientStatus STATUS = solver.computeOperatingPoint(state);
  return {STATUS, state.nodeVoltages};
}

} // namespace

/**
 * @test An iterate whose equations cannot be solved cuts the step instead of ending it.
 *
 * A divider whose stamp leaves net 2 without any conductance on its first
 * call: that matrix has an empty row. With step cutting the attempt is
 * discarded, the next is solved, and the step succeeds with one attempt
 * rejected and the divider at 2.5 V. With a stamp that leaves the row empty
 * every time, the step fails once no shorter attempt is left and the state
 * is as it was, also where an iterate had been solved before the one that
 * could not be. Without step cutting the first empty row is the step's
 * failure. A damping voltage set from outside is the one in force.
 */
TEST(NonlinearStepTest, UnsolvableIterateCutsTheStep) {
  struct Result {
    TransientStatus status;
    double midpoint;
    std::size_t rejected;
  };
  // The row is empty on the first @p emptyCalls calls, or, with @p everyOther, on every
  // second call for good: each attempt then solves once and cannot be solved again.
  const auto RUN = [](int emptyCalls, bool cutting, bool everyOther = false) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(cutting);
    int call = 0;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, 5.0);
          ++call;
          if (everyOther ? call % 2 == 1 : call > emptyCalls) {
            mna.addConductance(1, 2, 1.0e-3);
            mna.addConductance(2, 0, 1.0e-3);
          }
        });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    state.nodeVoltages.assign(3, 0.0);
    const TransientStatus STATUS = solver.step(1.0e-6, state);
    return Result{STATUS, state.nodeVoltages[2], solver.rejectedAttemptCount()};
  };
  const Result ONCE = RUN(1, true);
  EXPECT_EQ(ONCE.status, TransientStatus::SUCCESS);
  EXPECT_NEAR(ONCE.midpoint, 2.5, 1e-9);
  EXPECT_EQ(ONCE.rejected, 1U);

  const Result ALWAYS = RUN(1000000, true);
  EXPECT_EQ(ALWAYS.status, TransientStatus::ERROR_STEP_FAILED);
  EXPECT_DOUBLE_EQ(ALWAYS.midpoint, 0.0);
  EXPECT_GT(ALWAYS.rejected, 1U);

  // The iterate solved before the one that could not be is not left in the state.
  const Result AFTER_ONE_SOLVE = RUN(0, true, true);
  EXPECT_EQ(AFTER_ONE_SOLVE.status, TransientStatus::ERROR_STEP_FAILED);
  EXPECT_DOUBLE_EQ(AFTER_ONE_SOLVE.midpoint, 0.0);

  EXPECT_EQ(RUN(1, false).status, TransientStatus::ERROR_STEP_FAILED);

  TransientSolver solver(3);
  EXPECT_DOUBLE_EQ(solver.newtonDampingVolts(), 5.0);
  solver.setNewtonDampingVolts(40.0);
  EXPECT_DOUBLE_EQ(solver.newtonDampingVolts(), 40.0);
}

/**
 * @test An accept callback that sends a solution back takes its iterations from the attempt's
 * count, unless it asks for the count to start again.
 *
 * A divider takes two iterations to solve and confirm. A callback that refuses the first
 * four solutions it is shown leaves the attempt at six iterations, inside its ten. One that
 * refuses the first twelve runs every attempt out of iterations and the step does not
 * converge; asking for a fresh count with each refusal, the same twelve refusals are
 * followed by an accepted solution in the first attempt, with no attempt cut.
 */
TEST(NonlinearStepTest, AcceptCallbackMayAskForAFreshCountOfIterations) {
  struct Result {
    TransientStatus status;
    std::size_t iterations;
    std::size_t rejected;
  };
  const auto RUN = [](int refusals, bool freshCount) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(true);
    solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, 5.0);
          mna.addConductance(1, 2, 1.0e-3);
          mna.addConductance(2, 0, 1.0e-3);
        });
    int shown = 0;
    solver.setAcceptCallback([&](const std::vector<double>& solved) {
      EXPECT_NEAR(solved[2], 2.5, 1e-9);
      if (++shown > refusals) {
        return true;
      }
      if (freshCount) {
        solver.restartIterations();
      }
      return false;
    });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    state.nodeVoltages.assign(3, 0.0);
    const TransientStatus STATUS = solver.step(1.0e-6, state);
    return Result{STATUS, solver.newtonIterationCount(), solver.rejectedAttemptCount()};
  };
  const Result FEW = RUN(4, false);
  EXPECT_EQ(FEW.status, TransientStatus::SUCCESS);
  EXPECT_EQ(FEW.iterations, 6U);
  EXPECT_EQ(FEW.rejected, 0U);

  const Result MANY = RUN(1000, false);
  EXPECT_EQ(MANY.status, TransientStatus::ERROR_CONVERGENCE);
  EXPECT_GT(MANY.rejected, 0U);

  const Result FRESH = RUN(12, true);
  EXPECT_EQ(FRESH.status, TransientStatus::SUCCESS);
  EXPECT_EQ(FRESH.iterations, 14U);
  EXPECT_EQ(FRESH.rejected, 0U);
}

/**
 * @test The solve that follows a restart has the attempt's full number of iterations.
 *
 * A divider takes two iterations to solve and confirm, and every iteration after them shows
 * the accept callback the same solution. The callback asks for a restart with the first
 * solution it is shown and then sends a number of solutions back without asking. The limit
 * is ten iterations and convergence is required: with nine sent back, the tenth iteration
 * after the restart is accepted, twelve iterations in all; with ten sent back, the solve
 * after the restart runs out at its tenth and the step is refused.
 */
TEST(NonlinearStepTest, SolveAfterARestartHasTheFullCountOfIterations) {
  struct Result {
    TransientStatus status;
    std::size_t iterations;
  };
  const auto RUN = [](int sentBack) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setRequireConvergence(true);
    solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, 5.0);
          mna.addConductance(1, 2, 1.0e-3);
          mna.addConductance(2, 0, 1.0e-3);
        });
    int shown = 0;
    solver.setAcceptCallback([&](const std::vector<double>& solved) {
      EXPECT_NEAR(solved[2], 2.5, 1e-9);
      ++shown;
      if (shown == 1) {
        solver.restartIterations();
        return false;
      }
      return shown > sentBack + 1;
    });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    state.nodeVoltages.assign(3, 0.0);
    const TransientStatus STATUS = solver.step(1.0e-6, state);
    return Result{STATUS, solver.newtonIterationCount()};
  };
  const Result NINE = RUN(9);
  EXPECT_EQ(NINE.status, TransientStatus::SUCCESS);
  EXPECT_EQ(NINE.iterations, 12U);

  const Result TEN = RUN(10);
  EXPECT_EQ(TEN.status, TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(TEN.iterations, 12U);
}

/**
 * @test The next attempt is twice as long after one of fewer than five iterations and no
 * longer after one of five, and the pre-batch callback is told each attempt's own length.
 *
 * 5 V through 1 kOhm onto 1 nF, one step of 1 us. An attempt takes two iterations to solve
 * and confirm and one more for each solution the accept callback sends back. The whole step
 * is sent back until it is out of iterations and is cut to an eighth. The eighth that
 * follows is sent back three times (five iterations) and the one after it twice (four): so
 * the third attempt accepted is a quarter, and the fourth the half that is left.
 */
TEST(NonlinearStepTest, AttemptOfFiveIterationsDoesNotLengthenTheNext) {
  constexpr double STEP = 1.0e-6;
  const std::array<int, 5> SENT_BACK = {1000, 3, 2, 0, 0};
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(true);
  solver.companions().addCapacitor(2, 0, 1.0e-9);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, 5.0);
        mna.addConductance(1, 2, 1.0e-3);
      });
  std::vector<double> started;
  std::vector<double> accepted;
  int sentBack = 0;
  solver.setNrPreBatchCallback([&](double seconds) {
    started.push_back(seconds);
    sentBack = 0;
  });
  solver.setAttemptAcceptedCallback([&](double seconds) { accepted.push_back(seconds); });
  solver.setAcceptCallback([&](const std::vector<double>& /*solved*/) {
    const int ALLOWED = started.size() <= SENT_BACK.size() ? SENT_BACK[started.size() - 1] : 0;
    if (sentBack < ALLOWED) {
      ++sentBack;
      return false;
    }
    return true;
  });
  solver.prevVoltages().assign(3, 0.0);
  TransientState state;
  state.resize(3, 1);
  state.nodeVoltages.assign(3, 0.0);

  ASSERT_EQ(solver.step(STEP, state), TransientStatus::SUCCESS);
  EXPECT_EQ(solver.rejectedAttemptCount(), 1U);
  EXPECT_EQ(solver.newtonIterationCount(), 10U + 5U + 4U + 2U + 2U);
  const std::vector<double> STARTED = {STEP, STEP / 8.0, STEP / 8.0, STEP / 4.0, STEP / 2.0};
  ASSERT_EQ(started.size(), STARTED.size());
  for (std::size_t i = 0; i < STARTED.size(); ++i) {
    EXPECT_DOUBLE_EQ(started[i], STARTED[i]) << i;
  }
  ASSERT_EQ(accepted.size(), STARTED.size() - 1);
  for (std::size_t i = 0; i < accepted.size(); ++i) {
    EXPECT_DOUBLE_EQ(accepted[i], STARTED[i + 1]) << i;
  }
}

namespace {

/**
 * @brief Two sources that turn at every stamp, between +2 V and -2 V on net 1 and between
 * +0.5 V and -0.5 V on net 2, and a net 3 at rest: no iterate settles, net 1 is 4 V from
 * its last value and net 2 is 1 V from its own.
 */
struct TwoTurningSources {
  TransientSolver solver{4};
  TransientState state;
  double sign = 1.0;

  TwoTurningSources() {
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStatefulStampCallbackSparse(
        [this](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          sign = -sign;
          mna.addVoltageSource(1, 0, 2.0 * sign);
          mna.addVoltageSource(2, 0, 0.5 * sign);
          mna.addConductance(3, 0, 1.0e-3);
        });
    solver.prevVoltages().assign(4, 0.0);
    state.resize(4, 2);
    state.nodeVoltages.assign(4, 0.0);
  }
};

} // namespace

/**
 * @test A step that does not converge names the net furthest from settling among all of
 * them, not the last one looked at, whether it was refused or cut to the shortest attempt.
 */
TEST(NonlinearStepTest, FailedStepNamesTheNetFurthestFromSettling) {
  for (const bool CUTTING : {false, true}) {
    TwoTurningSources rig;
    rig.solver.setStepCutting(CUTTING);
    rig.solver.setRequireConvergence(!CUTTING);
    EXPECT_EQ(rig.solver.step(1.0e-6, rig.state), TransientStatus::ERROR_CONVERGENCE) << CUTTING;
    EXPECT_EQ(rig.solver.unsettledNet(), 1U) << CUTTING;
    EXPECT_DOUBLE_EQ(rig.solver.unsettledVolts(), 4.0) << CUTTING;
  }
}

/**
 * @test A step that fails leaves the state with the source currents of the last step that
 * was solved, as it leaves it with that step's voltages.
 *
 * A source on a divider is 5 V for one step and 8 V for the next. The second step is
 * refused, by an accept callback that sends every solution back and by a stamp that leaves
 * a row empty: either way the state has the first step's 2.5 V and its 2.5 mA, not the
 * 4 mA of the iterates that were thrown away.
 */
TEST(NonlinearStepTest, FailedStepLeavesTheLastSolvedSourceCurrent) {
  for (const bool UNSOLVABLE : {false, true}) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(true);
    double volts = 5.0;
    int call = 0;
    bool failing = false;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, volts);
          // Every second call of a failing step leaves net 2's row empty.
          if (!(failing && UNSOLVABLE && ++call % 2 == 0)) {
            mna.addConductance(1, 2, 1.0e-3);
            mna.addConductance(2, 0, 1.0e-3);
          }
        });
    solver.setAcceptCallback([&](const std::vector<double>&) { return !(failing && !UNSOLVABLE); });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    state.nodeVoltages.assign(3, 0.0);
    ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
    const double SOLVED = state.branchCurrents[0];
    EXPECT_NEAR(std::abs(SOLVED), 2.5e-3, 1e-12);

    volts = 8.0;
    failing = true;
    EXPECT_EQ(solver.step(1.0e-6, state),
              UNSOLVABLE ? TransientStatus::ERROR_STEP_FAILED : TransientStatus::ERROR_CONVERGENCE);
    EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9) << UNSOLVABLE;
    EXPECT_DOUBLE_EQ(state.branchCurrents[0], SOLVED) << UNSOLVABLE;
  }
}

/**
 * @test No net moves by more than the damping voltage in one iteration, so a step's
 * iterations bound how far a net can travel in it: a source stepped to 100 V on a divider
 * is not followed in ten iterations at 5 V (the step fails to converge), and is followed
 * at 40 V, to 50 V on the midpoint.
 */
TEST(NonlinearStepTest, DampingVoltageBoundsHowFarAStepCarriesANet) {
  const auto RUN = [](double dampingVolts) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(true);
    solver.setNewtonDampingVolts(dampingVolts);
    solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, 100.0);
          mna.addConductance(1, 2, 1.0e-3);
          mna.addConductance(2, 0, 1.0e-3);
        });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    state.nodeVoltages.assign(3, 0.0);
    const TransientStatus STATUS = solver.step(1.0e-6, state);
    return std::pair{STATUS, state.nodeVoltages[2]};
  };
  EXPECT_EQ(RUN(5.0).first, TransientStatus::ERROR_CONVERGENCE);
  const auto FOLLOWED = RUN(40.0);
  EXPECT_EQ(FOLLOWED.first, TransientStatus::SUCCESS);
  EXPECT_NEAR(FOLLOWED.second, 50.0, 1e-9);
}

/**
 * @test A solve whose stamp deferred convergence is never the accepted one.
 *
 * A linear divider is solved exactly by one iteration and confirmed by the
 * next. A stamp that defers on the confirming solve and on the @p deferrals
 * - 1 after it costs exactly that many iterations more, in a transient step
 * and in the first stage of the operating point alike, and the answer is
 * the same.
 */
TEST(NonlinearOperatingPointTest, DeferredSolveIsNotAccepted) {
  const auto ITERATIONS = [](int deferrals, bool operatingPoint) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    int call = 0;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, 5.0);
          mna.addConductance(1, 2, 1.0e-3);
          mna.addConductance(2, 0, 1.0e-3);
          ++call;
          if (call >= 2 && call < 2 + deferrals) {
            solver.deferConvergence();
          }
        });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    if (operatingPoint) {
      EXPECT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS);
    } else {
      EXPECT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
    }
    EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9);
    return solver.newtonIterationCount();
  };
  const std::size_t STEP = ITERATIONS(0, false);
  EXPECT_EQ(STEP, 2U);
  EXPECT_EQ(ITERATIONS(1, false), STEP + 1);
  EXPECT_EQ(ITERATIONS(4, false), STEP + 4);

  const std::size_t POINT = ITERATIONS(0, true);
  EXPECT_EQ(ITERATIONS(1, true), POINT + 1);
  EXPECT_EQ(ITERATIONS(4, true), POINT + 4);
}

/**
 * @test Gmin stepping finds a ratioed inverter's operating point from a wrong start.
 *
 * Reference: the root of load current = driver current by bisection,
 * 0.200789197 V with the input high. With the input low the load is the
 * only conducting device and the output rests where it cuts off, 3.83 V
 * less the 70 uV at which it carries the leakage through the off driver.
 */
TEST(NonlinearOperatingPointTest, RatioedInverterFromWrongStart) {
  struct Case {
    double vin;
    double vout;
  };
  for (const Case& c : {Case{5.0, 0.200789197}, Case{0.0, 3.83}}) {
    for (const auto& [name, stamp] :
         {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
      std::vector<Fet> fets;
      addInverter(fets, 2, 3);
      const OperatingPoint OP =
          operatingPoint(4, {{SUPPLY, 5.0}, {2, c.vin}}, fets, {0.0, 5.0, c.vin, 0.8}, stamp);
      ASSERT_EQ(OP.status, TransientStatus::SUCCESS) << name << ", input " << c.vin;
      EXPECT_NEAR(OP.v[3], c.vout, 1e-3) << name << ", input " << c.vin;
    }
  }
}

/**
 * @test Gmin stepping finds the operating point of an inverter chain from every output at 0.8 V.
 *
 * The start that the transient above needed step cutting to leave. Same
 * references: 0.200789 V, then 3.83 V and 0.282751 V alternating.
 */
TEST(NonlinearOperatingPointTest, InverterChainFromMidLevels) {
  for (const std::size_t STAGES : {std::size_t{8}, std::size_t{64}}) {
    for (const auto& [name, stamp] :
         {std::pair<const char*, StampFn>{"plain", stampPlain}, {"as grid", stampAsGrid}}) {
      const NetID INPUT = 2;
      const std::size_t NETS = STAGES + 3;
      std::vector<Fet> fets;
      std::vector<double> start(NETS, 0.8);
      start[0] = 0.0;
      start[SUPPLY] = 5.0;
      start[INPUT] = 5.0;
      for (std::size_t k = 0; k < STAGES; ++k) {
        addInverter(fets, static_cast<NetID>(k == 0 ? INPUT : 2 + k), static_cast<NetID>(3 + k));
      }
      const OperatingPoint OP =
          operatingPoint(NETS, {{SUPPLY, 5.0}, {INPUT, 5.0}}, fets, start, stamp);
      ASSERT_EQ(OP.status, TransientStatus::SUCCESS) << name << ", " << STAGES << " stages";
      for (std::size_t k = 0; k < STAGES; ++k) {
        const double EXPECTED = k == 0 ? 0.200789197 : (k % 2 == 1 ? 3.83 : 0.282750979);
        EXPECT_NEAR(OP.v[3 + k], EXPECTED, 1e-3) << name << ", stage " << k << " of " << STAGES;
      }
    }
  }
}

/* ----------------------------- A Gate From The 4004 Netlist ----------------------------- */

namespace {

/**
 * @brief Is the DAA decode line of the 4004 netlist asserted for this instruction-register value?
 *
 * The line as the netlist has it: a load to the supply and five devices to
 * ground, gated by OPA.2, ~OPA.0, ~OPA.1, ~OPA.3 and ~OPE (false while an
 * accumulator-group instruction is decoded). True is the supply level and a
 * device conducts when its gate is high.
 */
bool daaLineAsserted(unsigned opa) {
  const std::array<bool, 5> GATE_TRUE = {((opa >> 2) & 1U) == 1U, (opa & 1U) == 0U,
                                         ((opa >> 1) & 1U) == 0U, ((opa >> 3) & 1U) == 0U, false};
  const NetID LINE = 7;
  std::vector<std::pair<NetID, double>> held = {{SUPPLY, 5.0}};
  std::vector<double> start(8, 2.5);
  start[0] = 0.0;
  start[SUPPLY] = 5.0;
  std::vector<Fet> fets;
  for (NetID g = 0; g < 5; ++g) {
    const NetID GATE = 2 + g;
    const double LEVEL = GATE_TRUE[g] ? 5.0 : 0.0;
    held.emplace_back(GATE, LEVEL);
    start[GATE] = LEVEL;
    fets.push_back(Fet{.drain = LINE, .gate = GATE, .source = 0});
  }
  // The load as the netlist writes it: gate tied to the supply.
  fets.push_back(Fet{.drain = SUPPLY, .gate = SUPPLY, .source = LINE, .params = NARROW_FET});
  const OperatingPoint OP = operatingPoint(8, held, fets, start, stampPlain);
  EXPECT_EQ(OP.status, TransientStatus::SUCCESS) << "OPA " << opa;
  return OP.v[LINE] > 2.5;
}

} // namespace

/**
 * @test The netlist's DAA decode line, solved as a circuit, decodes opcode FB and no other.
 *
 * Reference: the published instruction set, DAA = 0xFB. The line is
 * asserted for OPA = 1011 alone.
 */
TEST(NonlinearOperatingPointTest, DecodeLineOfFivePullDownsIsHighForItsOpcodeAlone) {
  for (unsigned opa = 0; opa < 16; ++opa) {
    EXPECT_EQ(daaLineAsserted(opa), opa == 0xBU) << "OPA " << opa;
  }
}

/**
 * @test An operating point that is not found names the net furthest from settling, not the
 * last net that was unsettled.
 */
TEST(NonlinearOperatingPointTest, NotFoundNamesTheNetFurthestFromSettling) {
  TwoTurningSources rig;
  EXPECT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(rig.solver.unsettledNet(), 1U);
  EXPECT_DOUBLE_EQ(rig.solver.unsettledVolts(), 4.0);
}

namespace {

/** @brief A source of @p volts on two 1 kOhm in series: net 2 is at half of it. */
void stampDivider(MnaSystemSparse& mna, double volts) {
  mna.addVoltageSource(1, 0, volts);
  mna.addConductance(1, 2, 1.0e-3);
  mna.addConductance(2, 0, 1.0e-3);
}

} // namespace

/**
 * @test The operating point asks the accept callback, and goes on from a solution the
 * callback sends back.
 *
 * A divider whose source is 3 V until the callback has been shown a solution and 5 V from
 * then on. The callback sends the first solution back: the operating point is the 5 V one.
 */
TEST(NonlinearOperatingPointTest, SolutionTheAcceptCallbackSendsBackIsSolvedAgain) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  bool shown = false;
  solver.setStatefulStampCallbackSparse(
      [&shown](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        stampDivider(mna, shown ? 5.0 : 3.0);
      });
  solver.setAcceptCallback([&shown](const std::vector<double>& /*solved*/) {
    const bool SEEN_BEFORE = shown;
    shown = true;
    return SEEN_BEFORE;
  });
  solver.prevVoltages().assign(3, 0.0);
  TransientState state;
  ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9);
}

/**
 * @test computeOperatingPoint() without a sparse stamp callback, or with a floor that is not
 * above zero, not a number, or too large for the first stage's ten decades above it to be
 * finite, is a configuration error and solves nothing.
 */
TEST(NonlinearOperatingPointTest, NoStampOrNoFloorIsAConfigurationError) {
  TransientState state;
  TransientSolver bare(3);
  bare.setSparse(true);
  EXPECT_EQ(bare.computeOperatingPoint(state), TransientStatus::ERROR_INVALID_CONFIG);

  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        stampDivider(mna, 5.0);
      });
  EXPECT_EQ(solver.computeOperatingPoint(state, 0.0), TransientStatus::ERROR_INVALID_CONFIG);
  EXPECT_EQ(solver.computeOperatingPoint(state, -1.0e-12), TransientStatus::ERROR_INVALID_CONFIG);
  for (const double FLOOR : {std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity(), 1.0e300}) {
    EXPECT_EQ(solver.computeOperatingPoint(state, FLOOR), TransientStatus::ERROR_INVALID_CONFIG)
        << FLOOR;
  }
  EXPECT_EQ(solver.newtonIterationCount(), 0U);
  EXPECT_EQ(solver.computeOperatingPoint(state, 1.0e-12), TransientStatus::SUCCESS);
}

/**
 * @test The operating point starts a net it has no voltage for from 0 V, and refuses more
 * starting voltages than the circuit has nets.
 *
 * Ground and two nets, 5 V across two equal resistors. With no starting voltage, one, two
 * and three, the first stamp is given the voltages there were and 0 V for the rest, the
 * operating point is found and prevVoltages() holds one voltage for each net. With five the
 * call is a configuration error: nothing is stamped and the five are as they were.
 */
TEST(NonlinearOperatingPointTest, StartingVoltagesAreFilledToTheCircuitAndNoMoreAreTaken) {
  for (const std::size_t GIVEN : {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{3}}) {
    TransientSolver solver(3);
    solver.setSparse(true);
    std::vector<double> first;
    int stamps = 0;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& v) {
          if (stamps++ == 0) {
            first = v;
          }
          stampDivider(mna, 5.0);
        });
    solver.prevVoltages().assign(GIVEN, 0.75);
    TransientState state;
    ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS) << GIVEN;
    std::vector<double> started(3, 0.0);
    std::fill_n(started.begin(), GIVEN, 0.75);
    EXPECT_EQ(first, started) << GIVEN;
    ASSERT_EQ(state.nodeVoltages.size(), 3U) << GIVEN;
    EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9) << GIVEN;
    ASSERT_EQ(solver.prevVoltages().size(), 3U) << GIVEN;
    EXPECT_NEAR(solver.prevVoltages()[2], 2.5, 1e-9) << GIVEN;
  }

  TransientSolver solver(3);
  solver.setSparse(true);
  int stamps = 0;
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        ++stamps;
        stampDivider(mna, 5.0);
      });
  solver.prevVoltages().assign(5, 0.75);
  TransientState state;
  state.nodeVoltages = {0.0, 0.25, 0.5};
  EXPECT_EQ(solver.computeOperatingPoint(state), TransientStatus::ERROR_INVALID_CONFIG);
  EXPECT_EQ(stamps, 0);
  EXPECT_EQ(solver.prevVoltages(), std::vector<double>(5, 0.75));
  EXPECT_EQ(state.nodeVoltages, (std::vector<double>{0.0, 0.25, 0.5}));
  EXPECT_EQ(solver.newtonIterationCount(), 0U);
}

/**
 * @test An operating point that is found is written to the state, source currents with it,
 * and is where the reactive elements start from: a step taken from it stays on it.
 *
 * A 5 V divider of two 1 kOhm with 1 uF across the lower one: 2.5 V and 2.5 mA. A step of
 * 1 us with the capacitor still at the 0 V it was added with would leave the net at 5 mV.
 */
TEST(NonlinearOperatingPointTest, FoundPointIsWrittenToTheStateAndStartsTheReactiveElements) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.companions().addCapacitor(2, 0, 1.0e-6);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        stampDivider(mna, 5.0);
      });
  solver.prevVoltages().assign(3, 0.0);
  TransientState state;
  ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS);
  ASSERT_EQ(state.nodeVoltages.size(), 3U);
  ASSERT_EQ(state.branchCurrents.size(), 1U);
  EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9);
  EXPECT_NEAR(std::abs(state.branchCurrents[0]), 2.5e-3, 1e-12);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9);
}

/**
 * @test An inductor is a short at the operating point, and starts the step after it with the
 * current it carries there.
 *
 * 5 V through 1 kOhm onto 1 mH to ground. The inductor at rest is 1000 S: the net is at
 * 5 uV and the inductor carries 5 mA. A step of 1 us from there leaves the net at 2.5 uV.
 * Left open, the net would be at the supply's 5 V; started without its current, the step
 * would leave it at 2.5 V.
 */
TEST(NonlinearOperatingPointTest, InductorIsAShortAndStartsWithItsCurrent) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.companions().addInductor(2, 0, 1.0e-3);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, 5.0);
        mna.addConductance(1, 2, 1.0e-3);
      });
  solver.prevVoltages().assign(3, 0.0);
  TransientState state;
  ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[2], 5.0e-6, 1e-9);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[2], 2.5e-6, 1e-9);
}

/**
 * @test A capacitance the accept callback changes is solved with after the
 *       restart it asks for, and not before the next attempt without one.
 *
 * 5 V through 1 kOhm onto a capacitor at 0 V, one backward Euler step of
 * 1 us: the net comes to 5 G / (G + C / dt), 2.5 V with 1 nF and 1.25 V
 * with 3 nF. The callback is shown 2.5 V, makes the capacitor 3 nF and
 * sends the solution back. Asking for a restart, the step ends at 1.25 V.
 * Not asking, the attempt goes on with the stamps it began with and ends
 * at 2.5 V.
 */
TEST(NonlinearStepTest, ReactiveStampsAreTakenAgainAtARestart) {
  const auto RUN = [](bool restart) {
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    const std::size_t CAPACITOR = solver.companions().addCapacitor(2, 0, 1.0e-9);
    solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, 5.0);
          mna.addConductance(1, 2, 1.0e-3);
        });
    bool changed = false;
    solver.setAcceptCallback([&](const std::vector<double>& solved) {
      if (changed) {
        return true;
      }
      EXPECT_NEAR(solved[2], 2.5, 1e-9);
      solver.companions().capacitor(CAPACITOR).capacitance = 3.0e-9;
      changed = true;
      if (restart) {
        solver.restartIterations();
      }
      return false;
    });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    state.nodeVoltages.assign(3, 0.0);
    EXPECT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
    return state.nodeVoltages[2];
  };
  EXPECT_NEAR(RUN(true), 1.25, 1e-9);
  EXPECT_NEAR(RUN(false), 2.5, 1e-9);
}

/* ----------------------------- Settling Is Judged By The Solve ----------------------------- */

namespace {

/** @brief A sparse Newton solver of ground and net 1, with a state to solve into. */
struct OneNet {
  explicit OneNet(bool cutting) : solver(2) {
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(cutting);
    state.resize(2, 1);
  }

  TransientSolver solver;
  TransientState state;
};

/** @brief A 1 V source on net 1 with 1 S to ground: 1 V and 1 A, whatever the net was at. */
void stampVoltAndSiemens(MnaSystemSparse& mna, double scale) {
  mna.addVoltageSource(1, 0, scale);
  mna.addConductance(1, 0, 1.0);
}

} // namespace

/**
 * @test An iteration whose update the damping voltage scaled down is not the converged one.
 *
 * A 1 V source on a net at 0 V with a damping voltage of half a microvolt, under the
 * tolerance of one: every iterate moves by less than the tolerance and is nowhere near the
 * source. With step cutting the step is refused and nothing of it is left. Without, its
 * last iterate is accepted and counted as not converged. In neither is the accept callback
 * asked about an iterate, and neither reports the source's volt. A damping voltage the
 * first move just fits, or just misses, holds nothing back in the end: the source is
 * reached, confirmed and accepted, with its ampere.
 */
TEST(NonlinearStepTest, DampedUpdateIsNotTheConvergedOne) {
  struct Run {
    TransientStatus status;
    double volts;
    double amperes;
    double time;
    int asked;
    int accepted;
    std::size_t unconverged;
  };
  const auto RUN = [](bool cutting, double dampingVolts) {
    OneNet rig(cutting);
    rig.solver.setNewtonDampingVolts(dampingVolts);
    int asked = 0;
    int accepted = 0;
    rig.solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          stampVoltAndSiemens(mna, 1.0);
        });
    rig.solver.setAcceptCallback([&](const std::vector<double>&) {
      ++asked;
      return true;
    });
    rig.solver.setAttemptAcceptedCallback([&](double) { ++accepted; });
    const TransientStatus STATUS = rig.solver.step(1.0e-6, rig.state);
    return Run{STATUS,
               rig.state.nodeVoltages[1],
               rig.state.branchCurrents[0],
               rig.solver.time(),
               asked,
               accepted,
               rig.solver.unconvergedStepCount()};
  };

  const Run REFUSED = RUN(true, 0.5e-6);
  EXPECT_EQ(REFUSED.status, TransientStatus::ERROR_CONVERGENCE);
  EXPECT_DOUBLE_EQ(REFUSED.volts, 0.0);
  EXPECT_DOUBLE_EQ(REFUSED.amperes, 0.0);
  EXPECT_DOUBLE_EQ(REFUSED.time, 0.0);
  EXPECT_EQ(REFUSED.asked, 0);
  EXPECT_EQ(REFUSED.accepted, 0);

  const Run PERMITTED = RUN(false, 0.5e-6);
  EXPECT_EQ(PERMITTED.status, TransientStatus::SUCCESS);
  EXPECT_EQ(PERMITTED.unconverged, 1U);
  EXPECT_NEAR(PERMITTED.volts, 10.0 * 0.5e-6, 1e-12); // ten iterations of half a microvolt
  EXPECT_EQ(PERMITTED.asked, 0);
  EXPECT_EQ(PERMITTED.accepted, 1);

  for (const double FITS : {1.0, 0.999}) {
    const Run SOLVED = RUN(true, FITS);
    EXPECT_EQ(SOLVED.status, TransientStatus::SUCCESS) << FITS;
    EXPECT_DOUBLE_EQ(SOLVED.volts, 1.0) << FITS;
    EXPECT_DOUBLE_EQ(std::abs(SOLVED.amperes), 1.0) << FITS;
    EXPECT_DOUBLE_EQ(SOLVED.time, 1.0e-6) << FITS;
    EXPECT_EQ(SOLVED.asked, 1) << FITS;
    EXPECT_EQ(SOLVED.accepted, 1) << FITS;
    EXPECT_EQ(SOLVED.unconverged, 0U) << FITS;
  }
}

/**
 * @test An update that damping scaled down is not the solution, though the solve was within
 *       the tolerance of the iterate.
 *
 * A 1 V source on a net 0.35 mV below it, inside the tolerance of a millivolt, with a
 * damping voltage of 0.1 mV. Three iterations are scaled to 0.1 mV each and the fourth
 * fits: the step ends on the source's volt itself, not 0.25 mV short of it.
 */
TEST(NonlinearStepTest, UpdateDampedWithinTheToleranceIsNotTheSolution) {
  OneNet rig(true);
  rig.solver.setNewtonDampingVolts(0.1e-3);
  rig.solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        stampVoltAndSiemens(mna, 1.0);
      });
  rig.solver.prevVoltages() = {0.0, 1.0 - 0.35e-3};
  rig.state.nodeVoltages[1] = 1.0 - 0.35e-3;
  ASSERT_EQ(rig.solver.step(1.0e-6, rig.state), TransientStatus::SUCCESS);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 1.0);
  EXPECT_EQ(rig.solver.newtonIterationCount(), 4U);
}

/**
 * @test The nets are judged where a limiting callback leaves them.
 *
 * A 1 V source on a net that is at 1 V: the first solve moves nothing. The callback puts
 * the net half a volt off at its first call and leaves it alone after. The first iterate
 * has not settled, the second moves the net back, and the third is the solution.
 */
TEST(NonlinearStepTest, NetsAreJudgedWhereALimitCallbackLeavesThem) {
  OneNet rig(true);
  rig.solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        stampVoltAndSiemens(mna, 1.0);
      });
  int calls = 0;
  rig.solver.setNrLimitCallback([&](std::vector<double>& solved, const std::vector<double>& last) {
    if (++calls == 1) {
      solved[1] = last[1] + 0.5;
    }
  });
  rig.solver.prevVoltages() = {0.0, 1.0};
  rig.state.nodeVoltages[1] = 1.0;
  ASSERT_EQ(rig.solver.step(1.0e-6, rig.state), TransientStatus::SUCCESS);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 1.0);
  EXPECT_EQ(calls, 3);
  EXPECT_EQ(rig.solver.newtonIterationCount(), 3U);
}

/**
 * @test A net the operating point's move limit holds back has not settled.
 *
 * A 1 V source on a net at 0 V. With a limit of half a microvolt and a stamp that does not
 * scale its source, no stage gets anywhere: the operating point is not found, the state is
 * untouched and the net is named with the limit as its last move. With a limit of 5 mV
 * under a tolerance of 10 mV and a source that scales, the stepped sources bring the net
 * there in stages: success is the source's volt and its ampere, not the first few limited
 * moves. A limit the move just fits changes nothing.
 */
TEST(NonlinearOperatingPointTest, NetHeldBackByTheMoveLimitHasNotSettled) {
  {
    OneNet rig(false);
    rig.solver.setOperatingPointMoveLimit(0.5e-6);
    rig.solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          stampVoltAndSiemens(mna, 1.0);
        });
    rig.state.nodeVoltages[1] = 7.0;
    EXPECT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::ERROR_CONVERGENCE);
    EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 7.0);
    EXPECT_DOUBLE_EQ(rig.solver.prevVoltages()[1], 0.0);
    EXPECT_EQ(rig.solver.unsettledNet(), 1U);
    EXPECT_NEAR(rig.solver.unsettledVolts(), 0.5e-6, 1e-18);
  }
  {
    OneNet rig(false);
    ASSERT_TRUE(rig.solver.setNewtonTolerances(0.01, 0.0));
    rig.solver.setOperatingPointMoveLimit(0.005);
    rig.solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          stampVoltAndSiemens(mna, rig.solver.sourceScale());
        });
    ASSERT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::SUCCESS);
    EXPECT_NEAR(rig.state.nodeVoltages[1], 1.0, 1e-12);
    EXPECT_NEAR(std::abs(rig.state.branchCurrents[0]), 1.0, 1e-12);
  }
  // A limit of 0.3 mV under the tolerance of a millivolt: a solve within the tolerance of
  // its iterate that the limit still holds back is not the solution either. The operating
  // point is the source's volt, not a limited move up to the tolerance short of it.
  {
    OneNet rig(false);
    rig.solver.setOperatingPointMoveLimit(0.3e-3);
    rig.solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          stampVoltAndSiemens(mna, rig.solver.sourceScale());
        });
    ASSERT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::SUCCESS);
    EXPECT_NEAR(rig.state.nodeVoltages[1], 1.0, 1e-12);
    EXPECT_NEAR(std::abs(rig.state.branchCurrents[0]), 1.0, 1e-12);
  }
  // A limit of the move itself costs no iteration more than no limit does.
  std::size_t iterationsWithoutLimit = 0;
  for (const double LIMIT : {0.0, 1.0}) {
    OneNet rig(false);
    rig.solver.setOperatingPointMoveLimit(LIMIT);
    rig.solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          stampVoltAndSiemens(mna, 1.0);
        });
    ASSERT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::SUCCESS) << LIMIT;
    EXPECT_NEAR(rig.state.nodeVoltages[1], 1.0, 1e-12) << LIMIT;
    if (LIMIT == 0.0) {
      iterationsWithoutLimit = rig.solver.newtonIterationCount();
    } else {
      EXPECT_EQ(rig.solver.newtonIterationCount(), iterationsWithoutLimit);
    }
  }
}

/**
 * @test A solve whose voltages or source currents are not finite is not a solution.
 *
 * A microsiemens to ground fed 1e305 A solves to a voltage past the range of a double, and
 * a 1e200 V source on 1e200 S to a finite voltage and a current past it. A step of either
 * fails as one that cannot be solved, cut first where step cutting is on, with the state,
 * the time and the callbacks as if it had not been tried; the same circuit fed a microampere
 * is solved to its volt. The operating point of either is refused as well, with the state
 * as it was given.
 */
TEST(NonlinearStepTest, SolveThatIsNotFiniteIsNotASolution) {
  enum class Feed { MICROAMPERE, PAST_RANGE_VOLTS, PAST_RANGE_AMPERES };
  const auto STAMP = [](Feed feed) {
    return [feed](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
      if (feed == Feed::PAST_RANGE_AMPERES) {
        mna.addVoltageSource(1, 0, 1.0e200);
        mna.addConductance(1, 0, 1.0e200);
        return;
      }
      mna.addConductance(1, 0, 1.0e-6);
      mna.addCurrent(1, 0, feed == Feed::PAST_RANGE_VOLTS ? 1.0e305 : 1.0e-6);
    };
  };
  for (const bool CUTTING : {false, true}) {
    for (const Feed FEED : {Feed::PAST_RANGE_VOLTS, Feed::PAST_RANGE_AMPERES}) {
      OneNet rig(CUTTING);
      int accepted = 0;
      rig.solver.setStatefulStampCallbackSparse(STAMP(FEED));
      rig.solver.setAttemptAcceptedCallback([&](double) { ++accepted; });
      rig.state.nodeVoltages[1] = 0.25;
      rig.state.branchCurrents[0] = 0.5;
      EXPECT_EQ(rig.solver.step(1.0e-6, rig.state), TransientStatus::ERROR_STEP_FAILED) << CUTTING;
      EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 0.25) << CUTTING;
      EXPECT_DOUBLE_EQ(rig.state.branchCurrents[0], 0.5) << CUTTING;
      EXPECT_DOUBLE_EQ(rig.solver.time(), 0.0) << CUTTING;
      EXPECT_DOUBLE_EQ(rig.solver.prevVoltages()[1], 0.0) << CUTTING;
      EXPECT_EQ(accepted, 0) << CUTTING;
      EXPECT_EQ(rig.solver.rejectedAttemptCount(), CUTTING ? 6U : 0U);
      EXPECT_EQ(rig.solver.unconvergedStepCount(), 0U) << CUTTING;
      EXPECT_EQ(rig.solver.failedStepCount(), 1U) << CUTTING;
    }
    OneNet rig(CUTTING);
    rig.solver.setStatefulStampCallbackSparse(STAMP(Feed::MICROAMPERE));
    ASSERT_EQ(rig.solver.step(1.0e-6, rig.state), TransientStatus::SUCCESS) << CUTTING;
    EXPECT_NEAR(rig.state.nodeVoltages[1], 1.0, 1e-12) << CUTTING;
  }

  for (const Feed FEED : {Feed::PAST_RANGE_VOLTS, Feed::PAST_RANGE_AMPERES}) {
    OneNet rig(false);
    rig.solver.setStatefulStampCallbackSparse(STAMP(FEED));
    rig.state.nodeVoltages[1] = 0.25;
    EXPECT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::ERROR_DC_FAILED)
        << static_cast<int>(FEED);
    EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 0.25) << static_cast<int>(FEED);
  }
}

/* ----------------------------- Failure Diagnostics ----------------------------- */

/**
 * @test The net and the voltage of a convergence failure are that failure's, written
 * together, and stay until the next one or reset().
 *
 * A step of one iteration onto a 1 V source is refused and names net 1 with its volt. An
 * operating point that is then found leaves both as they are. One that an accept callback
 * sends back every time names what its own last iterates did: the net's move of two
 * nanovolts, far inside the tolerance. reset() clears both.
 */
TEST(NonlinearOperatingPointTest, FailureNetAndVoltsAreOfTheLastConvergenceFailureAlone) {
  OneNet rig(false);
  rig.solver.setRequireConvergence(true);
  rig.solver.setNewtonIterationLimit(1);
  int call = 0;
  bool wobble = false;
  rig.solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, wobble && ++call % 2 == 0 ? 1.0 + 2.0e-9 : 1.0);
        mna.addConductance(1, 0, 1.0);
      });
  ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(rig.solver.unsettledNet(), 1U);
  EXPECT_DOUBLE_EQ(rig.solver.unsettledVolts(), 1.0);

  rig.solver.setNewtonIterationLimit(10);
  ASSERT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::SUCCESS);
  EXPECT_EQ(rig.solver.unsettledNet(), 1U);
  EXPECT_DOUBLE_EQ(rig.solver.unsettledVolts(), 1.0);

  wobble = true;
  rig.solver.setAcceptCallback([](const std::vector<double>&) { return false; });
  ASSERT_EQ(rig.solver.computeOperatingPoint(rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(rig.solver.unsettledNet(), 1U);
  EXPECT_NEAR(rig.solver.unsettledVolts(), 2.0e-9, 1e-15);

  rig.solver.reset();
  EXPECT_EQ(rig.solver.unsettledNet(), 0U);
  EXPECT_DOUBLE_EQ(rig.solver.unsettledVolts(), 0.0);
}

/* ----------------------------- Discarded Attempts ----------------------------- */

namespace {

using sim::electronics::algorithms::companions::CapacitorCompanion;
using sim::electronics::algorithms::companions::InductorCompanion;

/** @brief Every field of two capacitors' histories is the same. */
void expectSameHistory(const CapacitorCompanion& a, const CapacitorCompanion& b) {
  EXPECT_DOUBLE_EQ(a.prevVoltage, b.prevVoltage);
  EXPECT_DOUBLE_EQ(a.prev2Voltage, b.prev2Voltage);
  EXPECT_DOUBLE_EQ(a.current, b.current);
  EXPECT_DOUBLE_EQ(a.prevStep, b.prevStep);
  EXPECT_DOUBLE_EQ(a.lastCharge, b.lastCharge);
}

/** @brief Every field of two inductors' histories is the same. */
void expectSameHistory(const InductorCompanion& a, const InductorCompanion& b) {
  EXPECT_DOUBLE_EQ(a.prevCurrent, b.prevCurrent);
  EXPECT_DOUBLE_EQ(a.prev2Current, b.prev2Current);
  EXPECT_DOUBLE_EQ(a.voltage, b.voltage);
  EXPECT_DOUBLE_EQ(a.prevStep, b.prevStep);
}

/** @brief What a step of a capacitor and an inductor beside a siemens each came to. */
struct StoredPair {
  TransientStatus status;
  double capacitorVolts;
  double inductorVolts;
  CapacitorCompanion capacitor;
  InductorCompanion inductor;
  double capacitorVoltsAfterNext;
  std::size_t overTheBound; ///< Attempts of the first step the bound discarded.
};

/**
 * @brief A farad at 1 V on net 1 and a henry carrying 1 A on net 2, each beside a siemens,
 * stepped by a second under Gear's second-order rule and then by another.
 * @param write The stamp of an attempt that is discarded writes every field of both
 *        histories.
 * @param discard Which attempts of the first step defer convergence: the first, every
 *        one, or none.
 * @param bound Furthest a net may move in an attempt, where above zero. The first attempt
 *        then converges and is discarded for moving further, and it is that attempt's stamp
 *        that writes.
 */
StoredPair stepStoredPair(bool write, int discard, double bound = 0.0) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(true);
  solver.setIntegrationMethod(sim::electronics::algorithms::transient::IntegrationMethod::GEAR2);
  solver.companions().addCapacitor(1, 0, 1.0);
  solver.companions().addInductor(2, 0, 1.0);
  solver.companions().capacitor(0).setInitialVoltage(1.0);
  solver.companions().inductor(0).setInitialCurrent(1.0);
  solver.prevVoltages() = {0.0, 1.0, -1.0};
  solver.setMaxVoltageStep(bound);
  int attempt = 0;
  bool first = true;
  solver.setNrPreBatchCallback([&](double) { ++attempt; });
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addConductance(1, 0, 1.0);
        mna.addConductance(2, 0, 1.0);
        const bool OVER_THE_BOUND = bound > 0.0 && attempt == 1;
        if (!first || !(discard == 2 || (discard == 1 && attempt == 1) || OVER_THE_BOUND)) {
          return;
        }
        if (write) {
          CapacitorCompanion& cap = solver.companions().capacitor(0);
          cap.prevVoltage = 3.0;
          cap.prev2Voltage = 4.0;
          cap.current = 5.0;
          cap.prevStep = 6.0;
          cap.lastCharge = 7.0;
          InductorCompanion& ind = solver.companions().inductor(0);
          ind.prevCurrent = 3.0;
          ind.prev2Current = 4.0;
          ind.voltage = 5.0;
          ind.prevStep = 6.0;
        }
        if (!OVER_THE_BOUND) {
          solver.deferConvergence();
        }
      });
  TransientState state;
  state.resize(3, 0);
  state.nodeVoltages = {0.0, 1.0, -1.0};
  StoredPair result{};
  result.status = solver.step(1.0, state);
  result.overTheBound = solver.voltageStepRejectionCount();
  result.capacitorVolts = state.nodeVoltages[1];
  result.inductorVolts = state.nodeVoltages[2];
  result.capacitor = solver.companions().capacitor(0);
  result.inductor = solver.companions().inductor(0);
  first = false;
  EXPECT_EQ(solver.step(1.0, state), TransientStatus::SUCCESS);
  result.capacitorVoltsAfterNext = state.nodeVoltages[1];
  return result;
}

} // namespace

/**
 * @test What a callback writes to a reactive element's history during an attempt that is
 * discarded goes with the attempt.
 *
 * The first attempt of a step defers convergence and is retried at an eighth. With its
 * stamp writing every field of the capacitor's and the inductor's histories, the step, the
 * histories it leaves and the step after it are those of the same run without the writes.
 * Where every attempt is discarded the step is refused, and the histories are the ones it
 * started with: one value behind each element and no step taken. The same holds of a first
 * attempt that converges and is discarded for moving a net further than the bound allows.
 */
TEST(NonlinearStepTest, DiscardedAttemptLeavesNoHistoryBehind) {
  const StoredPair CLEAN = stepStoredPair(false, 1);
  const StoredPair WRITTEN = stepStoredPair(true, 1);
  ASSERT_EQ(CLEAN.status, TransientStatus::SUCCESS);
  ASSERT_EQ(WRITTEN.status, TransientStatus::SUCCESS);
  // The capacitor discharges and the inductor's current decays: neither is where it began.
  EXPECT_LT(CLEAN.capacitorVolts, 0.9);
  EXPECT_GT(CLEAN.capacitorVolts, 0.1);
  EXPECT_DOUBLE_EQ(WRITTEN.capacitorVolts, CLEAN.capacitorVolts);
  EXPECT_DOUBLE_EQ(WRITTEN.inductorVolts, CLEAN.inductorVolts);
  expectSameHistory(WRITTEN.capacitor, CLEAN.capacitor);
  expectSameHistory(WRITTEN.inductor, CLEAN.inductor);
  EXPECT_DOUBLE_EQ(WRITTEN.capacitorVoltsAfterNext, CLEAN.capacitorVoltsAfterNext);

  const StoredPair REFUSED = stepStoredPair(true, 2);
  EXPECT_EQ(REFUSED.status, TransientStatus::ERROR_CONVERGENCE);
  CapacitorCompanion capacitorAtStart{};
  capacitorAtStart.setInitialVoltage(1.0);
  InductorCompanion inductorAtStart{};
  inductorAtStart.setInitialCurrent(1.0);
  expectSameHistory(REFUSED.capacitor, capacitorAtStart);
  expectSameHistory(REFUSED.inductor, inductorAtStart);
  EXPECT_DOUBLE_EQ(REFUSED.capacitorVolts, 1.0);
  EXPECT_DOUBLE_EQ(REFUSED.capacitorVoltsAfterNext, stepStoredPair(false, 0).capacitorVolts);

  // An attempt that converges and is discarded for moving a net further than the bound.
  const StoredPair BOUNDED = stepStoredPair(false, 0, 0.25);
  const StoredPair BOUNDED_WRITTEN = stepStoredPair(true, 0, 0.25);
  ASSERT_EQ(BOUNDED.status, TransientStatus::SUCCESS);
  ASSERT_EQ(BOUNDED_WRITTEN.status, TransientStatus::SUCCESS);
  EXPECT_GE(BOUNDED.overTheBound, 1U);
  EXPECT_EQ(BOUNDED_WRITTEN.overTheBound, BOUNDED.overTheBound);
  EXPECT_DOUBLE_EQ(BOUNDED_WRITTEN.capacitorVolts, BOUNDED.capacitorVolts);
  EXPECT_DOUBLE_EQ(BOUNDED_WRITTEN.inductorVolts, BOUNDED.inductorVolts);
  expectSameHistory(BOUNDED_WRITTEN.capacitor, BOUNDED.capacitor);
  expectSameHistory(BOUNDED_WRITTEN.inductor, BOUNDED.inductor);
  EXPECT_DOUBLE_EQ(BOUNDED_WRITTEN.capacitorVoltsAfterNext, BOUNDED.capacitorVoltsAfterNext);
}

/**
 * @test What the pre-batch callback writes to a history is in the attempt it precedes, also
 * the attempt that follows a discarded one: the callback runs again before it.
 *
 * A farad beside a siemens, whose callback puts the capacitor at 2 V before every attempt.
 * A step whose first attempt is discarded and retried at an eighth ends where a step that
 * starts at an eighth does.
 */
TEST(NonlinearStepTest, PreBatchWriteToAHistoryIsInTheRetryToo) {
  const auto RUN = [](bool discardFirst) {
    OneNet rig(true);
    rig.solver.companions().addCapacitor(1, 0, 1.0);
    int attempt = 0;
    rig.solver.setNrPreBatchCallback([&](double) {
      ++attempt;
      rig.solver.companions().capacitor(0).prevVoltage = 2.0;
    });
    rig.solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addConductance(1, 0, 1.0);
          if (discardFirst && attempt == 1) {
            rig.solver.deferConvergence();
          }
        });
    if (!discardFirst) {
      rig.solver.setFirstAttempt(0.125);
    }
    EXPECT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS);
    return rig.state.nodeVoltages[1];
  };
  const double STARTED_SHORT = RUN(false);
  EXPECT_GT(STARTED_SHORT, 1.0); // 2 V taken up at every attempt holds it up
  EXPECT_DOUBLE_EQ(RUN(true), STARTED_SHORT);
}

/**
 * @test The first reactive element of a circuit, added by an accept callback that asks for
 * a restart, is in the solve that follows and takes the step.
 *
 * An ampere into a siemens. The callback adds a farad on the net, or sets one that was
 * there at a tenth of that to a farad, restarts and sends the solution back. Either way
 * the step is backward Euler's with the farad, 0.5 V, the capacitor is left at it, and the
 * next step goes on from there to 0.75 V.
 */
TEST(NonlinearStepTest, ReactiveElementAddedAtARestartIsInTheSolveThatFollows) {
  for (const bool PRESENT : {false, true}) {
    OneNet rig(false);
    if (PRESENT) {
      rig.solver.companions().addCapacitor(1, 0, 0.1);
    }
    rig.solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addConductance(1, 0, 1.0);
          mna.addCurrent(1, 0, 1.0);
        });
    int asked = 0;
    rig.solver.setAcceptCallback([&](const std::vector<double>&) {
      if (asked++ != 0) {
        return true;
      }
      if (PRESENT) {
        rig.solver.companions().capacitor(0).capacitance = 1.0;
      } else {
        rig.solver.companions().addCapacitor(1, 0, 1.0);
      }
      rig.solver.restartIterations();
      return false;
    });
    ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS) << PRESENT;
    EXPECT_NEAR(rig.state.nodeVoltages[1], 0.5, 1e-12) << PRESENT;
    EXPECT_NEAR(rig.solver.companions().capacitor(0).prevVoltage, 0.5, 1e-12) << PRESENT;
    ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS) << PRESENT;
    EXPECT_NEAR(rig.state.nodeVoltages[1], 0.75, 1e-12) << PRESENT;
  }
}

/* ----------------------------- The Floor ----------------------------- */

/**
 * @test Every cut of an attempt that does not converge stops at the floor, and what is left
 * of a step when shorter than the floor is attempted once at its own length.
 *
 * A step that starts with an attempt of 1 s has its floor at 1 / 262144 s. It converges up
 * to 1 s and not after. With two, three or eight floors left the attempt of that length is
 * cut to one floor, not to a part of one, and the step ends there for want of convergence.
 * With half a floor left that half is tried and the step ends without a cut. A stamp that
 * cannot be solved after 1 s is cut the same way and ends the step as unsolvable.
 */
TEST(NonlinearStepTest, EveryCutStopsAtTheFloor) {
  struct Run {
    TransientStatus status;
    std::vector<double> floors;
    double time;
    std::size_t rejected;
  };
  const auto RUN = [](double floorsPastOne, bool unsolvable) {
    TransientSolver solver(2);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(true);
    solver.setFirstAttempt(1.0);
    std::vector<double> floors;
    solver.setNrPreBatchCallback([&](double h) { floors.push_back(h * 262144.0); });
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double time, const std::vector<double>& /*v*/) {
          if (time > 1.0) {
            if (unsolvable) {
              return; // net 1's row stays empty
            }
            solver.deferConvergence();
          }
          mna.addConductance(1, 0, 1.0);
        });
    TransientState state;
    const TransientStatus STATUS = solver.step(1.0 + floorsPastOne / 262144.0, state);
    return Run{STATUS, floors, solver.time(), solver.rejectedAttemptCount()};
  };
  for (const double LEFT : {2.0, 3.0, 8.0}) {
    const Run CUT = RUN(LEFT, false);
    EXPECT_EQ(CUT.status, TransientStatus::ERROR_CONVERGENCE) << LEFT;
    EXPECT_EQ(CUT.floors, (std::vector<double>{262144.0, LEFT, 1.0})) << LEFT;
    EXPECT_DOUBLE_EQ(CUT.time, 1.0) << LEFT;
    EXPECT_EQ(CUT.rejected, 1U) << LEFT;
  }
  const Run SHORT = RUN(0.5, false);
  EXPECT_EQ(SHORT.status, TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(SHORT.floors, (std::vector<double>{262144.0, 0.5}));
  EXPECT_DOUBLE_EQ(SHORT.time, 1.0);
  EXPECT_EQ(SHORT.rejected, 0U);

  const Run UNSOLVABLE = RUN(2.0, true);
  EXPECT_EQ(UNSOLVABLE.status, TransientStatus::ERROR_STEP_FAILED);
  EXPECT_EQ(UNSOLVABLE.floors, (std::vector<double>{262144.0, 2.0, 1.0}));
  EXPECT_DOUBLE_EQ(UNSOLVABLE.time, 1.0);
  EXPECT_EQ(UNSOLVABLE.rejected, 1U);
}

/* ----------------------------- Sizes ----------------------------- */

/**
 * @test A state or a set of previous voltages shorter than the circuit has nets is filled
 * before a Newton step reads either, and a longer one of either is refused as it came.
 *
 * Ground and one net, a volt on a siemens, and a step covered in two attempts. The state
 * comes with no voltage, with one and with its two, the previous voltages with one: each
 * time the step is the same and both are left with one voltage per net. A state of five
 * voltages, and previous voltages of five, is a configuration error: nothing is stamped,
 * both are as they came, time has not moved and the step is counted as failed. A step that
 * is refused for want of convergence leaves a state and previous voltages it filled at one
 * voltage per net. A step that is one linear solve takes a longer state as it is.
 */
TEST(NonlinearStepTest, ShorterStateIsFilledAndALongerOneRefused) {
  for (const std::size_t LENGTH : {std::size_t{0}, std::size_t{1}, std::size_t{2}}) {
    OneNet rig(true);
    int asked = 0;
    rig.solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          stampVoltAndSiemens(mna, 1.0);
        });
    // Agreeing at every fifth ask keeps the second attempt as long as the first.
    rig.solver.setAcceptCallback([&](const std::vector<double>&) { return ++asked % 5 == 0; });
    rig.solver.setFirstAttempt(0.5);
    rig.state.nodeVoltages.assign(LENGTH, 0.0);
    rig.solver.prevVoltages().assign(1, 0.0);
    ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS) << LENGTH;
    EXPECT_EQ(asked, 10) << LENGTH;
    ASSERT_EQ(rig.state.nodeVoltages.size(), 2U) << LENGTH;
    EXPECT_EQ(rig.solver.prevVoltages().size(), 2U) << LENGTH;
    EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 1.0) << LENGTH;
    EXPECT_DOUBLE_EQ(rig.solver.prevVoltages()[1], 1.0) << LENGTH;

    // The same state again, at its own length.
    ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS) << LENGTH;
    EXPECT_EQ(rig.state.nodeVoltages.size(), 2U) << LENGTH;
  }

  for (const bool LONG_STATE : {true, false}) {
    for (const bool CUTTING : {true, false}) {
      OneNet rig(CUTTING);
      int stamps = 0;
      rig.solver.setStatefulStampCallbackSparse(
          [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
            ++stamps;
            stampVoltAndSiemens(mna, 1.0);
          });
      const std::vector<double> FIVE(5, 0.25);
      const std::vector<double> TWO = {0.0, 0.5};
      rig.state.nodeVoltages = LONG_STATE ? FIVE : TWO;
      rig.solver.prevVoltages() = LONG_STATE ? TWO : FIVE;
      EXPECT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::ERROR_INVALID_CONFIG);
      EXPECT_EQ(stamps, 0);
      EXPECT_EQ(rig.state.nodeVoltages, LONG_STATE ? FIVE : TWO);
      EXPECT_EQ(rig.solver.prevVoltages(), LONG_STATE ? TWO : FIVE);
      EXPECT_EQ(rig.solver.time(), 0.0);
      EXPECT_EQ(rig.solver.failedStepCount(), 1U);

      // At the circuit's length the same step is taken.
      rig.state.nodeVoltages = TWO;
      rig.solver.prevVoltages() = TWO;
      ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS);
      EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 1.0);
    }
  }

  OneNet rig(false);
  rig.solver.setRequireConvergence(true);
  rig.solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        stampVoltAndSiemens(mna, 1.0);
      });
  rig.solver.setAcceptCallback([](const std::vector<double>&) { return false; });
  rig.state.nodeVoltages.clear();
  rig.solver.prevVoltages().assign(1, 0.0);
  EXPECT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::ERROR_CONVERGENCE);
  ASSERT_EQ(rig.state.nodeVoltages.size(), 2U);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 0.0);
  EXPECT_EQ(rig.solver.prevVoltages(), (std::vector<double>{0.0, 0.0}));

  TransientSolver linear(2);
  linear.setSparse(true);
  linear.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        stampVoltAndSiemens(mna, 1.0);
      });
  TransientState longer;
  longer.nodeVoltages.assign(5, 0.25);
  ASSERT_EQ(linear.step(1.0, longer), TransientStatus::SUCCESS);
  ASSERT_EQ(longer.nodeVoltages.size(), 5U);
  EXPECT_DOUBLE_EQ(longer.nodeVoltages[1], 1.0);
  EXPECT_DOUBLE_EQ(longer.nodeVoltages[4], 0.25);
}

/* ----------------------------- Iterates That Are Not Finite ----------------------------- */

/**
 * @test An iterate the limiting callback leaves at no finite voltage is not a solve.
 *
 * A 1 V source on a siemens, and a limiting callback that puts the net at a voltage that is
 * not a number, or at either infinity. Without step cutting the step is one attempt and is
 * refused as unsolvable. With it the attempt is cut six times, to the floor, and the step
 * is refused there. Neither the accept callback nor the attempt-accepted callback is
 * called, the state, the previous voltages and time are as they were, and the step is not
 * counted as unconverged. A callback that leaves the net where the solve put it is the
 * control: one attempt, accepted at 1 V.
 */
TEST(NonlinearStepTest, IterateTheLimitCallbackLeavesNotFiniteIsNotASolve) {
  const double INFINITE = std::numeric_limits<double>::infinity();
  for (const bool CUTTING : {false, true}) {
    for (const double LEFT_AT :
         {std::numeric_limits<double>::quiet_NaN(), INFINITE, -INFINITE, 1.0}) {
      const bool FINITE = std::isfinite(LEFT_AT);
      OneNet rig(CUTTING);
      int asked = 0;
      int accepted = 0;
      int limited = 0;
      rig.solver.setStatefulStampCallbackSparse(
          [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
            stampVoltAndSiemens(mna, 1.0);
          });
      rig.solver.setAcceptCallback([&](const std::vector<double>&) {
        ++asked;
        return true;
      });
      rig.solver.setAttemptAcceptedCallback([&](double /*h*/) { ++accepted; });
      rig.solver.setNrLimitCallback(
          [&](std::vector<double>& solved, const std::vector<double>& /*last*/) {
            ++limited;
            solved[1] = LEFT_AT;
          });
      const std::vector<double> BEFORE = {0.0, 0.25};
      rig.state.nodeVoltages = BEFORE;
      rig.state.branchCurrents = {0.125};
      rig.solver.prevVoltages() = BEFORE;
      const TransientStatus STATUS = rig.solver.step(1.0, rig.state);
      if (FINITE) {
        EXPECT_EQ(STATUS, TransientStatus::SUCCESS) << CUTTING;
        EXPECT_EQ(accepted, 1) << CUTTING;
        EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 1.0) << CUTTING;
        EXPECT_EQ(rig.solver.time(), 1.0) << CUTTING;
        EXPECT_EQ(rig.solver.failedStepCount(), 0U) << CUTTING;
        continue;
      }
      EXPECT_EQ(STATUS, TransientStatus::ERROR_STEP_FAILED) << LEFT_AT << CUTTING;
      EXPECT_EQ(asked, 0) << LEFT_AT << CUTTING;
      EXPECT_EQ(accepted, 0) << LEFT_AT << CUTTING;
      EXPECT_EQ(limited, CUTTING ? 7 : 1) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.solver.rejectedAttemptCount(), CUTTING ? 6U : 0U) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.state.nodeVoltages, BEFORE) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.state.branchCurrents, std::vector<double>{0.125}) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.solver.prevVoltages(), BEFORE) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.solver.time(), 0.0) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.state.time, 0.0) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.solver.failedStepCount(), 1U) << LEFT_AT << CUTTING;
      EXPECT_EQ(rig.solver.unconvergedStepCount(), 0U) << LEFT_AT << CUTTING;
    }
  }
}

/**
 * @test A damped move that no double holds is not a solve.
 *
 * A net at -1e308 V whose source is at +1e308 V, with a damping voltage of 1 V: the move
 * is past the largest double, and a fraction of it is not a number. With one, two or three
 * iterations allowed, with step cutting and without, the step is refused as unsolvable
 * with the state, the previous voltages and time as they were, the accept callback not
 * asked and the step not counted as unconverged. At 1e100 V the move is a number: without
 * step cutting the last iterate is accepted as it stands, finite, and counted as
 * unconverged, and with it the step is refused for want of convergence.
 */
TEST(NonlinearStepTest, DampedMoveNoDoubleHoldsIsNotASolve) {
  for (const std::size_t LIMIT : {std::size_t{1}, std::size_t{2}, std::size_t{3}}) {
    for (const bool CUTTING : {false, true}) {
      for (const double FAR : {1.0e308, 1.0e100}) {
        const bool HELD = FAR < 1.0e200;
        OneNet rig(CUTTING);
        int asked = 0;
        rig.solver.setStatefulStampCallbackSparse(
            [FAR](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
              mna.addVoltageSource(1, 0, FAR);
            });
        rig.solver.setAcceptCallback([&](const std::vector<double>&) {
          ++asked;
          return true;
        });
        rig.solver.setNewtonDampingVolts(1.0);
        rig.solver.setNewtonIterationLimit(LIMIT);
        const std::vector<double> BEFORE = {0.0, -FAR};
        rig.state.nodeVoltages = BEFORE;
        rig.solver.prevVoltages() = BEFORE;
        const TransientStatus STATUS = rig.solver.step(1.0, rig.state);
        EXPECT_EQ(asked, 0) << LIMIT << CUTTING << FAR;
        EXPECT_TRUE(std::isfinite(rig.state.nodeVoltages[1])) << LIMIT << CUTTING << FAR;
        if (HELD && !CUTTING) {
          EXPECT_EQ(STATUS, TransientStatus::SUCCESS) << LIMIT;
          EXPECT_EQ(rig.solver.unconvergedStepCount(), 1U) << LIMIT;
          EXPECT_EQ(rig.solver.time(), 1.0) << LIMIT;
          continue;
        }
        EXPECT_EQ(STATUS,
                  HELD ? TransientStatus::ERROR_CONVERGENCE : TransientStatus::ERROR_STEP_FAILED)
            << LIMIT << CUTTING;
        EXPECT_EQ(rig.state.nodeVoltages, BEFORE) << LIMIT << CUTTING << FAR;
        EXPECT_EQ(rig.solver.prevVoltages(), BEFORE) << LIMIT << CUTTING << FAR;
        EXPECT_EQ(rig.solver.time(), 0.0) << LIMIT << CUTTING << FAR;
        EXPECT_EQ(rig.solver.unconvergedStepCount(), 0U) << LIMIT << CUTTING << FAR;
        EXPECT_EQ(rig.solver.failedStepCount(), 1U) << LIMIT << CUTTING << FAR;
      }
    }
  }
}

/**
 * @test A solve is not settled against a starting voltage that is not finite.
 *
 * An ampere into a net whose device carries the square of its voltage, so the net rests at
 * 1 V, and whose stamp linearizes no further out than 10 V and no nearer than 0.1 V, as a
 * device that limits its voltage does. From a start that is not a number the first solve
 * is 5.05 V, linearized at 10 V, and no comparison with the start says it moved; from an
 * infinite start the tolerance is infinite. Neither is taken for the solution: the step
 * goes on to 1 V, or, where the damping voltage has to scale an infinite move, is refused
 * as unsolvable with the state as it was. No step ends at 5.05 V.
 */
TEST(NonlinearStepTest, SolveIsNotSettledAgainstAStartThatIsNotFinite) {
  const double INFINITE = std::numeric_limits<double>::infinity();
  for (const double START : {std::numeric_limits<double>::quiet_NaN(), INFINITE, -INFINITE}) {
    for (const bool DAMPED : {true, false}) {
      OneNet rig(false);
      rig.solver.setNewtonIterationLimit(50);
      if (!DAMPED) {
        rig.solver.setNewtonDampingVolts(INFINITE);
      }
      rig.solver.setStatefulStampCallbackSparse(
          [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& v) {
            const double AT = v[1] < 0.1 ? 0.1 : (v[1] < 10.0 ? v[1] : 10.0);
            mna.addConductance(1, 0, 2.0 * AT);
            mna.addCurrent(1, 0, 1.0 + AT * AT);
          });
      rig.state.nodeVoltages = {0.0, 0.25};
      rig.solver.prevVoltages() = {0.0, START};
      const TransientStatus STATUS = rig.solver.step(1.0, rig.state);
      EXPECT_EQ(rig.solver.unconvergedStepCount(), 0U) << START << DAMPED;
      if (std::isinf(START) && DAMPED) {
        EXPECT_EQ(STATUS, TransientStatus::ERROR_STEP_FAILED) << START;
        EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 0.25) << START;
        EXPECT_EQ(rig.solver.time(), 0.0) << START;
        continue;
      }
      EXPECT_EQ(STATUS, TransientStatus::SUCCESS) << START << DAMPED;
      EXPECT_NEAR(rig.state.nodeVoltages[1], 1.0, 1e-5) << START << DAMPED;
    }
  }
}
