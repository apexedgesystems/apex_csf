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
#include <limits>
#include <numeric>
#include <vector>

using sim::electronics::algorithms::companions::CapacitorCompanion;
using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::algorithms::transient::StepOutcome;
using sim::electronics::algorithms::transient::TransientObserver;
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

/**
 * @test Cuts for the bound stop at the floor, and the attempt there is accepted over it.
 *
 * A source puts a net at 10 V whatever the attempt's length, against a bound of 0.1 V.
 * Each attempt is retried at a sixteenth, the most the bound's rule shortens by, until a
 * sixteenth would be under the floor: that retry is one floor long and is accepted.
 */
TEST(MaxVoltageStepTest, BoundCutsStopAtTheFloorAndTheAttemptThereIsAccepted) {
  TransientSolver solver(2);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(true);
  solver.setMaxVoltageStep(0.1);
  std::vector<double> floors;
  std::vector<double> accepted;
  solver.setNrPreBatchCallback([&](double h) { floors.push_back(h * 262144.0); });
  solver.setAttemptAcceptedCallback([&](double h) { accepted.push_back(h * 262144.0); });
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, 10.0);
        mna.addConductance(1, 0, 1.0);
      });
  TransientState state;
  ASSERT_EQ(solver.step(1.0, state), TransientStatus::SUCCESS);
  ASSERT_GE(floors.size(), 6U);
  const std::vector<double> CUTS = {262144.0, 16384.0, 1024.0, 64.0, 4.0, 1.0};
  for (std::size_t i = 0; i < CUTS.size(); ++i) {
    EXPECT_DOUBLE_EQ(floors[i], CUTS[i]) << i;
  }
  EXPECT_EQ(solver.voltageStepRejectionCount(), 5U);
  ASSERT_FALSE(accepted.empty());
  EXPECT_DOUBLE_EQ(accepted.front(), 1.0);
  EXPECT_EQ(solver.time(), 1.0);
  EXPECT_DOUBLE_EQ(state.nodeVoltages[1], 10.0);
}

/* ----------------------------- Progress ----------------------------- */

namespace {

/** @brief What an observer was told. */
struct Told final : TransientObserver {
  std::vector<StepOutcome> steps;
  std::size_t rejected = 0;

  void onStep(double /*time*/, double /*dt*/, StepOutcome outcome, std::size_t /*iterations*/,
              const std::vector<double>& /*nodeVoltages*/) override {
    steps.push_back(outcome);
  }
  void onAttemptRejected(double /*time*/, double /*attemptLength*/) override { ++rejected; }
};

/**
 * @brief A net at rest with a siemens and a farad to ground, on the nonlinear path with step
 * cutting, that keeps what every attempt was given.
 *
 * Unless @p easy, the accept callback agrees at every fifth ask: an attempt then takes five
 * iterations and does not lengthen the next. After GUARD accepted attempts no solve
 * converges, so a step that would go on without end is refused instead.
 */
struct AtRest {
  static constexpr std::size_t GUARD = 1024;

  TransientSolver solver{2};
  TransientState state;
  Told told;
  std::vector<double> attempted; ///< Length of every attempt.
  std::vector<double> startedAt; ///< time() as each attempt started.
  std::vector<double> accepted;  ///< Length of every attempt accepted.
  int stamps = 0;
  double stampedFor = 0.0; ///< The time the last stamp was given.
  int asked = 0;
  bool unsettled = false; ///< No solve converges.

  explicit AtRest(bool easy = false) {
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(true);
    solver.setObserver(&told);
    solver.setNrPreBatchCallback([this](double h) {
      attempted.push_back(h);
      startedAt.push_back(solver.time());
    });
    solver.setStatefulStampCallbackSparse(
        [this](MnaSystemSparse& mna, double time, const std::vector<double>& /*v*/) {
          ++stamps;
          stampedFor = time;
          mna.addConductance(1, 0, 1.0);
          if (unsettled || accepted.size() >= GUARD) {
            solver.deferConvergence();
          }
        });
    if (!easy) {
      solver.setAcceptCallback([this](const std::vector<double>&) { return ++asked % 5 == 0; });
    }
    solver.setAttemptAcceptedCallback([this](double h) { accepted.push_back(h); });
    solver.companions().addCapacitor(1, 0, 1.0);
    state.resize(2, 0);
  }

