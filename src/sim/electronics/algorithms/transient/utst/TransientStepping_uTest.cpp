/**
 * @file TransientStepping_uTest.cpp
 * @brief How TransientSolver::run() divides a span into steps, and what its
 *        stepping paths do at their limits.
 */

#include "src/sim/electronics/algorithms/transient/inc/TransientSolver.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::transient::IntegrationMethod;
using sim::electronics::algorithms::transient::TransientConfig;
using sim::electronics::algorithms::transient::TransientResult;
using sim::electronics::algorithms::transient::TransientSolver;
using sim::electronics::algorithms::transient::TransientState;
using sim::electronics::algorithms::transient::TransientStatus;

namespace {

/** @brief 5 V through 1 kohm into 1 uF: nets 0 ground, 1 source, 2 capacitor. */
void buildRc(TransientSolver& solver) {
  solver.companions().addCapacitor(2, 0, 1e-6);
  solver.setStampCallback([](MnaSystem& mna, double /*seconds*/) {
    mna.addVoltageSource(1, 0, 5.0);
    mna.addConductance(1, 2, 1e-3);
  });
}

/** @brief Run the RC over a span from zero, with history and no operating point. */
TransientResult runRc(double tEnd, double tStep) {
  TransientSolver solver(3);
  buildRc(solver);
  TransientConfig config;
  config.tEnd = tEnd;
  config.tStep = tStep;
  config.dcOpPoint = false;
  return solver.run(config, true);
}

} // namespace

/* ----------------------------- Step Count ----------------------------- */

/**
 * @test A span of a whole number of steps takes that number, and ends on the
 *       end time.
 *
 * 1 us in steps of 1 ns is a thousand steps, and 1 s in steps of 0.1 s is
 * ten, though neither sum of steps lands on the end exactly in binary.
 * 1.3 us in steps of 0.1 us leaves 2e-22 s over after thirteen steps in
 * binary: that is not a fourteenth.
 */
TEST(TransientSteppingTest, WholeSpanTakesItsNumberOfSteps) {
  struct Case {
    double tEnd;
    double tStep;
    std::size_t steps;
  };
  for (const Case& CASE : {Case{1e-6, 1e-9, 1000}, Case{1.0, 0.1, 10}, Case{5e-3, 1e-5, 500},
                           Case{1.3e-6, 1e-7, 13}}) {
    SCOPED_TRACE(CASE.tStep);
    const TransientResult RESULT = runRc(CASE.tEnd, CASE.tStep);
    ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
    EXPECT_EQ(RESULT.stepsTaken, CASE.steps);
    if (RESULT.history.size() != CASE.steps + 1) {
      ADD_FAILURE() << RESULT.history.size() << " samples for " << CASE.steps << " steps";
      continue;
    }
    EXPECT_EQ(RESULT.finalTime, CASE.tEnd);
    EXPECT_EQ(RESULT.history.back().time, CASE.tEnd);

    // Every sample is a step after the one before it: none is a sliver.
    for (std::size_t k = 1; k < RESULT.history.size(); ++k) {
      EXPECT_NEAR(RESULT.history[k].time - RESULT.history[k - 1].time, CASE.tStep,
                  1e-9 * CASE.tStep)
          << "sample " << k;
    }
  }
}

