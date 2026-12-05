/**
 * @file RungeKuttaNystrom_uTest.cpp
 * @brief Unit tests for apex::math::integration RKN methods.
 *
 * Notes:
 *  - RKN4 and RKN6 for second-order ODEs.
 *  - Accuracy is checked as a measured order against analytic solutions.
 */

#include "src/utilities/math/integration/inc/RungeKuttaNystrom.hpp"

#include "src/utilities/math/integration/utst/support/ConvergenceOrder.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>

#include <algorithm>
#include <array>

using apex::math::integration::RKN4;
using apex::math::integration::RKN6;
using apex::math::integration::RKNStatus;
using apex::math::integration::test::observedOrder;

/* -------------------------------- RKN4 Tests ------------------------------- */

/** @test RKN4 simple harmonic oscillator. */
TEST(RKN4Test, SimpleHarmonicOscillator) {
  RKN4<double> integrator;

  double y = 1.0; // Initial position
  double v = 0.0; // Initial velocity
  const double DT = 0.01;

  // y'' = -y (SHO)
  auto accel = [](double /*t*/, const double& pos, const double& /*vel*/) { return -pos; };

  // Integrate for one period (2*pi)
  const int STEPS = static_cast<int>(2.0 * M_PI / DT);
  for (int i = 0; i < STEPS; ++i) {
    uint8_t status = integrator.step(y, v, DT, accel);
    EXPECT_EQ(status, static_cast<uint8_t>(RKNStatus::SUCCESS));
  }

  // Should return close to initial position (4th order accuracy)
  EXPECT_NEAR(y, 1.0, 0.01);
  EXPECT_NEAR(v, 0.0, 0.01);
}

/** @test RKN4 energy conservation for harmonic oscillator. */
TEST(RKN4Test, EnergyConservation) {
  RKN4<double> integrator;

  double y = 1.0;
  double v = 0.0;
  const double DT = 0.01;

  auto accel = [](double /*t*/, const double& pos, const double& /*vel*/) { return -pos; };

  const double INITIAL_ENERGY = 0.5 * v * v + 0.5 * y * y;

  for (int i = 0; i < 1000; ++i) {
    integrator.step(y, v, DT, accel);
  }

  const double FINAL_ENERGY = 0.5 * v * v + 0.5 * y * y;

  // RKN4 is not symplectic, but should still conserve energy reasonably well
  EXPECT_NEAR(FINAL_ENERGY, INITIAL_ENERGY, 1e-4);
}

/** @test RKN4 statistics tracking. */
TEST(RKN4Test, TracksStatistics) {
  RKN4<double> integrator;

  double y = 1.0;
  double v = 0.0;

  auto accel = [](double /*t*/, const double& pos, const double& /*vel*/) { return -pos; };

  EXPECT_EQ(integrator.stats().steps, 0u);
  EXPECT_EQ(integrator.stats().functionEvals, 0u);

  integrator.step(y, v, 0.01, accel);

  EXPECT_EQ(integrator.stats().steps, 1u);
  EXPECT_EQ(integrator.stats().functionEvals, 4u); // 4 evals per step
}

/* -------------------------------- RKN6 Tests ------------------------------- */

/** @test Integrates a constant acceleration exactly in one step */
TEST(RKN6Test, ConstantAccelerationIsExact) {
  RKN6<double> integrator;
  double y = 0.0;
  double v = 0.0;

  ASSERT_EQ(integrator.step(y, v, 1.0, [](double, const double&, const double&) { return 1.0; }),
            static_cast<std::uint8_t>(RKNStatus::SUCCESS));

  // From rest under unit acceleration for unit time: y = 1/2, v = 1
  EXPECT_NEAR(y, 0.5, 1e-14);
  EXPECT_NEAR(v, 1.0, 1e-14);
  EXPECT_DOUBLE_EQ(integrator.time(), 1.0);
}