  /// Every attempt started later than the one before it.
  [[nodiscard]] bool timeMovedAtEveryAttempt() const {
    for (std::size_t i = 1; i < startedAt.size(); ++i) {
      if (!(startedAt[i] > startedAt[i - 1])) {
        return false;
      }
    }
    return true;
  }
};

} // namespace

/**
 * @test A step has a length above zero that moves time to a finite time: zero, a negative
 * length, one that is not a number or not finite, one lost in the rounding of time() + dt
 * and one that ends past the largest double are refused with nothing stamped, the state
 * and the time as they were, and the step counted and reported as failed. The shortest
 * length that does move time is a step, and so is one that ends on the largest double.
 */
TEST(MaxVoltageStepTest, StepOfNoLengthIsRefusedWithNothingSolved) {
  for (const double LENGTH : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(),
                              std::numeric_limits<double>::infinity()}) {
    AtRest rig;
    rig.state.nodeVoltages[1] = 0.25;
    EXPECT_EQ(rig.solver.step(LENGTH, rig.state), TransientStatus::ERROR_INVALID_CONFIG) << LENGTH;
    EXPECT_EQ(rig.stamps, 0) << LENGTH;
    EXPECT_TRUE(rig.attempted.empty()) << LENGTH;
    EXPECT_EQ(rig.solver.time(), 0.0) << LENGTH;
    EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 0.25) << LENGTH;
    EXPECT_EQ(rig.solver.stepCount(), 1U) << LENGTH;
    EXPECT_EQ(rig.solver.failedStepCount(), 1U) << LENGTH;
    ASSERT_EQ(rig.told.steps.size(), 1U) << LENGTH;
    EXPECT_EQ(rig.told.steps[0], StepOutcome::FAILED) << LENGTH;
  }

  // At 2^20 s time is spaced 2^-32 s apart.
  AtRest rig(true);
  ASSERT_EQ(rig.solver.step(0x1p20, rig.state), TransientStatus::SUCCESS);
  const int STAMPS = rig.stamps;
  EXPECT_EQ(rig.solver.step(0x1p-34, rig.state), TransientStatus::ERROR_INVALID_CONFIG);
  EXPECT_EQ(rig.stamps, STAMPS);
  EXPECT_EQ(rig.solver.time(), 0x1p20);
  ASSERT_EQ(rig.solver.step(0x1p-32, rig.state), TransientStatus::SUCCESS);
  EXPECT_EQ(rig.solver.time(), 0x1p20 + 0x1p-32);

  // From 1e308 s another 1e308 s ends past every double; what is left up to the largest
  // one does not.
  const double LARGEST = std::numeric_limits<double>::max();
  AtRest far(true);
  ASSERT_EQ(far.solver.step(1.0e308, far.state), TransientStatus::SUCCESS);
  const int FAR_STAMPS = far.stamps;
  far.state.nodeVoltages[1] = 0.25;
  EXPECT_EQ(far.solver.step(1.0e308, far.state), TransientStatus::ERROR_INVALID_CONFIG);
  EXPECT_EQ(far.stamps, FAR_STAMPS);
  EXPECT_EQ(far.solver.time(), 1.0e308);
  EXPECT_DOUBLE_EQ(far.state.nodeVoltages[1], 0.25);
  EXPECT_EQ(far.solver.failedStepCount(), 1U);
  ASSERT_EQ(far.solver.step(LARGEST - 1.0e308, far.state), TransientStatus::SUCCESS);
  EXPECT_EQ(far.solver.time(), LARGEST);

  // A step that is one linear solve is refused the same way.
  TransientSolver linear(2);
  int calls = 0;
  linear.setStampCallback([&](MnaSystem& mna, double /*time*/) {
    ++calls;
    mna.addConductance(1, 0, 1.0);
  });
  TransientState state;
  EXPECT_EQ(linear.step(0.0, state), TransientStatus::ERROR_INVALID_CONFIG);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(linear.failedStepCount(), 1U);
}