/** @test A span that is not a whole number of steps ends with one shorter step. */
TEST(TransientSteppingTest, PartialSpanEndsWithAShorterStep) {
  const TransientResult RESULT = runRc(0.75e-3, 1e-4);
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
  EXPECT_EQ(RESULT.stepsTaken, 8U);
  ASSERT_EQ(RESULT.history.size(), 9U);
  EXPECT_EQ(RESULT.history.back().time, 0.75e-3);
  EXPECT_NEAR(RESULT.history[7].time, 0.7e-3, 1e-15);
  EXPECT_NEAR(RESULT.history[8].time - RESULT.history[7].time, 0.5e-4, 1e-15);

  // The last step is taken at its own length: the capacitor is where seven
  // steps of 0.1 ms and one of 0.05 ms leave it.
  TransientSolver byHand(3);
  buildRc(byHand);
  TransientState state;
  state.resize(3, 1);
  for (int k = 0; k < 7; ++k) {
    ASSERT_EQ(byHand.step(1e-4, state), TransientStatus::SUCCESS);
  }
  ASSERT_EQ(byHand.step(0.5e-4, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(RESULT.finalState.voltage(2), state.voltage(2), 1e-12);
  EXPECT_GT(std::fabs(RESULT.finalState.voltage(2) - RESULT.history[7].voltage(2)), 1e-3);
}

/** @test stepCount() is the number of steps run() takes. */
TEST(TransientSteppingTest, StepCountIsWhatRunTakes) {
  TransientConfig config;
  EXPECT_EQ(config.stepCount(), 1000U);
  // 1e-6 / 1e-9 is a hair under a thousand in binary: a thousand whole steps all the same.
  EXPECT_EQ(config.wholeSteps(), 1000U);
  EXPECT_EQ(config.lastStep(), 0.0);

  config.tEnd = 0.7;
  config.tStep = 0.1;
  EXPECT_EQ(config.stepCount(), 7U);
  EXPECT_EQ(runRc(0.7, 0.1).stepsTaken, 7U);

  config.tEnd = 0.75;
  EXPECT_EQ(config.stepCount(), 8U);

  // A span shorter than one step is one shorter step.
  config.tEnd = 0.04;
  EXPECT_EQ(config.stepCount(), 1U);
}

/**
 * @test The whole steps and the last step are read from one count, so a
 *       span that is whole within the tolerance has no last step, at any
 *       count.
 *
 * 0.54 s in steps of 0.1 us is 5,400,000 steps and 6e-10 of one more as the
 * doubles stand; a rest worked out again from a product of 5,400,000 and
 * the step comes to 1.1e-16 s, which is not a step. Around a thousand steps
 * of 1 s, half a billionth of a step either way is whole and ten
 * billionths either way is not. At 2^40 steps a double moves by 1.2e-4 of
 * a step, and one such move either way is still the whole count.
 */
TEST(TransientSteppingTest, WholeAndLastStepAreReadFromOneCount) {
  const auto PLAN = [](double tEnd, double tStep) {
    TransientConfig config;
    config.tEnd = tEnd;
    config.tStep = tStep;
    return config;
  };

  const TransientConfig FINE = PLAN(0.54, 1e-7);
  EXPECT_EQ(FINE.wholeSteps(), 5400000U);
  EXPECT_EQ(FINE.lastStep(), 0.0);
  EXPECT_EQ(FINE.stepCount(), 5400000U);

  // Within the tolerance of a thousand, on either side: a thousand.
  for (const double T_END : {1000.0 + 5e-10, 1000.0 - 5e-10}) {
    SCOPED_TRACE(T_END - 1000.0);
    EXPECT_EQ(PLAN(T_END, 1.0).wholeSteps(), 1000U);
    EXPECT_EQ(PLAN(T_END, 1.0).lastStep(), 0.0);
  }
  // Beyond it above: a thousand and a last step of what is over.
  EXPECT_EQ(PLAN(1000.0 + 1e-8, 1.0).wholeSteps(), 1000U);
  EXPECT_NEAR(PLAN(1000.0 + 1e-8, 1.0).lastStep(), 1e-8, 1e-12);
  EXPECT_EQ(PLAN(1000.0 + 1e-8, 1.0).stepCount(), 1001U);
  // Beyond it below: 999 and a last step a hair short of a whole one.
  EXPECT_EQ(PLAN(1000.0 - 1e-8, 1.0).wholeSteps(), 999U);
  EXPECT_NEAR(PLAN(1000.0 - 1e-8, 1.0).lastStep(), 1.0 - 1e-8, 1e-12);

  // A count where a double no longer resolves a billionth of a step.
  const double MANY = 1099511627776.0; // 2^40
  for (const double T_END : {MANY, std::nextafter(MANY, 2.0 * MANY), std::nextafter(MANY, 0.0)}) {
    SCOPED_TRACE(T_END - MANY);
    EXPECT_EQ(PLAN(T_END, 1.0).wholeSteps(), 1099511627776U);
    EXPECT_EQ(PLAN(T_END, 1.0).lastStep(), 0.0);
  }
  EXPECT_EQ(PLAN(MANY + 0.5, 1.0).wholeSteps(), 1099511627776U);
  EXPECT_EQ(PLAN(MANY + 0.5, 1.0).lastStep(), 0.5);
}

/**
 * @test A count that is a whole number is the plan's count as it stands, at
 *       sizes where the tolerance comes to a step or more, up to the largest
 *       count taken; between whole numbers there, the nearer one.
 *
 * At 2^50 steps the count's rounding, four of a double's rounding steps, is
 * one step, at 2^52 four. 2^53 - 1 is the largest count below the limit.
 * Between 2^50 and 2^51 a double moves by a quarter of a step: a quarter
 * over is the count below, three quarters over the count above, and
 * neither is a last step. Between 2^51 and 2^52 it moves by a half, which
 * stays below.
 */
TEST(TransientSteppingTest, WholeCountIsNotMovedByTheTolerance) {
  const auto PLAN = [](double tEnd) {
    TransientConfig config;
    config.tEnd = tEnd;
    config.tStep = 1.0;
    return config;
  };
  struct Case {
    double tEnd;
    std::size_t steps;
  };
  for (const Case CASE :
       {Case{3.0, 3U}, Case{1125899906842624.0, 1125899906842624U},
        Case{2251799813685248.0, 2251799813685248U}, Case{4503599627370496.0, 4503599627370496U},
        Case{9007199254740991.0, 9007199254740991U}, Case{1125899906842624.25, 1125899906842624U},
        Case{1125899906842624.75, 1125899906842625U},
        Case{2251799813685248.5, 2251799813685248U}}) {
    SCOPED_TRACE(CASE.steps);
    EXPECT_EQ(PLAN(CASE.tEnd).wholeSteps(), CASE.steps);
    EXPECT_EQ(PLAN(CASE.tEnd).lastStep(), 0.0);
    EXPECT_EQ(PLAN(CASE.tEnd).stepCount(), CASE.steps);
  }
  // The limit itself is not counted.
  EXPECT_EQ(PLAN(9007199254740992.0).stepCount(), 0U);
}

/** @test A configuration with no countable number of steps is refused. */
TEST(TransientSteppingTest, UncountableSpanIsRefused) {
  for (const double T_STEP : {0.0, -1e-9, std::numeric_limits<double>::quiet_NaN(), 1e-300}) {
    SCOPED_TRACE(T_STEP);
    TransientConfig config;
    config.tStep = T_STEP;
    EXPECT_EQ(config.stepCount(), 0U);
    EXPECT_FALSE(runRc(1e-6, T_STEP).success);
  }
  EXPECT_FALSE(runRc(std::numeric_limits<double>::quiet_NaN(), 1e-9).success);
  EXPECT_FALSE(runRc(-1.0, 1e-9).success);
}

/* ----------------------------- Voltage Sources ----------------------------- */

namespace {

constexpr std::size_t MANY_SOURCES = 17;

/**
 * @brief Seventeen voltage sources, each on its own net with 1 kohm to
 *        ground, and an RC on the first: nets 1 to 17 the sources (k volts on
 *        net k), net 18 the capacitor, charged from net 1 through 1 kohm.
 */
void buildManySources(TransientSolver& solver, std::size_t* stamps = nullptr) {
  solver.companions().addCapacitor(MANY_SOURCES + 1, 0, 1e-6);
  solver.setStampCallback([stamps](MnaSystem& mna, double /*seconds*/) {
    if (stamps != nullptr) {
      ++*stamps;
    }
    for (std::uint32_t k = 1; k <= MANY_SOURCES; ++k) {
      mna.addVoltageSource(k, 0, static_cast<double>(k));
      mna.addConductance(k, 0, 1e-3);
    }
    mna.addConductance(1, MANY_SOURCES + 1, 1e-3);
  });
}

} // namespace

/**
 * @test A circuit with more voltage sources than the solver set room aside
 *       for is stepped all the same, by the plain step and by both ways of
 *       keeping factors.
 *
 * The capacitor charges to the first source's 1 V with a time constant of
 * 1 ms; after twenty of them the run is at the operating point computeDC
 * gives.
 */
TEST(TransientSteppingTest, MoreVoltageSourcesThanTheRoomSetAside) {
  enum class Keeping { NONE, DENSE, DUAL };
  for (const Keeping KEEPING : {Keeping::NONE, Keeping::DENSE, Keeping::DUAL}) {
    SCOPED_TRACE(static_cast<int>(KEEPING));
    std::size_t stamps = 0;
    TransientSolver solver(MANY_SOURCES + 2);
    buildManySources(solver, &stamps);
    solver.setCachedLU(KEEPING == Keeping::DENSE);
    solver.setDualLU(KEEPING == Keeping::DUAL);

    TransientState state;
    state.resize(MANY_SOURCES + 2, 0);
    for (int k = 0; k < 2000; ++k) {
      const TransientStatus STATUS =
          (KEEPING == Keeping::DUAL) ? solver.stepDual(1e-5, 0, state) : solver.step(1e-5, state);
      ASSERT_EQ(STATUS, TransientStatus::SUCCESS) << "step " << k;
    }
    // One stamp a step, and one more at the first: the step that found the
    // room too small stamps again, and a factorization that is kept is
    // stamped for once.
    EXPECT_EQ(stamps, 2001U);

    TransientSolver atRest(MANY_SOURCES + 2);
    buildManySources(atRest);
    TransientState rest;
    ASSERT_EQ(atRest.computeDC(rest), TransientStatus::SUCCESS);
    EXPECT_NEAR(rest.voltage(MANY_SOURCES + 1), 1.0, 1e-12);
    EXPECT_NEAR(state.voltage(MANY_SOURCES + 1), rest.voltage(MANY_SOURCES + 1), 1e-8);
    for (std::size_t k = 1; k <= MANY_SOURCES; ++k) {
      EXPECT_NEAR(state.voltage(k), static_cast<double>(k), 1e-12) << "net " << k;
    }
  }
}

/** @test run() on that circuit succeeds. */
TEST(TransientSteppingTest, RunWithMoreVoltageSourcesThanTheRoomSetAside) {
  TransientSolver solver(MANY_SOURCES + 2);
  buildManySources(solver);
  TransientConfig config;
  config.tEnd = 1e-3;
  config.tStep = 1e-5;
  const TransientResult RESULT = solver.run(config, false);
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
  EXPECT_EQ(RESULT.stepsTaken, 100U);
  EXPECT_NEAR(RESULT.finalState.voltage(MANY_SOURCES + 1), 1.0, 1e-9);
}

/* ----------------------------- Two-State Factors ----------------------------- */

namespace {

/** @brief The RC with a load on the capacitor that a flag switches in. */
void buildLoadedRc(TransientSolver& solver, const bool* loaded, std::size_t* stamps) {
  solver.companions().addCapacitor(2, 0, 1e-6);
  solver.setStampCallback([loaded, stamps](MnaSystem& mna, double /*seconds*/) {
    ++*stamps;
    mna.addVoltageSource(1, 0, 5.0);
    mna.addConductance(1, 2, 1e-3);
    if (*loaded) {
      mna.addConductance(2, 0, 1e-3);
    }
  });
}

/** @brief A solver stepped by stepDual beside one stepped plainly, on the same circuit. */
struct DualBesidePlain {
  bool loaded = false;
  std::size_t dualStamps = 0;  ///< Stamp calls of the two-state solver.
  std::size_t plainStamps = 0; ///< Stamp calls of the plain solver.
  TransientSolver dual{3};
  TransientSolver plain{3};
  TransientState dualState;
  TransientState plainState;

  DualBesidePlain() {
    buildLoadedRc(dual, &loaded, &dualStamps);
    buildLoadedRc(plain, &loaded, &plainStamps);
    dual.setDualLU(true);
    dualState.resize(3, 1);
    plainState.resize(3, 1);
  }

  /** @brief One step in each solver, in the given state; the two capacitor voltages equal. */
  void step(double dt, int state) {
    ASSERT_EQ(dual.stepDual(dt, state, dualState), TransientStatus::SUCCESS);
    ASSERT_EQ(plain.step(dt, plainState), TransientStatus::SUCCESS);
    ASSERT_NEAR(dualState.voltage(2), plainState.voltage(2), 1e-12)
        << "state " << state << ", step of " << dt << " s, at " << plainState.time << " s";
  }
};

} // namespace

/**
 * @test Each state's kept factors serve the step length they were built for.
 *
 * Both states stamp the same circuit. After steps of 10 us in each, steps of
 * 100 us follow: the first state factorizes for them, and the second has its
 * own factors of 10 us still.
 */
TEST(TransientSteppingTest, EachDualStateKeepsItsOwnStepLength) {
  DualBesidePlain pair;
  for (int k = 0; k < 4; ++k) {
    pair.step(10e-6, k % 2);
    if (::testing::Test::HasFatalFailure()) {
      return;
    }
  }
  for (int k = 0; k < 6; ++k) {
    pair.step(100e-6, k % 2);
    if (::testing::Test::HasFatalFailure()) {
      return;
    }
  }
  // A state stamps twice when it factorizes and once when its factors
  // serve: each state factorized once for 10 us and once for 100 us, over
  // ten steps.
  EXPECT_EQ(pair.dualStamps, 14U);
}

/** @test invalidateCache() drops both states' factors: a changed circuit is solved as it is. */
TEST(TransientSteppingTest, InvalidateCacheDropsTheDualFactors) {
  DualBesidePlain pair;
  for (int k = 0; k < 4; ++k) {
    pair.step(10e-6, k % 2);
    if (::testing::Test::HasFatalFailure()) {
      return;
    }
  }
  pair.loaded = true;
  pair.dual.invalidateCache();
  for (int k = 0; k < 200; ++k) {
    pair.step(10e-6, k % 2);
    if (::testing::Test::HasFatalFailure()) {
      return;
    }
  }
  // Half the supply across the equal resistors, the time constant halved.
  EXPECT_NEAR(pair.dualState.voltage(2), 2.5, 0.1);
}

/* ----------------------------- Newton Convergence ----------------------------- */

namespace {

/**
 * @brief A nonlinear step with no fixed point: net 1 has 1 S to ground and a
 *        source of 0.5 A that turns against whatever sign the iterate has,
 *        so the solution is 0.5 V and -0.5 V by turns.
 */
void buildNoFixedPoint(TransientSolver& solver, std::size_t* stampCalls) {
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStatefulStampCallbackSparse(
      [stampCalls](MnaSystemSparse& mna, double /*seconds*/, const std::vector<double>& iterate) {
        ++*stampCalls;
        mna.addConductance(1, 0, 1.0);
        mna.addCurrent(1, 0, iterate[1] > 0.0 ? -0.5 : 0.5);
      });
}

/**
 * @brief A nonlinear step that closes on its solution by halves: 1 S to
 *        ground and a source of half the iterate's voltage plus 1 A, so each
 *        iterate is 1 + v/2 and the fixed point is 2 V.
 */
void buildContraction(TransientSolver& solver) {
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*seconds*/, const std::vector<double>& iterate) {
        mna.addConductance(1, 0, 1.0);
        mna.addCurrent(1, 0, 1.0 + 0.5 * iterate[1]);
      });
}

/** @brief Iterations the contraction takes from 0 V until an iterate moves by no more than `volts`.
 */
std::size_t contractionIterations(double volts) {
  double v = 0.0;
  for (std::size_t k = 1;; ++k) {
    const double NEXT = 1.0 + 0.5 * v;
    if (std::fabs(NEXT - v) <= volts) {
      return k;
    }
    v = NEXT;
  }
}

} // namespace

