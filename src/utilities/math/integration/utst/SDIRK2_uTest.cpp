/**
 * @file SDIRK2_uTest.cpp
 * @brief Unit tests for apex::math::integration::SDIRK2.
 *
 * Notes:
 *  - Tests verify initialization, stepping, and error handling.
 *  - All operations are RT-safe (zero allocation per step).
 */

#include "src/utilities/math/integration/inc/SDIRK2.hpp"

#include "src/utilities/math/integration/utst/support/ConvergenceOrder.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>

using apex::math::integration::SDIRK2;
using apex::math::integration::SDIRK2Options;
using apex::math::integration::Status;
using apex::math::integration::test::observedOrder;

namespace {

constexpr auto SUCCESS = static_cast<std::uint8_t>(Status::SUCCESS);

/** Options for y' = a*y at step dt: the Newton matrix of both stages is 1 - g*dt*a. */
SDIRK2Options<double> linearOptions(double a, double dt) {
  const double g = 1.0 - 1.0 / std::sqrt(2.0);
  SDIRK2Options<double> opts;
  opts.computeJacobian = [a, dt, g](const double&, double) { return 1.0 - g * dt * a; };
  opts.linearSolve = [](const double& matrix, const double& rhs) { return rhs / matrix; };
  return opts;
}

} // namespace

/**
 * @test InitializeResetsStatsAndTime
 *
 * Verify initialize resets statistics and sets the starting time.
 */
TEST(SDIRK2Test, InitializeResetsStatsAndTime) {
  using State = double;
  using Options = SDIRK2Options<State>;
  SDIRK2<State, Options> integrator;

  double t0 = 1.0;
  auto f = [](State, double) -> State { return 0.0; };

  uint8_t status = integrator.initialize(f,
                                         /*initialState=*/0.0, t0, Options{});
  EXPECT_EQ(status, static_cast<uint8_t>(Status::SUCCESS));

  const auto& stats = integrator.stats();
  EXPECT_EQ(stats.functionEvals, 0u);
  EXPECT_EQ(stats.jacobianEvals, 0u);
  EXPECT_EQ(stats.linearSolveCalls, 0u);
  EXPECT_EQ(stats.stepRejections, 0u);

  EXPECT_DOUBLE_EQ(integrator.time(), t0);
}

/**
 * @test ConstantDerivativePreserved
 *
 * For y' = C (constant), SDIRK2 yields y1 = y0 + dt*C,
 * and stats reflect two stage solves.
 */
TEST(SDIRK2Test, ConstantDerivativePreserved) {
  using State = double;
  using Options = SDIRK2Options<State>;

  double c = 5.0;
  double dt = 0.2;
  State y0 = 1.0;
  double y1Exp = y0 + dt * c;

  Options opts{};
  opts.computeJacobian = [](const State&, double) { return 1.0; };
  opts.linearSolve = [](const State& J, const State& rhs) { return rhs / J; };
  opts.converged = [](const State&, const State&) { return true; };

  SDIRK2<State, Options> integrator;
  ASSERT_EQ(integrator.initialize(
                /*f=*/[c](State, double) { return c; },
                /*initialState=*/y0,
                /*t0=*/0.0, opts),
            static_cast<uint8_t>(Status::SUCCESS));

  State state = y0;
  uint8_t st = integrator.step(state, dt, opts);
  EXPECT_EQ(st, static_cast<uint8_t>(Status::SUCCESS));

  EXPECT_DOUBLE_EQ(state, y1Exp);
  EXPECT_DOUBLE_EQ(integrator.time(), dt);

  const auto& stats = integrator.stats();
  // stage1: 1 f, 1 J, 1 solve
  // stage2: 2 f, 1 J, 1 solve
  // combine: 2 f
  EXPECT_EQ(stats.functionEvals, 1 + 2 + 2);
  EXPECT_EQ(stats.jacobianEvals, 2u);
  EXPECT_EQ(stats.linearSolveCalls, 2u);
  EXPECT_EQ(stats.stepRejections, 0u);
}

/**
 * @test MultipleStepsConstantDerivative
 *
 * Repeated steps of y' = C should advance by n*dt*C exactly.
 */
TEST(SDIRK2Test, MultipleStepsConstantDerivative) {
  using State = double;
  using Options = SDIRK2Options<State>;

  double c = 3.0;
  double dt = 0.1;
  int n = 5;
  State y0 = 2.0;
  double yN = y0 + n * dt * c;

  Options opts{};
  opts.computeJacobian = [](const State&, double) { return 1.0; };
  opts.linearSolve = [](const State& J, const State& rhs) { return rhs / J; };
  opts.converged = [](const State&, const State&) { return true; };

  SDIRK2<State, Options> integrator;
  ASSERT_EQ(integrator.initialize(
                /*f=*/[c](State, double) { return c; }, y0,
                /*t0=*/0.0, opts),
            static_cast<uint8_t>(Status::SUCCESS));

  State state = y0;
  for (int i = 0; i < n; ++i) {
    ASSERT_EQ(integrator.step(state, dt, opts), static_cast<uint8_t>(Status::SUCCESS));
  }

  EXPECT_DOUBLE_EQ(state, yN);
  EXPECT_DOUBLE_EQ(integrator.time(), n * dt);
}