/**
 * @test A first-attempt cap too short to move time at the step's end is refused before
 * anything is solved, and is spent.
 *
 * A step of 1 s with a cap of 2^-55 s, which 1 s less it rounds back to 1 s: an attempt of
 * that length would leave the step as long as it found it. The step returns
 * ERROR_INVALID_CONFIG with no attempt made, the state, the time and the capacitor's
 * history as they were, and one failed step reported. The step after it is one attempt of
 * its whole length. A cap of an eighth covers the same step in eight attempts.
 */
TEST(MaxVoltageStepTest, CapTooShortToMoveTimeIsRefused) {
  AtRest rig;
  rig.solver.companions().capacitor(0).setInitialVoltage(0.5);
  rig.solver.prevVoltages() = {0.0, 0.5};
  rig.state.nodeVoltages[1] = 0.5;
  const CapacitorCompanion BEFORE = rig.solver.companions().capacitor(0);
  rig.solver.setFirstAttempt(0x1p-55);
  EXPECT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::ERROR_INVALID_CONFIG);
  EXPECT_TRUE(rig.attempted.empty());
  EXPECT_TRUE(rig.accepted.empty());
  EXPECT_EQ(rig.stamps, 0);
  EXPECT_EQ(rig.solver.time(), 0.0);
  EXPECT_DOUBLE_EQ(rig.state.nodeVoltages[1], 0.5);
  const CapacitorCompanion& AFTER = rig.solver.companions().capacitor(0);
  EXPECT_DOUBLE_EQ(AFTER.prevVoltage, BEFORE.prevVoltage);
  EXPECT_DOUBLE_EQ(AFTER.prev2Voltage, BEFORE.prev2Voltage);
  EXPECT_DOUBLE_EQ(AFTER.current, BEFORE.current);
  EXPECT_DOUBLE_EQ(AFTER.prevStep, BEFORE.prevStep);
  EXPECT_DOUBLE_EQ(AFTER.lastCharge, BEFORE.lastCharge);
  EXPECT_EQ(rig.solver.failedStepCount(), 1U);
  ASSERT_EQ(rig.told.steps.size(), 1U);
  EXPECT_EQ(rig.told.steps[0], StepOutcome::FAILED);
  EXPECT_EQ(rig.told.rejected, 0U);

  ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS);
  EXPECT_EQ(rig.attempted, std::vector<double>{1.0});
  EXPECT_EQ(rig.solver.time(), 1.0);

  AtRest eighths;
  eighths.solver.setFirstAttempt(0.125);
  ASSERT_EQ(eighths.solver.step(1.0, eighths.state), TransientStatus::SUCCESS);
  EXPECT_EQ(eighths.accepted, std::vector<double>(8, 0.125));
  EXPECT_TRUE(eighths.timeMovedAtEveryAttempt());
  EXPECT_EQ(eighths.solver.time(), 1.0);
  ASSERT_EQ(eighths.told.steps.size(), 1U);
  EXPECT_EQ(eighths.told.steps[0], StepOutcome::CONVERGED);
}

/**
 * @test Where time is coarse beside the step, no attempt is shorter than time resolves.
 *
 * At 2^20 s time is spaced 2^-32 s apart and a step of 2^-27 s is thirty-two of those. A
 * cap of 2^-31 s, under twice the spacing at the step's end, is refused. A cap of 2^-30 s
 * covers the step in eight attempts, each of which starts later than the one before, and
 * the step ends on its end. With no solve converging, the first attempt is cut once, to
 * the resolution and not to an eighth of itself, and the step is refused there. A whole
 * step shorter than the resolution is one attempt of its length, under a cap or not: at
 * 1 s, a step of 2^-52 s moves time by one spacing.
 */
