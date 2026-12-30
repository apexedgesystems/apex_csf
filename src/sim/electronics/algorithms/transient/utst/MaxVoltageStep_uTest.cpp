/**
 * @file MaxVoltageStep_uTest.cpp
 * @brief Unit tests for the bound on how far a net may move in one attempt of a nonlinear step.
 *
 * One circuit: a 1 pF node at 5 V discharged for 20 ns through one Level 1
 * device (Kp 2e-5 A/V^2, threshold 1 V) whose gate is held at 5 V. The
 * exact value after 20 ns is 1.99791915526 V, by a fourth-order
 * Runge-Kutta integration of dV/dt = -Id(V)/C with 200,000 steps. One
 * backward-Euler step of 20 ns gives 2.34668806854 V, by bisection of the
 * step's equation.
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"
#include "src/sim/electronics/algorithms/transient/inc/TransientSolver.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::algorithms::transient::TransientSolver;
using sim::electronics::algorithms::transient::TransientState;
using sim::electronics::algorithms::transient::TransientStatus;
using sim::electronics::devices::nonlinear::MosfetLevel1;
using sim::electronics::devices::nonlinear::MosfetLevel1Params;

namespace {

constexpr NetID GATE = 1;
constexpr NetID NODE = 2;
constexpr double EXACT_AFTER_20_NS = 1.9979191552591462;
constexpr double ONE_STEP_OF_20_NS = 2.3466880685409626;

/** @brief What one 20 ns step() left. */
struct Discharge {
  double node = 0.0;
  std::size_t shortened = 0;
  std::size_t unconverged = 0;
  std::size_t rejected = 0;             ///< Attempts cut for not converging.
  std::size_t iterations = 0;           ///< Newton iterations of the 20 ns step.
  std::size_t secondStepIterations = 0; ///< Of a second 20 ns step, when one was taken.
  double afterSecondStep = 0.0;
  TransientStatus status = TransientStatus::SUCCESS;
};

/**
 * @brief Discharge the node in one step() call, of 20 ns unless told otherwise.
 * @param bound   Largest move of a net per attempt; 0 for none.
 * @param gateAtStart Gate voltage before the step; the source holds it at 5 V in the step.
 * @param ignoreGate  Leave the gate out of the bound.
 * @param firstAttempt Cap on the step's first attempt; 0 for none.
 * @param nodeAtStart Node voltage before the step.
 * @param seconds The step's length.
 * @param iterationLimit Newton iterations an attempt may take; 0 for the solver's own.
 */
Discharge discharge(double bound, double gateAtStart = 5.0, bool ignoreGate = false,
                    double firstAttempt = 0.0, double nodeAtStart = 5.0, double seconds = 20e-9,
                    std::size_t iterationLimit = 0) {
  const MosfetLevel1Params DEVICE{.Kp = 2e-5, .Vth = 1.0, .lambda = 0.0};
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(true);
  std::vector<bool> ignore(3, false);
  ignore[GATE] = ignoreGate;
  solver.setMaxVoltageStep(bound, ignore);
  if (iterationLimit > 0) {
    solver.setNewtonIterationLimit(iterationLimit);
  }
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& v) {
        mna.addVoltageSource(GATE, 0, 5.0);
        const double VGS = v[GATE];
        const double VDS = v[NODE];
        const auto NOW = MosfetLevel1::stampValues(VGS, VDS, DEVICE);
        mna.addConductance(NODE, 0, NOW.gds + 1e-12);
        mna.addMatrixEntry(NODE, GATE, NOW.gm);
        mna.addCurrent(NODE, 0, -(NOW.id - NOW.gm * VGS - NOW.gds * VDS));
      });
  solver.companions().addCapacitor(NODE, 0, 1e-12);
  const std::vector<double> START = {0.0, gateAtStart, nodeAtStart};
  solver.prevVoltages() = START;
  solver.companions().initializeFromDC(START);
  TransientState state;
  state.resize(3, 1);
  state.nodeVoltages = START;

  Discharge result;
  solver.setFirstAttempt(firstAttempt);
  result.status = solver.step(seconds, state);
  result.node = state.nodeVoltages[NODE];
  result.iterations = solver.newtonIterationCount();
  result.rejected = solver.rejectedAttemptCount();
  if (firstAttempt > 0.0) {
    // A second step, to show the cap was for the first one only.
    (void)solver.step(seconds, state);
    result.secondStepIterations = solver.newtonIterationCount() - result.iterations;
    result.afterSecondStep = state.nodeVoltages[NODE];
  }
  result.shortened = solver.voltageStepRejectionCount();
  result.unconverged = solver.unconvergedStepCount();
  return result;
}

/**
 * @brief A 1 nF node at 5 V with 1 kOhm to ground, on the nonlinear path: one backward-Euler
 * attempt of length h leaves v / (1 + h / 1 us). The length of every accepted attempt is kept.
 */
struct RcDischarge {
  TransientSolver solver{2};
  TransientState state;
  std::vector<double> accepted;