/**
 * @test A Newton step that reaches its iteration limit without converging is
 *       counted, and by default accepted.
 */
TEST(TransientSteppingTest, UnconvergedNewtonStepIsCounted) {
  std::size_t stampCalls = 0;
  TransientSolver solver(2);
  buildNoFixedPoint(solver, &stampCalls);
  TransientState state;
  state.resize(2, 0);

  EXPECT_EQ(solver.newtonIterationCount(), 0U);
  EXPECT_EQ(solver.unconvergedStepCount(), 0U);
  ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  EXPECT_EQ(stampCalls, 10U);
  EXPECT_EQ(solver.newtonIterationCount(), 10U);
  EXPECT_EQ(solver.unconvergedStepCount(), 1U);
  EXPECT_DOUBLE_EQ(solver.time(), 1e-6);

  solver.reset();
  EXPECT_EQ(solver.newtonIterationCount(), 0U);
  EXPECT_EQ(solver.unconvergedStepCount(), 0U);
}

/**
 * @test With convergence required, a step that does not converge is not
 *       taken: ERROR_CONVERGENCE, with time, node voltages and companions as
 *       they were.
 */
TEST(TransientSteppingTest, RequiredConvergenceRefusesTheStep) {
  std::size_t stampCalls = 0;
  TransientSolver solver(3);
  buildNoFixedPoint(solver, &stampCalls);
  solver.companions().addCapacitor(2, 0, 1e-6);
  solver.companions().capacitor(0).setInitialVoltage(0.25);
  solver.setRequireConvergence(true);
  TransientState state;
  state.resize(3, 0);
  state.nodeVoltages[1] = 0.125;

  EXPECT_EQ(solver.step(1e-6, state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_EQ(solver.unconvergedStepCount(), 1U);
  EXPECT_EQ(solver.time(), 0.0);
  EXPECT_EQ(state.voltage(1), 0.0) << "the voltages the solver held before the step";
  EXPECT_EQ(solver.companions().capacitor(0).prevVoltage, 0.25);
  EXPECT_EQ(solver.companions().capacitor(0).prevStep, 0.0);

  // run() ends at such a step and says why.
  TransientConfig config;
  config.tEnd = 1e-5;
  config.tStep = 1e-6;
  config.dcOpPoint = false;
  const TransientResult RESULT = solver.run(config, false);
  EXPECT_FALSE(RESULT.success);
  EXPECT_NE(RESULT.errorMessage.find("did not converge"), std::string::npos) << RESULT.errorMessage;
  EXPECT_EQ(RESULT.stepsTaken, 0U);
  EXPECT_EQ(RESULT.unconvergedSteps, 1U);
}

/**
 * @test A Newton step that fails keeps no factors for a later step to solve
 *       with, whichever way it fails.
 *
 * 5 V through 1 kohm into 1 nF, and a net with nothing on it but 1 kohm to
 * the capacitor's. A linear sparse step of 1 us keeps its factors: the net
 * is at 2.5 V. A Newton step of another length, whose source turns its sign
 * at every iterate, fails, and has factorized matrices of its own on the
 * way: refused because convergence is required, cut down to the shortest
 * attempt, ended by an iterate that leaves the last net's row empty, or
 * ended by one whose matrix factorizes and whose solution is past the range
 * of a double. The
 * linear step of 1 us that follows is solved from its own matrix: 1 mS of
 * C/dt beside the 1 mS resistor takes the net halfway from 2.5 V to 5 V.
 */
TEST(TransientSteppingTest, FailedNewtonStepKeepsNoFactorsForALaterStep) {
  enum class Failure { REFUSED, CUT_TO_THE_SHORTEST, UNSOLVABLE, NOT_FINITE };
  for (const Failure WAY :
       {Failure::REFUSED, Failure::CUT_TO_THE_SHORTEST, Failure::UNSOLVABLE, Failure::NOT_FINITE}) {
    const bool FAILS_AS_STEP = WAY == Failure::UNSOLVABLE || WAY == Failure::NOT_FINITE;
    SCOPED_TRACE(static_cast<int>(WAY));
    TransientSolver solver(4);
    solver.setSparse(true);
    solver.companions().addCapacitor(2, 0, 1e-9);
    bool unsettled = false;
    int unsettledStamps = 0;
    double volts = 5.0;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*seconds*/, const std::vector<double>& /*iterate*/) {
          if (unsettled) {
            ++unsettledStamps;
            volts = -volts;
          }
          mna.addVoltageSource(1, 0, volts);
          mna.addConductance(1, 2, 1e-3);
          if (!(WAY == Failure::UNSOLVABLE && unsettled && unsettledStamps == 2)) {
            mna.addConductance(2, 3, 1e-3);
          }
          if (WAY == Failure::NOT_FINITE && unsettled) {
            mna.addCurrent(3, 0, 1.0e306);
          }
        });
    TransientState state;
    state.resize(4, 1);

    ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
    EXPECT_NEAR(state.voltage(2), 2.5, 1e-12);

    solver.setAlwaysReanalyze(true);
    solver.setRequireConvergence(WAY == Failure::REFUSED);
    solver.setStepCutting(WAY == Failure::CUT_TO_THE_SHORTEST);
    unsettled = true;
    ASSERT_EQ(solver.step(3e-6, state), FAILS_AS_STEP ? TransientStatus::ERROR_STEP_FAILED
                                                      : TransientStatus::ERROR_CONVERGENCE);
    EXPECT_NEAR(state.voltage(2), 2.5, 1e-12);

    solver.setAlwaysReanalyze(false);
    unsettled = false;
    volts = 5.0;
    ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
    EXPECT_NEAR(state.voltage(2), 3.75, 1e-12);
  }
}