TEST(MaxVoltageStepTest, AttemptsAreNoShorterThanTimeResolves) {
  const double LATE = 0x1p20;
  const double LENGTH = 0x1p-27;
  const double RESOLUTION = 2.0 * (LATE + LENGTH) * std::numeric_limits<double>::epsilon();
  {
    AtRest rig;
    ASSERT_EQ(rig.solver.step(LATE, rig.state), TransientStatus::SUCCESS);
    rig.attempted.clear();
    rig.solver.setFirstAttempt(0x1p-31);
    EXPECT_EQ(rig.solver.step(LENGTH, rig.state), TransientStatus::ERROR_INVALID_CONFIG);
    EXPECT_TRUE(rig.attempted.empty());
    EXPECT_EQ(rig.solver.time(), LATE);
  }
  {
    AtRest rig;
    ASSERT_EQ(rig.solver.step(LATE, rig.state), TransientStatus::SUCCESS);
    rig.attempted.clear();
    rig.startedAt.clear();
    rig.accepted.clear();
    rig.solver.setFirstAttempt(0x1p-30);
    ASSERT_EQ(rig.solver.step(LENGTH, rig.state), TransientStatus::SUCCESS);
    EXPECT_EQ(rig.accepted, std::vector<double>(8, 0x1p-30));
    EXPECT_TRUE(rig.timeMovedAtEveryAttempt());
    EXPECT_EQ(rig.solver.time(), LATE + LENGTH);
  }
  {
    AtRest rig;
    ASSERT_EQ(rig.solver.step(LATE, rig.state), TransientStatus::SUCCESS);
    rig.attempted.clear();
    rig.unsettled = true;
    rig.solver.setFirstAttempt(0x1p-30);
    EXPECT_EQ(rig.solver.step(LENGTH, rig.state), TransientStatus::ERROR_CONVERGENCE);
    EXPECT_EQ(rig.attempted, (std::vector<double>{0x1p-30, RESOLUTION}));
    EXPECT_EQ(rig.solver.rejectedAttemptCount(), 1U);
    EXPECT_EQ(rig.solver.time(), LATE);
  }
  for (const bool CAPPED : {false, true}) {
    AtRest rig(true);
    ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS) << CAPPED;
    rig.attempted.clear();
    if (CAPPED) {
      rig.solver.setFirstAttempt(1.0);
    }
    ASSERT_EQ(rig.solver.step(0x1p-52, rig.state), TransientStatus::SUCCESS) << CAPPED;
    EXPECT_EQ(rig.attempted, std::vector<double>{0x1p-52}) << CAPPED;
    EXPECT_EQ(rig.solver.time(), 1.0 + 0x1p-52) << CAPPED;
  }
}

/**
 * @test A step ends on its end, whatever its attempts' lengths add up to.
 *
 * A step of 1 s and 2^-41 s more, capped at 1 s: the first attempt is the cap's second, and
 * what it leaves, under a million-millionth of the step, is an attempt of its own. A step
 * of 1 s capped at the double below 1 s, nearer the end than time resolves there: the
 * first attempt ends 2^-51 s short of the end and the second is that length. At 1 s, a
 * step of three spacings of time capped at two and a half cannot be divided into two
 * attempts time resolves and is refused with nothing attempted; uncapped it is one
 * attempt. A step of 1 s capped at 1 s is one attempt: a cap as long as the step changes
 * nothing. A step of 1 s and 2^-45 s more capped at half a second: the second attempt
 * has no cap, and what it would leave is taken with it. A step of 1 s capped at 10 us
 * lengthens attempt by attempt, and one
 * capped at 0.3 s takes three of those and what is left: each ends at 1 s exactly, with
 * attempts that add up to it and time later at every one. From 0.3 s, a step of 0.9 s
 * capped at 0.15 s is attempts of 0.15 s, 0.3 s and the rest. Their lengths added to 0.3 s
 * one by one come to the double above 1.2 s, and so does the last one's length added to the
 * time it started at: the step ends on 0.3 s + 0.9 s, and so does the time its last stamp is
 * given.
 */