/* ------------------------------ Method Tests ------------------------------ */

/** @test Reproduces the method's stability function on a linear problem */
TEST(SDIRK2Test, LinearStepIsTheStabilityFunction) {
  // For y' = a*y the two stages give y1 = y0 * (1 + (1 - 2g) z) / (1 - g z)^2,
  // with z = a*dt and g = 1 - 1/sqrt(2).
  const double a = -1.5;
  const double dt = 0.15;
  const double z = a * dt;
  const double g = 1.0 - 1.0 / std::sqrt(2.0);
  const auto opts = linearOptions(a, dt);

  SDIRK2<double> integrator;
  ASSERT_EQ(integrator.initialize([a](const double& y, double) { return a * y; }, 1.0, 0.0, opts),
            SUCCESS);
  double y = 1.0;
  ASSERT_EQ(integrator.step(y, dt, opts), SUCCESS);

  EXPECT_NEAR(y, (1.0 + (1.0 - 2.0 * g) * z) / ((1.0 - g * z) * (1.0 - g * z)), 1e-15);
  EXPECT_DOUBLE_EQ(integrator.time(), dt);
}

/** @test Converges at second order on a derivative that depends on state and time */
TEST(SDIRK2Test, ConvergesAtSecondOrder) {
  // y' = cos(t)*y, y(0) = 1: y = exp(sin(t))
  const auto errorAtOne = [](int steps) {
    const double dt = 1.0 / steps;
    const double g = 1.0 - 1.0 / std::sqrt(2.0);
    SDIRK2Options<double> opts;
    opts.maxIterations = 50;
    opts.computeJacobian = [dt, g](const double&, double t) { return 1.0 - g * dt * std::cos(t); };
    opts.linearSolve = [](const double& matrix, const double& rhs) { return rhs / matrix; };
    opts.converged = [](const double& delta, const double&) { return std::fabs(delta) < 1e-14; };
    SDIRK2<double> integrator;
    integrator.initialize([](const double& y, double t) { return std::cos(t) * y; }, 1.0, 0.0,
                          opts);
    double y = 1.0;
    for (int i = 0; i < steps; ++i) {
      integrator.step(y, dt, opts);
    }
    return std::fabs(y - std::exp(std::sin(1.0)));
  };

  const double measured = observedOrder(errorAtOne, 80);
  EXPECT_GT(measured, 1.9);
  EXPECT_LT(measured, 2.2);
}

/** @test Damps a stiff component to almost nothing in one step far above its time constant */
TEST(SDIRK2Test, DampsAStiffComponentInOneStep) {
  const double a = -1.0e6;
  const double dt = 0.1;
  const auto opts = linearOptions(a, dt);
  SDIRK2<double> integrator;
  ASSERT_EQ(integrator.initialize([a](const double& y, double) { return a * y; }, 1.0, 0.0, opts),
            SUCCESS);

  double y = 1.0;
  ASSERT_EQ(integrator.step(y, dt, opts), SUCCESS);

  EXPECT_LT(std::fabs(y), 1e-4);
}

/* ----------------------------- Error Handling ----------------------------- */

/** @test Reports a Newton iteration that does not converge, in either stage, and changes nothing */
TEST(SDIRK2Test, NonConvergenceChangesNothing) {
  const double a = -1.5;
  const double dt = 0.15;
  const auto opts = linearOptions(a, dt);

  // Never converges: the first stage runs out of iterations
  {
    auto never = opts;
    never.maxIterations = 3;
    never.converged = [](const double&, const double&) { return false; };
    SDIRK2<double> integrator;
    ASSERT_EQ(integrator.initialize([a](const double& y, double) { return a * y; }, 1.0, 0.0, opts),
              SUCCESS);
    double y = 1.0;
    EXPECT_EQ(integrator.step(y, dt, never), static_cast<std::uint8_t>(Status::ERROR_CONVERGENCE));
    EXPECT_EQ(y, 1.0);
    EXPECT_EQ(integrator.time(), 0.0);
  }

  // Converges once, for the first stage, and never again: the second stage runs out
  {
    int calls = 0;
    auto once = opts;
    once.maxIterations = 3;
    once.converged = [&calls](const double&, const double&) { return ++calls == 1; };
    SDIRK2<double> integrator;
    ASSERT_EQ(integrator.initialize([a](const double& y, double) { return a * y; }, 1.0, 0.0, opts),
              SUCCESS);
    double y = 1.0;
    EXPECT_EQ(integrator.step(y, dt, once), static_cast<std::uint8_t>(Status::ERROR_CONVERGENCE));
    EXPECT_EQ(y, 1.0);
    EXPECT_EQ(integrator.time(), 0.0);
  }
}