/**
 * @test An operating point that is not found leaves no factors for a later
 *       step either: its stages factorize the same matrix object with an
 *       added conductance and no capacitor in it.
 */
TEST(TransientSteppingTest, OperatingPointNotFoundKeepsNoFactorsForALaterStep) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.companions().addCapacitor(2, 0, 1e-9);
  bool unsettled = false;
  double volts = 5.0;
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*seconds*/, const std::vector<double>& /*iterate*/) {
        if (unsettled) {
          volts = -volts; // a source no iterate agrees with, at any scale above nothing
        }
        mna.addVoltageSource(1, 0, volts * solver.sourceScale());
        mna.addConductance(1, 2, 1e-3);
      });
  TransientState state;
  state.resize(3, 1);

  ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.voltage(2), 2.5, 1e-12);

  unsettled = true;
  ASSERT_EQ(solver.computeOperatingPoint(state), TransientStatus::ERROR_CONVERGENCE);
  EXPECT_NEAR(state.voltage(2), 2.5, 1e-12);
  EXPECT_DOUBLE_EQ(solver.time(), 1e-6);

  unsettled = false;
  volts = 5.0;
  ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.voltage(2), 3.75, 1e-12);
}

/**
 * @test What a step that fails leaves of a state its caller had written to.
 *
 * A source whose sign turns at every iterate drives a divider, so no
 * iterate settles. The caller writes voltages and a current of its own into
 * the state. A step that ends because an iterate cannot be solved (a second
 * iterate whose middle net has an empty row, after a first that solved)
 * gives the state back as it came. One refused for want of convergence, or
 * cut down to the shortest attempt, shows the voltages the solver holds
 * (0 V here, no step having been taken) and the current the caller wrote.
 * No way leaves an iterate in the state.
 */