TEST(MaxVoltageStepTest, StepEndsOnItsEndWhateverItsAttemptsAddUpTo) {
  const double WITH_TAIL = 1.0 + 0x1p-41;
  AtRest tail(true);
  tail.solver.setFirstAttempt(1.0);
  ASSERT_EQ(tail.solver.step(WITH_TAIL, tail.state), TransientStatus::SUCCESS);
  EXPECT_EQ(tail.attempted, (std::vector<double>{1.0, 0x1p-41}));
  EXPECT_TRUE(tail.timeMovedAtEveryAttempt());
  EXPECT_EQ(tail.solver.time(), WITH_TAIL);
  EXPECT_EQ(tail.state.time, WITH_TAIL);

  AtRest near(true);
  near.solver.setFirstAttempt(std::nextafter(1.0, 0.0));
  ASSERT_EQ(near.solver.step(1.0, near.state), TransientStatus::SUCCESS);
  EXPECT_EQ(near.attempted, (std::vector<double>{1.0 - 0x1p-51, 0x1p-51}));
  EXPECT_TRUE(near.timeMovedAtEveryAttempt());
  EXPECT_EQ(near.solver.time(), 1.0);

  for (const bool CAPPED : {true, false}) {
    AtRest late(true);
    ASSERT_EQ(late.solver.step(1.0, late.state), TransientStatus::SUCCESS) << CAPPED;
    late.attempted.clear();
    if (CAPPED) {
      late.solver.setFirstAttempt(0x1.4p-51);
    }
    EXPECT_EQ(late.solver.step(0x1.8p-51, late.state),
              CAPPED ? TransientStatus::ERROR_INVALID_CONFIG : TransientStatus::SUCCESS);
    EXPECT_EQ(late.attempted, CAPPED ? std::vector<double>{} : std::vector<double>{0x1.8p-51});
    EXPECT_EQ(late.solver.time(), CAPPED ? 1.0 : 1.0 + 0x1.8p-51);
  }

  AtRest whole(true);
  whole.solver.setFirstAttempt(1.0);
  ASSERT_EQ(whole.solver.step(1.0, whole.state), TransientStatus::SUCCESS);
  EXPECT_EQ(whole.attempted, std::vector<double>{1.0});
  EXPECT_EQ(whole.solver.time(), 1.0);

  AtRest halves;
  halves.solver.setFirstAttempt(0.5);
  ASSERT_EQ(halves.solver.step(1.0 + 0x1p-45, halves.state), TransientStatus::SUCCESS);
  EXPECT_EQ(halves.attempted, (std::vector<double>{0.5, 0.5 + 0x1p-45}));
  EXPECT_EQ(halves.solver.time(), 1.0 + 0x1p-45);

  for (const bool EASY : {true, false}) {
    AtRest rig(EASY);
    rig.solver.setFirstAttempt(EASY ? 1.0e-5 : 0.3);
    ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS) << EASY;
    EXPECT_EQ(rig.solver.time(), 1.0) << EASY;
    EXPECT_NEAR(std::accumulate(rig.accepted.begin(), rig.accepted.end(), 0.0), 1.0, 1e-12) << EASY;
    EXPECT_TRUE(rig.timeMovedAtEveryAttempt()) << EASY;
    EXPECT_EQ(rig.accepted.size(), EASY ? 17U : 4U);
  }

  const double FROM = 0.3;
  AtRest later(true);
  ASSERT_EQ(later.solver.step(FROM, later.state), TransientStatus::SUCCESS);
  later.accepted.clear();
  later.attempted.clear();
  later.startedAt.clear();
  later.solver.setFirstAttempt(0.15);
  ASSERT_EQ(later.solver.step(0.9, later.state), TransientStatus::SUCCESS);
  ASSERT_EQ(later.accepted.size(), 3U);
  double summed = FROM;
  for (const double LENGTH : later.accepted) {
    summed += LENGTH;
  }
  // The case is one where the lengths summed miss the end, and so does the last attempt's
  // length added to the time it started at.
  ASSERT_NE(summed, FROM + 0.9);
  ASSERT_NE(later.startedAt.back() + later.attempted.back(), FROM + 0.9);
  EXPECT_EQ(later.solver.time(), FROM + 0.9);
  EXPECT_EQ(later.state.time, FROM + 0.9);
  EXPECT_EQ(later.stampedFor, FROM + 0.9);
}

/**
 * @test What is left of a step, when shorter than the floor, is attempted once at its own
 * length.
 *
 * A step of a second that starts a tenth of a microsecond short of it: the floor is a
 * fraction of that first attempt, far above what is left. The rest is one attempt of its
 * own length. Where it does not converge there is no shorter one: it is not cut, the step
 * is refused for convergence and time stays at the end of the first attempt.
 */