/** @test Reproduces the same array applied as a plain Runge-Kutta method to y' = v, v' = f */
TEST(RKN6Test, StepsMatchReference) {
  // Three steps of 0.1. Expected values: the array of the class text applied
  // directly to the first-order system, computed outside the library.
  struct Expected {
    double y;
    double v;
  };

  {
    const std::array<Expected, 3> expected = {{{0.9950041652777778, -0.09983341671296297},
                                               {0.9800665778275433, -0.19866933092662056},
                                               {0.9553364890854601, -0.2955202068556414}}};
    RKN6<double> integrator;
    double y = 1.0;
    double v = 0.0;
    for (const Expected& e : expected) {
      integrator.step(y, v, 0.1, [](double, const double& pos, const double&) { return -pos; });
      EXPECT_NEAR(y, e.y, 1e-14);
      EXPECT_NEAR(v, e.v, 1e-14);
    }
  }
  {
    const std::array<Expected, 3> expected = {{{1.1049868306252537, 1.0994664998143535},
                                               {1.219778556831378, 1.195464198054259},
                                               {1.3438252454045552, 1.283805296194998}}};
    RKN6<double> integrator;
    double y = 1.0;
    double v = 1.0;
    for (const Expected& e : expected) {
      integrator.step(y, v, 0.1, [](double t, const double& pos, const double& vel) {
        return vel * vel / pos - std::sin(t) * pos;
      });
      EXPECT_NEAR(y, e.y, 1e-14);
      EXPECT_NEAR(v, e.v, 1e-14);
    }
  }
}

/** @test Converges at sixth order on the harmonic oscillator, in position and velocity */
TEST(RKN6Test, ConvergesAtSixthOrderOnOscillator) {
  // y'' = -y, y(0) = 1, v(0) = 0: y = cos(t), v = -sin(t)
  const auto errorAtOne = [](int steps) {
    RKN6<double> integrator;
    double y = 1.0;
    double v = 0.0;
    const double dt = 1.0 / steps;
    for (int i = 0; i < steps; ++i) {
      integrator.step(y, v, dt, [](double, const double& pos, const double&) { return -pos; });
    }
    return std::max(std::fabs(y - std::cos(1.0)), std::fabs(v + std::sin(1.0)));
  };

  const double measured = observedOrder(errorAtOne, 5);
  EXPECT_GT(measured, 5.6);
  EXPECT_LT(measured, 6.6);
  EXPECT_LT(errorAtOne(10), 1e-9);
}

/** @test Converges at sixth order when the acceleration depends on time, position and velocity */
TEST(RKN6Test, ConvergesAtSixthOrderWithVelocityAndTime) {
  // y = exp(sin(t)) solves y'' = v^2/y - sin(t)*y with y(0) = 1, v(0) = 1;
  // its velocity is cos(t)*exp(sin(t)).
  const auto errorAtOne = [](int steps) {
    RKN6<double> integrator;
    double y = 1.0;
    double v = 1.0;
    const double dt = 1.0 / steps;
    for (int i = 0; i < steps; ++i) {
      integrator.step(y, v, dt, [](double t, const double& pos, const double& vel) {
        return vel * vel / pos - std::sin(t) * pos;
      });
    }
    const double exact = std::exp(std::sin(1.0));
    return std::max(std::fabs(y - exact), std::fabs(v - std::cos(1.0) * exact));
  };

  const double measured = observedOrder(errorAtOne, 8);
  EXPECT_GT(measured, 5.6);
  EXPECT_LT(measured, 6.6);
}

/** @test RKN6 statistics tracking. */
TEST(RKN6Test, TracksStatistics) {
  RKN6<double> integrator;

  double y = 1.0;
  double v = 0.0;

  auto accel = [](double /*t*/, const double& pos, const double& /*vel*/) { return -pos; };

  integrator.step(y, v, 0.01, accel);

  EXPECT_EQ(integrator.stats().steps, 1u);
  EXPECT_EQ(integrator.stats().functionEvals, 7u); // 7 evals per step
}