TEST(TransientSteppingTest, FailedStepLeavesNoIterateInTheState) {
  enum class Failure { REFUSED, CUT_TO_THE_SHORTEST, UNSOLVABLE };
  for (const Failure WAY : {Failure::REFUSED, Failure::CUT_TO_THE_SHORTEST, Failure::UNSOLVABLE}) {
    SCOPED_TRACE(static_cast<int>(WAY));
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setRequireConvergence(WAY == Failure::REFUSED);
    solver.setStepCutting(WAY == Failure::CUT_TO_THE_SHORTEST);
    double volts = 1.0;
    int stamps = 0;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*seconds*/, const std::vector<double>& /*iterate*/) {
          ++stamps;
          volts = -volts;
          mna.addVoltageSource(1, 0, volts);
          mna.addConductance(1, 0, 1e-3);
          if (!(WAY == Failure::UNSOLVABLE && stamps % 2 == 0)) {
            mna.addConductance(1, 2, 1e-3);
            mna.addConductance(2, 0, 1e-3);
          }
        });
    TransientState state;
    state.resize(3, 1);
    const std::vector<double> WRITTEN = {0.0, 0.75, 0.25};
    const std::vector<double> HELD = {0.0, 0.0, 0.0};
    state.nodeVoltages = WRITTEN;
    state.branchCurrents[0] = 0.125;

    EXPECT_EQ(solver.step(1e-6, state), WAY == Failure::UNSOLVABLE
                                            ? TransientStatus::ERROR_STEP_FAILED
                                            : TransientStatus::ERROR_CONVERGENCE);
    EXPECT_GT(stamps, 1);
    EXPECT_EQ(state.nodeVoltages, WAY == Failure::UNSOLVABLE ? WRITTEN : HELD);
    ASSERT_EQ(state.branchCurrents.size(), 1U);
    EXPECT_EQ(state.branchCurrents[0], 0.125);
  }
}

/** @test The iteration limit and the two tolerances are settings of the solver. */
TEST(TransientSteppingTest, NewtonLimitAndTolerancesAreSettings) {
  // The limit: three iterations of the step with no fixed point.
  {
    std::size_t stampCalls = 0;
    TransientSolver solver(2);
    buildNoFixedPoint(solver, &stampCalls);
    solver.setNewtonIterationLimit(3);
    TransientState state;
    state.resize(2, 0);
    ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
    EXPECT_EQ(stampCalls, 3U);
    EXPECT_EQ(solver.unconvergedStepCount(), 1U);
  }

  // The absolute tolerance alone: the contraction stops where its halving
  // step falls under it.
  for (const double VOLTS : {1e-2, 1e-6}) {
    SCOPED_TRACE(VOLTS);
    TransientSolver solver(2);
    buildContraction(solver);
    solver.setNewtonIterationLimit(60);
    ASSERT_TRUE(solver.setNewtonTolerances(VOLTS, 0.0));
    TransientState state;
    state.resize(2, 0);
    ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
    EXPECT_EQ(solver.newtonIterationCount(), contractionIterations(VOLTS));
    EXPECT_EQ(solver.unconvergedStepCount(), 0U);
    EXPECT_NEAR(state.voltage(1), 2.0, 2.0 * VOLTS);
  }

  // The relative tolerance alone: 10 % of about 2 V is reached sooner than
  // one part in a million.
  std::size_t loose = 0;
  std::size_t tight = 0;
  for (const double RELATIVE : {1e-1, 1e-6}) {
    TransientSolver solver(2);
    buildContraction(solver);
    solver.setNewtonIterationLimit(60);
    ASSERT_TRUE(solver.setNewtonTolerances(0.0, RELATIVE));
    TransientState state;
    state.resize(2, 0);
    ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
    EXPECT_EQ(solver.unconvergedStepCount(), 0U);
    (RELATIVE > 1e-3 ? loose : tight) = solver.newtonIterationCount();
  }
  EXPECT_LT(loose, tight);
  EXPECT_GT(loose, 0U);
}