TEST(MaxVoltageStepTest, RestOfAStepShorterThanTheFloorIsAttemptedOnce) {
  const double FIRST = 1.0 - 1.0e-7;
  for (const bool SETTLES : {true, false}) {
    AtRest rig(true);
    rig.solver.setAttemptAcceptedCallback([&rig, SETTLES](double h) {
      rig.accepted.push_back(h);
      rig.unsettled = !SETTLES;
    });
    rig.solver.setFirstAttempt(FIRST);
    EXPECT_EQ(rig.solver.step(1.0, rig.state),
              SETTLES ? TransientStatus::SUCCESS : TransientStatus::ERROR_CONVERGENCE);
    EXPECT_EQ(rig.attempted, (std::vector<double>{FIRST, 1.0 - FIRST})) << SETTLES;
    EXPECT_EQ(rig.startedAt, (std::vector<double>{0.0, FIRST})) << SETTLES;
    EXPECT_EQ(rig.told.rejected, 0U) << SETTLES;
    EXPECT_EQ(rig.solver.rejectedAttemptCount(), 0U) << SETTLES;
    EXPECT_EQ(rig.solver.time(), SETTLES ? 1.0 : FIRST);
    EXPECT_EQ(rig.state.time, SETTLES ? 1.0 : FIRST);
  }
}

/**
 * @test A length too short to divide is never cut to nothing.
 *
 * A step of eight times the smallest length a double holds, whose farad over that length is
 * past the range of a double, so no attempt can be solved. It is cut once, to the smallest
 * length and not to zero, and the step ends there as unsolvable.
 */
TEST(MaxVoltageStepTest, LengthTooShortToDivideIsNeverCutToNothing) {
  const double SMALLEST = std::numeric_limits<double>::denorm_min();
  AtRest rig;
  EXPECT_EQ(rig.solver.step(8.0 * SMALLEST, rig.state), TransientStatus::ERROR_STEP_FAILED);
  EXPECT_EQ(rig.attempted, (std::vector<double>{8.0 * SMALLEST, SMALLEST}));
  EXPECT_EQ(rig.solver.time(), 0.0);
  EXPECT_TRUE(rig.accepted.empty());
}

/**
 * @test An attempt that is discarded for not converging is followed by a shorter one or
 * ends the step.
 *
 * At 1 s time is spaced 2^-52 s apart and no attempt is shorter than the resolution, a
 * little over two spacings. No solve converges. A step of two spacings is under the
 * resolution and is one attempt. A step of three or of four has no shorter attempt: one at
 * the resolution would leave less than the resolution. Each is one attempt, not cut, and
 * the step is refused for convergence. A step of five is cut once, to the resolution, and
 * refused there. Time and the state are as they were. Past sixteen attempts the rig lets a
 * solve converge, so a step that repeated an attempt would return SUCCESS.
 *
 * A cut that leaves the resolution exactly is made: a step of 2^-30 s that ends on 2^20 s,
 * where the resolution is 2^-31 s, is cut once to 2^-31 s and refused there.
 */