  explicit RcDischarge(bool stepCutting) {
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(stepCutting);
    solver.setStatefulStampCallbackSparse(
        [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addConductance(1, 0, 1e-3);
        });
    solver.setAttemptAcceptedCallback([this](double seconds) { accepted.push_back(seconds); });
    solver.companions().addCapacitor(1, 0, 1e-9);
    const std::vector<double> START = {0.0, 5.0};
    solver.prevVoltages() = START;
    solver.companions().initializeFromDC(START);
    state.resize(2, 0);
    state.nodeVoltages = START;
  }
};

} // namespace

/** @test Without a bound the 20 ns are one backward-Euler step, 0.35 V from the exact value. */
TEST(MaxVoltageStepTest, WithoutBoundTheStepIsTakenWhole) {
  const Discharge RESULT = discharge(0.0);
  EXPECT_EQ(RESULT.status, TransientStatus::SUCCESS);
  EXPECT_EQ(RESULT.unconverged, 0U);
  EXPECT_EQ(RESULT.shortened, 0U);
  EXPECT_NEAR(RESULT.node, ONE_STEP_OF_20_NS, 1e-6);
}

/** @test With a 0.25 V bound the same call lands within 0.06 V of the exact value. */
TEST(MaxVoltageStepTest, BoundShortensAttemptsAndTracksTheExactValue) {
  const Discharge RESULT = discharge(0.25);
  EXPECT_EQ(RESULT.status, TransientStatus::SUCCESS);
  EXPECT_EQ(RESULT.unconverged, 0U);
  EXPECT_GT(RESULT.shortened, 0U);
  EXPECT_NEAR(RESULT.node, EXACT_AFTER_20_NS, 0.06);
}

/** @test A tighter bound lands closer. */
TEST(MaxVoltageStepTest, TighterBoundIsCloser) {
  const double LOOSE = std::fabs(discharge(0.5).node - EXACT_AFTER_20_NS);
  const double TIGHT = std::fabs(discharge(0.1).node - EXACT_AFTER_20_NS);
  EXPECT_LT(TIGHT, LOOSE);
  EXPECT_LT(TIGHT, 0.03);
}

/**
 * @test A net a source steps does not hold the step back when it is left out of the bound.
 *
 * The gate starts at 0 V and its source holds it at 5 V: it moves 5 V in
 * the first attempt whatever the attempt's length. Left out of the bound,
 * the result is that of the gate having been at 5 V all along. Looked at,
 * the step still completes: attempts shorten to the floor and are accepted
 * there.
 */
TEST(MaxVoltageStepTest, SteppedNetLeftOutOfTheBound) {
  const Discharge ALL_ALONG = discharge(0.25);
  const Discharge LEFT_OUT = discharge(0.25, 0.0, true);
  EXPECT_EQ(LEFT_OUT.status, TransientStatus::SUCCESS);
  EXPECT_NEAR(LEFT_OUT.node, ALL_ALONG.node, 0.02);

  const Discharge LOOKED_AT = discharge(0.25, 0.0, false);
  EXPECT_EQ(LOOKED_AT.status, TransientStatus::SUCCESS);
  EXPECT_GT(LOOKED_AT.shortened, LEFT_OUT.shortened);
  EXPECT_NEAR(LOOKED_AT.node, EXACT_AFTER_20_NS, 0.06);
}

/** @test Without step cutting a bound does nothing: the step is one attempt of its length. */
TEST(MaxVoltageStepTest, BoundIsNotAppliedWithoutStepCutting) {
  RcDischarge rig(false);
  rig.solver.setMaxVoltageStep(0.25);
  ASSERT_EQ(rig.solver.step(1e-6, rig.state), TransientStatus::SUCCESS);
  EXPECT_EQ(rig.solver.voltageStepRejectionCount(), 0U);
  ASSERT_EQ(rig.accepted.size(), 1U);
  EXPECT_DOUBLE_EQ(rig.accepted[0], 1e-6);
  EXPECT_NEAR(rig.state.nodeVoltages[1], 2.5, 1e-9);
}

/**
 * @test An attempt that moved a net by half the bound or more does not lengthen the next.
 *
 * Bound 1 V, one step of 1 us (the time constant) from 5 V. The whole step would move the
 * node 2.5 V and is retried at 0.32 of its length; that would move it 1.21 V and is halved.
 * Four attempts of 0.16 us are then accepted, moving 0.69, 0.59, 0.51 and 0.44 V: only the
 * last is under half the bound, so only after it is the next attempt twice as long. That one
 * moves 0.67 V, and the step ends with the 0.04 us that are left.
 */