/** @test run() reports the Newton iterations and the unconverged steps it took. */
TEST(TransientSteppingTest, RunReportsNewtonIterations) {
  std::size_t stampCalls = 0;
  TransientSolver solver(2);
  buildNoFixedPoint(solver, &stampCalls);
  TransientConfig config;
  config.tEnd = 4e-6;
  config.tStep = 1e-6;
  config.dcOpPoint = false;
  const TransientResult RESULT = solver.run(config, false);
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
  EXPECT_EQ(RESULT.stepsTaken, 4U);
  EXPECT_EQ(RESULT.nonlinearIters, 40U);
  EXPECT_EQ(RESULT.unconvergedSteps, 4U);

  // A second run reports its own, not the solver's running totals.
  const TransientResult AGAIN = solver.run(config, false);
  EXPECT_EQ(AGAIN.nonlinearIters, 40U);
  EXPECT_EQ(AGAIN.unconvergedSteps, 4U);
}

/**
 * @test A refused step leaves the solver's previous voltages and the node
 *       voltages as they were accepted, also where a pre-batch callback
 *       wrote to prevVoltages() on the way, and the step can be tried again.
 */
TEST(TransientSteppingTest, RefusedStepUndoesWhatThePreBatchCallbackWrote) {
  std::size_t stampCalls = 0;
  TransientSolver solver(2);
  buildNoFixedPoint(solver, &stampCalls);
  solver.setRequireConvergence(true);
  solver.setNrPreBatchCallback([&solver](double /*dt*/) { solver.prevVoltages()[1] = 0.125; });
  TransientState state;
  state.resize(2, 0);

  for (int attempt = 0; attempt < 2; ++attempt) {
    SCOPED_TRACE(attempt);
    EXPECT_EQ(solver.step(1e-6, state), TransientStatus::ERROR_CONVERGENCE);
    EXPECT_EQ(solver.prevVoltages()[1], 0.0);
    EXPECT_EQ(state.voltage(1), 0.0);
    EXPECT_EQ(solver.time(), 0.0);
  }
  EXPECT_EQ(solver.unconvergedStepCount(), 2U);

  // The same step accepted: the callback's write is what the solver goes on from.
  solver.setRequireConvergence(false);
  EXPECT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  EXPECT_DOUBLE_EQ(solver.time(), 1e-6);
  EXPECT_NE(solver.prevVoltages()[1], 0.0);
}

/** @test A tolerance that is negative or not finite is refused and changes nothing. */
TEST(TransientSteppingTest, NewtonTolerancesAreFiniteAndNotNegative) {
  TransientSolver solver(2);
  buildContraction(solver);
  solver.setNewtonIterationLimit(60);
  ASSERT_TRUE(solver.setNewtonTolerances(1e-2, 0.0));
  const double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();
  const double INFINITE = std::numeric_limits<double>::infinity();
  EXPECT_FALSE(solver.setNewtonTolerances(NOT_A_NUMBER, 0.0));
  EXPECT_FALSE(solver.setNewtonTolerances(0.0, NOT_A_NUMBER));
  EXPECT_FALSE(solver.setNewtonTolerances(-1e-6, 0.0));
  EXPECT_FALSE(solver.setNewtonTolerances(0.0, -1e-3));
  EXPECT_FALSE(solver.setNewtonTolerances(INFINITE, 0.0));
  EXPECT_FALSE(solver.setNewtonTolerances(0.0, INFINITE));

  // The step runs to the tolerance that was accepted.
  TransientState state;
  state.resize(2, 0);
  ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  EXPECT_EQ(solver.newtonIterationCount(), contractionIterations(1e-2));
}

/**
 * @test Two-state factors built with one voltage source are not used for a
 *       circuit with two: the step is taken through a new factorization.
 *
 * Net 3 hangs on the capacitor's net through 1 kohm; a flag puts 2 V on it.
 * invalidateCache() is not called.
 */
TEST(TransientSteppingTest, DualFactorsOfAnotherSourceCountAreNotUsed) {
  bool second = false;
  const auto BUILD = [&second](TransientSolver& solver) {
    solver.companions().addCapacitor(2, 0, 1e-6);
    solver.setStampCallback([&second](MnaSystem& mna, double /*seconds*/) {
      mna.addVoltageSource(1, 0, 5.0);
      mna.addConductance(1, 2, 1e-3);
      mna.addConductance(3, 2, 1e-3);
      if (second) {
        mna.addVoltageSource(3, 0, 2.0);
      }
    });
  };
  TransientSolver dual(4);
  TransientSolver plain(4);
  BUILD(dual);
  BUILD(plain);
  dual.setDualLU(true);
  TransientState dualState;
  TransientState plainState;
  dualState.resize(4, 2);
  plainState.resize(4, 2);

  for (int k = 0; k < 8; ++k) {
    second = k >= 4;
    ASSERT_EQ(dual.stepDual(10e-6, k % 2, dualState), TransientStatus::SUCCESS) << "step " << k;
    ASSERT_EQ(plain.step(10e-6, plainState), TransientStatus::SUCCESS) << "step " << k;
    ASSERT_NEAR(dualState.voltage(2), plainState.voltage(2), 1e-12) << "step " << k;
    ASSERT_NEAR(dualState.voltage(3), plainState.voltage(3), 1e-12) << "step " << k;
  }
  EXPECT_NEAR(dualState.voltage(3), 2.0, 1e-12);
}

/**
 * @test An iterate that stops moving on factors whose pivot growth fails the
 *       measure is not the step's solution.
 *
 * The first iteration stamps [[1, 1], [1, 2]], the later ones [[e, 1], [1, 1]]
 * with e = 1e-20, both with the right-hand side [1, 2]. The first solves to
 * [0, 1]. The second matrix has the solution [1, 1], and on the first's
 * pivot order returns [0, 1] again: the iterate has stopped moving, on a
 * wrong answer. The growth of those factors is measured before the iterate
 * counts as settled; they are given up, the next iteration pivots anew and
 * the step ends at [1, 1] after four iterations.
 */