TEST(MaxVoltageStepTest, AttemptNotConvergingIsFollowedByAShorterOneOrEndsTheStep) {
  const double SPACING = 0x1p-52;
  for (const double SPACINGS : {2.0, 3.0, 4.0, 5.0}) {
    const double LENGTH = SPACINGS * SPACING;
    const double RESOLUTION = 2.0 * (1.0 + LENGTH) * std::numeric_limits<double>::epsilon();
    AtRest rig(true);
    ASSERT_EQ(rig.solver.step(1.0, rig.state), TransientStatus::SUCCESS) << SPACINGS;
    rig.attempted.clear();
    rig.accepted.clear();
    rig.unsettled = true;
    rig.solver.setNrPreBatchCallback([&rig](double h) {
      rig.attempted.push_back(h);
      rig.unsettled = rig.attempted.size() <= 16;
    });
    rig.state.nodeVoltages[1] = 0.25;
    EXPECT_EQ(rig.solver.step(LENGTH, rig.state), TransientStatus::ERROR_CONVERGENCE) << SPACINGS;
    const bool CUT = SPACINGS == 5.0;
    EXPECT_EQ(rig.attempted,
              CUT ? (std::vector<double>{LENGTH, RESOLUTION}) : std::vector<double>{LENGTH})
        << SPACINGS;
    EXPECT_EQ(rig.solver.rejectedAttemptCount(), CUT ? 1U : 0U) << SPACINGS;
    EXPECT_TRUE(rig.accepted.empty()) << SPACINGS;
    EXPECT_EQ(rig.solver.time(), 1.0) << SPACINGS;
    EXPECT_EQ(rig.state.time, 1.0) << SPACINGS;
  }

  const double FROM = 0x1p20 - 0x1p-30;
  AtRest rig(true);
  ASSERT_EQ(rig.solver.step(FROM, rig.state), TransientStatus::SUCCESS);
  ASSERT_EQ(rig.solver.time(), FROM);
  rig.attempted.clear();
  rig.unsettled = true;
  rig.solver.setNrPreBatchCallback([&rig](double h) {
    rig.attempted.push_back(h);
    rig.unsettled = rig.attempted.size() <= 16;
  });
  EXPECT_EQ(rig.solver.step(0x1p-30, rig.state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(rig.attempted, (std::vector<double>{0x1p-30, 0x1p-31}));
  EXPECT_EQ(rig.solver.rejectedAttemptCount(), 1U);
  EXPECT_EQ(rig.solver.time(), FROM);
}

/**
 * @test An attempt that moves a net past the bound is followed by a shorter one or is
 * accepted over the bound.
 *
 * At 1 s, a source that steps a net by 1 V under a bound of 0.1 V, in a step of two, three,
 * four and five spacings of time. Up to four there is no shorter attempt and the step is
 * one attempt, accepted over the bound. At five the attempt is cut once, to the
 * resolution, accepted there over the bound, and the rest of the step is one attempt more.
 * Each step ends on its end with the net at the source's volt. Past sixteen attempts the
 * bound is taken off, so a step that repeated an attempt would show it in their number.
 */
TEST(MaxVoltageStepTest, AttemptOverTheBoundIsFollowedByAShorterOneOrAccepted) {
  const double SPACING = 0x1p-52;
  for (const double SPACINGS : {2.0, 3.0, 4.0, 5.0}) {
    const double LENGTH = SPACINGS * SPACING;
    const double RESOLUTION = 2.0 * (1.0 + LENGTH) * std::numeric_limits<double>::epsilon();
    TransientSolver solver(2);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(true);
    double volts = 0.0;
    std::vector<double> attempted;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          mna.addVoltageSource(1, 0, volts);
        });
    solver.setNrPreBatchCallback([&](double h) {
      attempted.push_back(h);
      if (attempted.size() > 16) {
        solver.setMaxVoltageStep(0.0);
      }
    });
    TransientState state;
    ASSERT_EQ(solver.step(1.0, state), TransientStatus::SUCCESS) << SPACINGS;
    attempted.clear();
    solver.setMaxVoltageStep(0.1);
    volts = 1.0;
    ASSERT_EQ(solver.step(LENGTH, state), TransientStatus::SUCCESS) << SPACINGS;
    const bool CUT = SPACINGS == 5.0;
    if (CUT) {
      ASSERT_EQ(attempted.size(), 3U);
      EXPECT_EQ(attempted[0], LENGTH);
      EXPECT_EQ(attempted[1], RESOLUTION);
      EXPECT_EQ(attempted[2], LENGTH - RESOLUTION);
    } else {
      EXPECT_EQ(attempted, std::vector<double>{LENGTH}) << SPACINGS;
    }
    EXPECT_EQ(solver.voltageStepRejectionCount(), CUT ? 1U : 0U) << SPACINGS;
    EXPECT_EQ(solver.time(), 1.0 + LENGTH) << SPACINGS;
    EXPECT_DOUBLE_EQ(state.nodeVoltages[1], 1.0) << SPACINGS;
  }
}