TEST(MaxVoltageStepTest, AttemptThatMovesHalfTheBoundDoesNotLengthenTheNext) {
  RcDischarge rig(true);
  rig.solver.setMaxVoltageStep(1.0);
  ASSERT_EQ(rig.solver.step(1e-6, rig.state), TransientStatus::SUCCESS);
  EXPECT_EQ(rig.solver.voltageStepRejectionCount(), 2U);
  EXPECT_EQ(rig.solver.rejectedAttemptCount(), 0U);
  const std::vector<double> EXPECTED = {0.16e-6, 0.16e-6, 0.16e-6, 0.16e-6, 0.32e-6, 0.04e-6};
  ASSERT_EQ(rig.accepted.size(), EXPECTED.size());
  for (std::size_t i = 0; i < EXPECTED.size(); ++i) {
    EXPECT_NEAR(rig.accepted[i], EXPECTED[i], 1e-15) << i;
  }
}

/* ----------------------------- First Attempt ----------------------------- */

/**
 * @test A cap on the first attempt makes the step start short and grow, and lands nearer the
 * exact value than the single step does.
 */
TEST(MaxVoltageStepTest, FirstAttemptCapStartsTheStepShort) {
  const Discharge WHOLE = discharge(0.0);
  const Discharge CAPPED = discharge(0.0, 5.0, false, 1e-9);
  EXPECT_EQ(CAPPED.status, TransientStatus::SUCCESS);
  EXPECT_GT(CAPPED.iterations, WHOLE.iterations);
  EXPECT_LT(std::fabs(CAPPED.node - EXACT_AFTER_20_NS),
            0.5 * std::fabs(WHOLE.node - EXACT_AFTER_20_NS));
}

/**
 * @test The cap is for one step: the step after it costs what an uncapped step from the same
 * state costs, and ends at the same voltage.
 */
TEST(MaxVoltageStepTest, FirstAttemptCapIsForOneStep) {
  const Discharge CAPPED = discharge(0.0, 5.0, false, 1e-9);
  const Discharge FROM_THERE = discharge(0.0, 5.0, false, 0.0, CAPPED.node);
  EXPECT_EQ(CAPPED.secondStepIterations, FROM_THERE.iterations);
  EXPECT_NEAR(CAPPED.afterSecondStep, FROM_THERE.node, 1e-9);
}

/**
 * @test A first-attempt cap is taken by a step with step cutting on. A step without it is
 * one attempt of its whole length, and the cap is there for the first step with it.
 */
TEST(MaxVoltageStepTest, FirstAttemptCapWaitsForAStepWithStepCutting) {
  RcDischarge rig(false);
  rig.solver.setFirstAttempt(1e-9);
  ASSERT_EQ(rig.solver.step(1e-6, rig.state), TransientStatus::SUCCESS);
  ASSERT_EQ(rig.accepted.size(), 1U);
  EXPECT_DOUBLE_EQ(rig.accepted[0], 1e-6);

  rig.solver.setStepCutting(true);
  rig.accepted.clear();
  ASSERT_EQ(rig.solver.step(1e-6, rig.state), TransientStatus::SUCCESS);
  ASSERT_GT(rig.accepted.size(), 1U);
  EXPECT_DOUBLE_EQ(rig.accepted[0], 1e-9);
}

/**
 * @test A step that starts short can still be cut: the shortest attempt is a fraction of
 * the step's first attempt, not of the step.
 *
 * One second in one step(), its first attempt capped at 1 ns and three Newton iterations
 * an attempt. The attempts double from 1 ns, and the one of 16 ns, far under the step
 * divided by 262,144 (3.8 us), does not settle in three iterations: it is cut to 2 ns,
 * which does, and the step goes on to its end with the node discharged.
 */
TEST(MaxVoltageStepTest, StepThatStartsShortCanStillBeCut) {
  const Discharge RESULT = discharge(0.0, 5.0, false, 1e-9, 5.0, 1.0, 3);
  EXPECT_EQ(RESULT.status, TransientStatus::SUCCESS);
  EXPECT_EQ(RESULT.rejected, 1U);
  EXPECT_EQ(RESULT.unconverged, 0U);
  EXPECT_NEAR(RESULT.node, 0.0, 1e-9);
}

/**
 * @test reset() clears the count of attempts the bound discarded, and a
 *       first-attempt cap no step has taken: the step after it is taken whole.
 */
TEST(MaxVoltageStepTest, ResetClearsTheBoundsCountAndACapNotTaken) {
  TransientSolver solver(2);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(true);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addConductance(1, 0, 1e-3);
      });
  solver.companions().addCapacitor(1, 0, 1e-9);
  const std::vector<double> START = {0.0, 5.0};
  TransientState state;
  const auto BEGIN = [&] {
    solver.prevVoltages() = START;
    solver.companions().initializeFromDC(START);
    state.resize(2, 0);
    state.nodeVoltages = START;
    state.time = 0.0;
  };

  BEGIN();
  solver.setMaxVoltageStep(0.25);
  ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  ASSERT_GT(solver.voltageStepRejectionCount(), 0U);

  solver.setMaxVoltageStep(0.0);
  solver.setFirstAttempt(1e-9);
  solver.reset();
  EXPECT_EQ(solver.voltageStepRejectionCount(), 0U);

  // One step of one time constant halves the voltage; attempts that start
  // at 1 ns end nearer the exact 5/e.
  BEGIN();
  ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[1], 2.5, 1e-9);
}