TEST(TransientSteppingTest, IterateSettledOnFactorsOfPoorGrowthIsNotAccepted) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  int call = 0;
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        const bool FIRST = call++ == 0;
        mna.addMatrixEntry(1, 1, FIRST ? 1.0 : 1e-20);
        mna.addMatrixEntry(1, 2, 1.0);
        mna.addMatrixEntry(2, 1, 1.0);
        mna.addMatrixEntry(2, 2, FIRST ? 2.0 : 1.0);
        mna.addCurrent(1, 0, 1.0);
        mna.addCurrent(2, 0, 2.0);
      });
  solver.prevVoltages().assign(3, 0.0);
  TransientState state;
  state.resize(3, 0);
  state.nodeVoltages.assign(3, 0.0);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[1], 1.0, 1e-12);
  EXPECT_NEAR(state.nodeVoltages[2], 1.0, 1e-12);
  EXPECT_EQ(solver.unconvergedStepCount(), 0U);
  EXPECT_EQ(solver.newtonIterationCount(), 4U);
}

/**
 * @test The last iterate a step allows, which is accepted unsettled unless
 *       convergence is required, comes from factors whose growth was
 *       measured.
 *
 * Nine iterations stamp [[1, 1], [1, 2]] with a right-hand side that moves
 * each time, so none settles. The tenth stamps [[e, 1], [1, 1]] with
 * [1, 2]: on the kept pivot order it would return [0, 1]; measured at once
 * it is pivoted anew and the step, counted unconverged, ends at [1, 1].
 */
TEST(TransientSteppingTest, LastIterateAllowedComesFromMeasuredFactors) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  int call = 0;
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        const int CALL = call++;
        const bool LAST = CALL == 9;
        mna.addMatrixEntry(1, 1, LAST ? 1e-20 : 1.0);
        mna.addMatrixEntry(1, 2, 1.0);
        mna.addMatrixEntry(2, 1, 1.0);
        mna.addMatrixEntry(2, 2, LAST ? 1.0 : 2.0);
        mna.addCurrent(1, 0, LAST ? 1.0 : 1.0 + 0.25 * CALL);
        mna.addCurrent(2, 0, 2.0);
      });
  solver.prevVoltages().assign(3, 0.0);
  TransientState state;
  state.resize(3, 0);
  state.nodeVoltages.assign(3, 0.0);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_EQ(call, 10);
  EXPECT_EQ(solver.unconvergedStepCount(), 1U);
  EXPECT_NEAR(state.nodeVoltages[1], 1.0, 1e-12);
  EXPECT_NEAR(state.nodeVoltages[2], 1.0, 1e-12);
}

/**
 * @test The reactive elements are stamped once for a Newton step: one
 *       changed while the step is being solved is in the equations from
 *       the next step, and the step leaves the history of the equations it
 *       solved.
 *
 * 5 V through G = 1 mS onto a capacitor at 0 V, steps of 1 us. The stamp
 * callback makes the capacitor 3 nF at its second call, during the first
 * step, which is solved with 1 nF: C / dt = 1 mS, then 3 mS.
 *
 * - Backward Euler: 1 mS and no source give 5 G / 2 mS = 2.5 V, carrying
 *   1 mS * 2.5 V = 2.5 mA. Then 3 mS with 3 mS * 2.5 V: 12.5 mA / 4 mS =
 *   3.125 V.
 * - Trapezoidal: 2 mS and no source give 5 / 3 V, carrying 10 / 3 mA. Then
 *   6 mS with 6 mS * 5 / 3 V + 10 / 3 mA: (5 + 40 / 3) mA / 7 mS =
 *   55 / 21 V. Taken with 3 nF, the first step's current would read 10 mA
 *   and the second step would end at 25 / 7 V.
 * - GEAR2: its first step is backward Euler's, and moved 1 nF * 2.5 V =
 *   2.5 nC. Then 3 / 2 * 3 mS with (3 / 2 * 3 nF * 2.5 V + 2.5 nC / 2) / dt
 *   = 12.5 mA: 17.5 mA / 5.5 mS = 35 / 11 V. Taken with 3 nF, the first
 *   step would have moved 7.5 nC and the second would end at 40 / 11 V.
 */
TEST(TransientSteppingTest, ReactiveElementsAreStampedOnceForANewtonStep) {
  struct Case {
    IntegrationMethod method;
    double firstVolts;
    double firstAmperes;
    double secondVolts;
  };
  for (const Case& CASE :
       {Case{IntegrationMethod::BACKWARD_EULER, 2.5, 2.5e-3, 3.125},
        Case{IntegrationMethod::TRAPEZOIDAL, 5.0 / 3.0, 1.0 / 300.0, 55.0 / 21.0},
        Case{IntegrationMethod::GEAR2, 2.5, 2.5e-3, 35.0 / 11.0}}) {
    SCOPED_TRACE(static_cast<int>(CASE.method));
    TransientSolver solver(3);
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setIntegrationMethod(CASE.method);
    const std::size_t CAPACITOR = solver.companions().addCapacitor(2, 0, 1.0e-9);
    int call = 0;
    solver.setStatefulStampCallbackSparse(
        [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
          if (++call == 2) {
            solver.companions().capacitor(CAPACITOR).capacitance = 3.0e-9;
          }
          mna.addVoltageSource(1, 0, 5.0);
          mna.addConductance(1, 2, 1.0e-3);
        });
    solver.prevVoltages().assign(3, 0.0);
    TransientState state;
    state.resize(3, 1);
    state.nodeVoltages.assign(3, 0.0);

    ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
    EXPECT_GE(call, 2);
    EXPECT_NEAR(state.nodeVoltages[2], CASE.firstVolts, 1e-9);
    EXPECT_NEAR(solver.companions().capacitor(CAPACITOR).current, CASE.firstAmperes, 1e-12);
    ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
    EXPECT_NEAR(state.nodeVoltages[2], CASE.secondVolts, 1e-9);
  }
}