/**
 * @test A retry is the shorter length it was cut to, and is not lengthened by what it
 * would leave.
 *
 * A step of 1 s whose first attempt leaves one floor and a little more, and whose second
 * attempt, of all that is left, does not converge. With the little more at half a
 * million-millionth of a second, the second attempt is cut to the floor, the retry is the
 * floor's length and converges, and what it leaves is the last attempt: four attempts, and
 * the step ends on 1 s. With the little more under what time resolves, a retry at the
 * floor would leave no attempt: the second attempt is not cut and the step is refused for
 * convergence at the end of the first. Past sixteen attempts every solve converges.
 *
 * The bound's retry is held the same way: with a source that steps the net by 1 V after
 * the first attempt, under a bound of 0.1 V, the second attempt is cut to the floor, the
 * retry is accepted there over the bound, and what it leaves is the last attempt. Past
 * sixteen attempts the bound is taken off.
 */
TEST(MaxVoltageStepTest, RetryIsNotLengthenedByWhatItWouldLeave) {
  const double RESOLUTION = 2.0 * std::numeric_limits<double>::epsilon();
  for (const double MORE : {5.0e-13, 2.0e-16}) {
    const double FIRST = (1.0 - MORE) * 262144.0 / 262145.0;
    const double FLOOR = FIRST / 262144.0;
    const double REST = 1.0 - FIRST;
    const double GAP = REST - FLOOR;
    const bool RESOLVED = MORE > 1.0e-13;
    ASSERT_GT(GAP, 0.0) << MORE;
    ASSERT_EQ(GAP >= RESOLUTION, RESOLVED) << MORE;
    ASSERT_LT(GAP, 1.0e-12) << MORE;

    AtRest rig(true);
    rig.solver.setNrPreBatchCallback([&rig, REST](double h) {
      rig.attempted.push_back(h);
      rig.unsettled = h == REST && rig.attempted.size() <= 16;
    });
    rig.solver.setFirstAttempt(FIRST);
    const TransientStatus STATUS = rig.solver.step(1.0, rig.state);
    if (RESOLVED) {
      EXPECT_EQ(STATUS, TransientStatus::SUCCESS);
      ASSERT_EQ(rig.attempted.size(), 4U);
      EXPECT_EQ(rig.attempted[0], FIRST);
      EXPECT_EQ(rig.attempted[1], REST);
      EXPECT_EQ(rig.attempted[2], FLOOR);
      EXPECT_GT(rig.attempted[3], 0.0);
      EXPECT_LT(rig.attempted[3], 1.0e-12);
      EXPECT_EQ(rig.solver.rejectedAttemptCount(), 1U);
      EXPECT_EQ(rig.accepted.size(), 3U);
      EXPECT_EQ(rig.solver.time(), 1.0);
    } else {
      EXPECT_EQ(STATUS, TransientStatus::ERROR_CONVERGENCE);
      EXPECT_EQ(rig.attempted, (std::vector<double>{FIRST, REST}));
      EXPECT_EQ(rig.solver.rejectedAttemptCount(), 0U);
      EXPECT_EQ(rig.accepted.size(), 1U);
      EXPECT_EQ(rig.solver.time(), FIRST);
    }
  }

  const double FIRST = (1.0 - 5.0e-13) * 262144.0 / 262145.0;
  const double FLOOR = FIRST / 262144.0;
  const double REST = 1.0 - FIRST;
  TransientSolver solver(2);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(true);
  solver.setMaxVoltageStep(0.1);
  double volts = 0.0;
  std::vector<double> attempted;
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, volts);
      });
  solver.setNrPreBatchCallback([&](double h) {
    attempted.push_back(h);
    if (attempted.size() > 16) {
      solver.setMaxVoltageStep(0.0);
    }
  });
  solver.setAttemptAcceptedCallback([&](double /*h*/) { volts = 1.0; });
  solver.setFirstAttempt(FIRST);
  TransientState state;
  ASSERT_EQ(solver.step(1.0, state), TransientStatus::SUCCESS);
  ASSERT_EQ(attempted.size(), 4U);
  EXPECT_EQ(attempted[0], FIRST);
  EXPECT_EQ(attempted[1], REST);
  EXPECT_EQ(attempted[2], FLOOR);
  EXPECT_GT(attempted[3], 0.0);
  EXPECT_LT(attempted[3], 1.0e-12);
  EXPECT_EQ(solver.voltageStepRejectionCount(), 1U);
  EXPECT_EQ(solver.time(), 1.0);
  EXPECT_DOUBLE_EQ(state.nodeVoltages[1], 1.0);
}