/**
 * @test A reactive element moved to another net while a Newton step is
 *       being solved takes the step where it was solved.
 *
 * 5 V through 1 mS onto net 2 and through 1 mS onto net 3; a capacitor of
 * 1 nF on net 2 at 0 V, backward Euler steps of 1 us (C / dt = 1 mS). The
 * stamp callback moves the capacitor to net 3 at its second call. The
 * first step leaves net 2 at 2.5 V and net 3, with nothing on it, at 5 V:
 * the capacitor has 2.5 V, the voltage of the net it was solved on. The
 * second step solves it on net 3 from there: (5 + 2.5) mA / 2 mS = 3.75 V,
 * and net 2 is at 5 V. Taken from the net it was moved to, it would have
 * 5 V and net 3 would stay there.
 */
TEST(TransientSteppingTest, ElementMovedDuringANewtonStepTakesItWhereItWasSolved) {
  TransientSolver solver(4);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  const std::size_t CAPACITOR = solver.companions().addCapacitor(2, 0, 1.0e-9);
  int call = 0;
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        if (++call == 2) {
          solver.companions().capacitor(CAPACITOR).posNet = 3;
        }
        mna.addVoltageSource(1, 0, 5.0);
        mna.addConductance(1, 2, 1.0e-3);
        mna.addConductance(1, 3, 1.0e-3);
      });
  solver.prevVoltages().assign(4, 0.0);
  TransientState state;
  state.resize(4, 1);
  state.nodeVoltages.assign(4, 0.0);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_GE(call, 2);
  EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9);
  EXPECT_NEAR(state.nodeVoltages[3], 5.0, 1e-9);
  EXPECT_NEAR(solver.companions().capacitor(CAPACITOR).prevVoltage, 2.5, 1e-9);
  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[2], 5.0, 1e-9);
  EXPECT_NEAR(state.nodeVoltages[3], 3.75, 1e-9);
}

/**
 * @test A reactive element added while a Newton step is being solved is in
 *       no equation of that step and takes no history from it.
 *
 * The circuit of ElementMovedDuringANewtonStepTakesItWhereItWasSolved. The
 * stamp callback adds a second capacitor of 1 nF on net 3 at its second
 * call. The first step leaves net 3 at 5 V, with nothing on it. The second
 * step solves the new capacitor from the 0 V it was added with:
 * 5 mA / 2 mS = 2.5 V. Given the first step's 5 V it would hold net 3
 * there.
 */
TEST(TransientSteppingTest, ElementAddedDuringANewtonStepStartsWithTheNext) {
  TransientSolver solver(4);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.companions().addCapacitor(2, 0, 1.0e-9);
  int call = 0;
  solver.setStatefulStampCallbackSparse(
      [&](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        if (++call == 2) {
          solver.companions().addCapacitor(3, 0, 1.0e-9);
        }
        mna.addVoltageSource(1, 0, 5.0);
        mna.addConductance(1, 2, 1.0e-3);
        mna.addConductance(1, 3, 1.0e-3);
      });
  solver.prevVoltages().assign(4, 0.0);
  TransientState state;
  state.resize(4, 1);
  state.nodeVoltages.assign(4, 0.0);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_GE(call, 2);
  EXPECT_NEAR(state.nodeVoltages[3], 5.0, 1e-9);
  ASSERT_EQ(solver.companions().capacitorCount(), 2U);
  EXPECT_DOUBLE_EQ(solver.companions().capacitor(1).prevVoltage, 0.0);
  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[3], 2.5, 1e-9);
}

/**
 * @test The pre-batch callback runs before the reactive elements are
 *       stamped: what it changes in them is in the equations of the step
 *       it precedes.
 *
 * The circuit of ReactiveElementsAreStampedOnceForANewtonStep. The callback
 * makes the capacitor 3 nF before the first step, which ends where 3 nF
 * takes it from 0 V, 5 G / (G + C / dt) = 1.25 V, and not at the 2.5 V of
 * 1 nF.
 */
TEST(TransientSteppingTest, PreBatchCallbackChangesAreInTheStepItPrecedes) {
  TransientSolver solver(3);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  const std::size_t CAPACITOR = solver.companions().addCapacitor(2, 0, 1.0e-9);
  solver.setNrPreBatchCallback(
      [&](double /*dt*/) { solver.companions().capacitor(CAPACITOR).capacitance = 3.0e-9; });
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, 5.0);
        mna.addConductance(1, 2, 1.0e-3);
      });
  solver.prevVoltages().assign(3, 0.0);
  TransientState state;
  state.resize(3, 1);
  state.nodeVoltages.assign(3, 0.0);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[2], 1.25, 1e-9);
}

/**
 * @test A circuit whose one reactive element is an inductor has it in the
 *       equations of a Newton step.
 *
 * 5 V through 1 kOhm onto 1 mH to ground, at rest. Over a backward Euler
 * step of 1 us the inductor is dt / L = 1 mS with no source: the net comes
 * to 2.5 V. Left out, the net would sit at the supply's 5 V.
 */
TEST(TransientSteppingTest, InductorAloneIsStampedForANewtonStep) {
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
  state.resize(3, 1);
  state.nodeVoltages.assign(3, 0.0);

  ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_NEAR(state.nodeVoltages[2], 2.5, 1e-9);
}

/**
 * @test stepCount() counts every step() and failedStepCount() the ones that did not return
 *       SUCCESS, and reset() clears both.
 */
TEST(TransientSteppingTest, EveryStepIsCountedAndTheFailedOnesApart) {
  TransientSolver solver(2);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  bool broken = false;
  // A second ideal source on the net: no factorization.
  solver.setStatefulStampCallbackSparse(
      [&broken](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, 5.0);
        if (broken) {
          mna.addVoltageSource(1, 0, 3.0);
        }
      });
  TransientState state;
  state.resize(2, 2);
  for (int k = 0; k < 3; ++k) {
    ASSERT_EQ(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  }
  EXPECT_EQ(solver.stepCount(), 3U);
  EXPECT_EQ(solver.failedStepCount(), 0U);

  broken = true;
  EXPECT_NE(solver.step(1.0e-6, state), TransientStatus::SUCCESS);
  EXPECT_EQ(solver.stepCount(), 4U);
  EXPECT_EQ(solver.failedStepCount(), 1U);

  solver.reset();
  EXPECT_EQ(solver.stepCount(), 0U);
  EXPECT_EQ(solver.failedStepCount(), 0U);
}
