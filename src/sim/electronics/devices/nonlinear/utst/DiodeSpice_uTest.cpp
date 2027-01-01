/**
 * @file DiodeSpice_uTest.cpp
 * @brief Unit tests for SPICE's diode.
 *
 * Expected values are written out from the model's equations in each test:
 * the thermal voltage is Boltzmann's constant over the elementary charge
 * times the temperature, and a slope is compared with a central difference
 * of the quantity it is the slope of. The comparison with ngspice's device
 * is a development test of the ngspice module.
 */

#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/utst/StampProbe.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <numbers>
#include <utility>
#include <vector>

using sim::electronics::devices::nonlinear::DiodeSpice;
using sim::electronics::devices::nonlinear::DiodeSpiceCharge;
using sim::electronics::devices::nonlinear::DiodeSpiceDevice;
using sim::electronics::devices::nonlinear::DiodeSpiceInstance;
using sim::electronics::devices::nonlinear::DiodeSpiceModel;
using sim::electronics::devices::nonlinear::DiodeSpicePoint;
using sim::electronics::devices::nonlinear::MnaSystem;
using sim::electronics::devices::nonlinear::NetID;
using sim::electronics::devices::nonlinear::test::expectCurrent;
using sim::electronics::devices::nonlinear::test::pinTerminals;
using sim::electronics::devices::nonlinear::test::terminalNet;

namespace {

constexpr double BOLTZMANN_OVER_CHARGE = 1.38064852e-23 / 1.6021766208e-19;
constexpr double NOMINAL = 300.15;
constexpr double NO_GMIN = 0.0;

/// Thermal voltage at a temperature (V).
double thermal(double kelvin) { return BOLTZMANN_OVER_CHARGE * kelvin; }

/// Silicon's energy gap (eV) at a temperature (K), as SPICE takes it.
double gap(double kelvin) { return 1.16 - 7.02e-4 * kelvin * kelvin / (kelvin + 1108.0); }

/// A rectifier's card: every part of the model present.
DiodeSpiceModel rectifier() {
  DiodeSpiceModel card;
  card.is = 2.5e-9;
  card.n = 1.8;
  card.rs = 0.6;
  card.bv = 75.0;
  card.ibv = 5.0e-6;
  card.cjo = 4.0e-12;
  card.vj = 0.6;
  card.m = 0.33;
  card.fc = 0.5;
  card.tt = 6.0e-9;
  return card;
}

/// A prepared device; the test fails where the card is refused.
DiodeSpiceDevice prepared(const DiodeSpiceModel& card, const DiodeSpiceInstance& instance = {}) {
  DiodeSpiceDevice device;
  EXPECT_TRUE(DiodeSpice::prepare(card, instance, device));
  return device;
}

/// Central difference of the current by the junction voltage.
double currentSlope(double vd, const DiodeSpiceDevice& device, double step) {
  return (DiodeSpice::evaluate(vd + step, device, NO_GMIN).current -
          DiodeSpice::evaluate(vd - step, device, NO_GMIN).current) /
         (2.0 * step);
}

/// The stored charge at a junction voltage.
DiodeSpiceCharge chargeAt(double vd, const DiodeSpiceDevice& device) {
  return DiodeSpice::charge(vd, DiodeSpice::evaluate(vd, device, NO_GMIN), device);
}

} // namespace

/* ----------------------------- Preparation ----------------------------- */

/** @test At the nominal temperature and an area of one, the device is the card's own values. */
TEST(DiodeSpiceTest, PrepareAtNominalKeepsTheCardsValues) {
  const DiodeSpiceModel CARD = rectifier();
  const DiodeSpiceDevice DEVICE = prepared(CARD);
  const double VT = thermal(NOMINAL);

  EXPECT_DOUBLE_EQ(DEVICE.saturation, 2.5e-9);
  EXPECT_DOUBLE_EQ(DEVICE.vt, VT);
  EXPECT_DOUBLE_EQ(DEVICE.vte, 1.8 * VT);
  EXPECT_DOUBLE_EQ(DEVICE.vteBreakdown, 1.8 * VT);
  EXPECT_NEAR(DEVICE.potential, 0.6, 1e-13);
  EXPECT_NEAR(DEVICE.capacitance, 4.0e-12, 4.0e-12 * 1e-12);
  EXPECT_DOUBLE_EQ(DEVICE.seriesSiemens, 1.0 / 0.6);
  EXPECT_DOUBLE_EQ(DEVICE.grading, 0.33);
  EXPECT_NEAR(DEVICE.straightFrom, 0.3, 1e-13);
  EXPECT_DOUBLE_EQ(DEVICE.transitTime, 6.0e-9);
  EXPECT_DOUBLE_EQ(DEVICE.vCritical,
                   1.8 * VT * std::log(1.8 * VT / (std::numbers::sqrt2 * 2.5e-9)));
  EXPECT_TRUE(DEVICE.breakdown);
  EXPECT_EQ(DEVICE.forwardKnee, 0.0);
  EXPECT_EQ(DEVICE.reverseKnee, 0.0);
}

/**
 * @test The saturation current moves with temperature as
 *       IS (T/TNOM)^(XTI/N) exp((T/TNOM - 1) EG / (N vt)).
 */
TEST(DiodeSpiceTest, SaturationCurrentFollowsItsTemperatureLaw) {
  DiodeSpiceModel card = rectifier();
  card.eg = 0.69;
  card.xti = 2.0;
  for (const double KELVIN : {233.15, 300.15, 358.15, 423.15}) {
    const DiodeSpiceDevice DEVICE = prepared(card, {.area = 1.0, .temp = KELVIN});
    const double RATIO = KELVIN / NOMINAL;
    const double EXPECTED = 2.5e-9 * std::pow(RATIO, 2.0 / 1.8) *
                            std::exp((RATIO - 1.0) * 0.69 / (1.8 * thermal(KELVIN)));
    EXPECT_NEAR(DEVICE.saturation, EXPECTED, 1e-12 * EXPECTED) << KELVIN;
  }
}

/**
 * @test The junction potential and capacitance move with temperature as SPICE moves them:
 *       VJ(T) = VJ T/TNOM - 3 vt ln(T/TNOM) - EG(TNOM) T/TNOM + EG(T), with silicon's gap,
 *       and CJO (1 + M (400e-6 (T - TNOM) - (VJ(T) - VJ) / VJ)). The capacitance is held to
 *       a part in a million: SPICE goes by way of 27 C, where its constant for the gap is
 *       4e-8 eV off its own formula's value.
 */
TEST(DiodeSpiceTest, JunctionPotentialAndCapacitanceFollowTheirTemperatureLaws) {
  const DiodeSpiceModel CARD = rectifier();
  for (const double KELVIN : {233.15, 358.15, 423.15}) {
    const DiodeSpiceDevice DEVICE = prepared(CARD, {.area = 1.0, .temp = KELVIN});
    const double RATIO = KELVIN / NOMINAL;
    const double POTENTIAL =
        0.6 * RATIO - 3.0 * thermal(KELVIN) * std::log(RATIO) - gap(NOMINAL) * RATIO + gap(KELVIN);
    const double CAPACITANCE =
        4.0e-12 * (1.0 + 0.33 * (400e-6 * (KELVIN - NOMINAL) - (POTENTIAL - 0.6) / 0.6));
    EXPECT_NEAR(DEVICE.potential, POTENTIAL, 1e-9 * POTENTIAL) << KELVIN;
    EXPECT_NEAR(DEVICE.capacitance, CAPACITANCE, 1e-6 * CAPACITANCE) << KELVIN;
  }
}

/** @test The area scales IS, 1/RS, CJO and the knee currents, and nothing else. */
TEST(DiodeSpiceTest, AreaScalesTheCurrentsTheResistanceAndTheCapacitance) {
  DiodeSpiceModel card = rectifier();
  card.ikf = 0.2;
  card.ikr = 0.05;
  const DiodeSpiceDevice ONE = prepared(card);
  const DiodeSpiceDevice FOUR = prepared(card, {.area = 4.0, .temp = NOMINAL});

  EXPECT_DOUBLE_EQ(FOUR.saturation, 4.0 * ONE.saturation);
  EXPECT_DOUBLE_EQ(FOUR.seriesSiemens, 4.0 * ONE.seriesSiemens);
  EXPECT_DOUBLE_EQ(FOUR.capacitance, 4.0 * ONE.capacitance);
  EXPECT_DOUBLE_EQ(ONE.forwardKnee, 0.2);
  EXPECT_DOUBLE_EQ(FOUR.forwardKnee, 0.8);
  EXPECT_DOUBLE_EQ(ONE.reverseKnee, 0.05);
  EXPECT_DOUBLE_EQ(FOUR.reverseKnee, 0.2);
  EXPECT_DOUBLE_EQ(FOUR.potential, ONE.potential);
  EXPECT_DOUBLE_EQ(FOUR.vte, ONE.vte);
  EXPECT_DOUBLE_EQ(FOUR.transitTime, ONE.transitTime);
}

/** @test A grading coefficient above 0.9 is taken as 0.9. */
TEST(DiodeSpiceTest, GradingCoefficientAboveItsLimitIsTheLimit) {
  DiodeSpiceModel card = rectifier();
  card.m = 0.97;
  EXPECT_DOUBLE_EQ(prepared(card).grading, 0.9);
  card.m = 0.9;
  EXPECT_DOUBLE_EQ(prepared(card).grading, 0.9);
}

/** @test A junction potential that FC would carry past one volt is taken as 1 / FC. */
TEST(DiodeSpiceTest, JunctionPotentialIsHeldToOneOverFc) {
  DiodeSpiceModel card = rectifier();
  card.vj = 2.5;
  card.fc = 0.5;
  const DiodeSpiceDevice DEVICE = prepared(card);
  EXPECT_DOUBLE_EQ(DEVICE.potential, 2.0);
  EXPECT_DOUBLE_EQ(DEVICE.straightFrom, 1.0);
}

/** @test A knee current below 1e-28 A is no knee. */
TEST(DiodeSpiceTest, KneeCurrentBelowItsFloorIsNone) {
  DiodeSpiceModel card = rectifier();
  card.ikf = 1e-29;
  card.ikr = 0.0;
  const DiodeSpiceDevice DEVICE = prepared(card);
  EXPECT_EQ(DEVICE.forwardKnee, 0.0);
  EXPECT_EQ(DEVICE.reverseKnee, 0.0);
}

/** @test A saturation current below 1e-28 A is taken as 1e-28 A, before the area scales it. */
TEST(DiodeSpiceTest, SaturationCurrentBelowItsFloorIsTheFloor) {
  DiodeSpiceModel card;
  card.is = 1e-31;
  DiodeSpiceDevice device;
  ASSERT_TRUE(DiodeSpice::prepare(card, {.area = 3.0, .temp = NOMINAL}, device));
  EXPECT_DOUBLE_EQ(device.saturation, 3.0e-28);

  card.is = 1e-28;
  ASSERT_TRUE(DiodeSpice::prepare(card, {.area = 3.0, .temp = NOMINAL}, device));
  EXPECT_DOUBLE_EQ(device.saturation, 3.0e-28);
  card.is = 2e-28;
  ASSERT_TRUE(DiodeSpice::prepare(card, {.area = 3.0, .temp = NOMINAL}, device));
  EXPECT_DOUBLE_EQ(device.saturation, 6.0e-28);
}

/** @test A card or an instance that cannot be a diode is refused and the device left alone. */
TEST(DiodeSpiceTest, PrepareRefusesWhatCannotBeADiode) {
  constexpr double NAN_VALUE = std::numeric_limits<double>::quiet_NaN();
  constexpr double INF_VALUE = std::numeric_limits<double>::infinity();
  const auto REFUSED = [](const DiodeSpiceModel& card, const DiodeSpiceInstance& instance = {}) {
    DiodeSpiceDevice device;
    device.saturation = 42.0;
    const bool TAKEN = DiodeSpice::prepare(card, instance, device);
    return !TAKEN && device.saturation == 42.0;
  };
  const auto WITH = [](auto set) {
    DiodeSpiceModel card = rectifier();
    set(card);
    return card;
  };

  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.is = 0.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.is = -1e-14; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.is = NAN_VALUE; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.n = 0.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.rs = -0.1; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.rs = INF_VALUE; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.bv = 0.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.bv = -75.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.ibv = 0.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.nbv = 0.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.cjo = -1e-12; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.vj = 0.0; })));
  // Cold, the temperature law alone would lift a potential of nothing above zero.
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.vj = 0.0; }), {.area = 1.0, .temp = 233.15}));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.vj = -0.01; }), {.area = 1.0, .temp = 233.15}));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.fc = 1.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.fc = -0.1; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.m = NAN_VALUE; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.tt = -1e-9; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.eg = NAN_VALUE; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.xti = INF_VALUE; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.ikf = NAN_VALUE; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.ikr = INF_VALUE; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.tnom = 0.0; })));
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.tnom = -300.15; })));
  EXPECT_TRUE(REFUSED(WITH([=](auto& c) { c.tnom = INF_VALUE; })));
  // A saturation current the temperature law takes out of range.
  EXPECT_TRUE(REFUSED(WITH([](auto& c) { c.eg = 1.0e6; }), {.area = 1.0, .temp = 400.0}));
  EXPECT_TRUE(REFUSED(rectifier(), {.area = -1.0, .temp = NOMINAL}));
  EXPECT_TRUE(REFUSED(rectifier(), {.area = INF_VALUE, .temp = NOMINAL}));
  EXPECT_TRUE(REFUSED(rectifier(), {.area = 0.0, .temp = NOMINAL}));
  EXPECT_TRUE(REFUSED(rectifier(), {.area = 1.0, .temp = 0.0}));
  EXPECT_TRUE(REFUSED(rectifier(), {.area = 1.0, .temp = -40.0}));
  EXPECT_TRUE(REFUSED(rectifier(), {.area = 1.0, .temp = NAN_VALUE}));
  EXPECT_FALSE(REFUSED(rectifier()));
}

/* ----------------------------- Current ----------------------------- */

/** @test Forward, the current is IS (exp(v / (N vt)) - 1), and gmin adds gmin v to it. */
TEST(DiodeSpiceTest, ForwardCurrentIsTheExponential) {
  const DiodeSpiceDevice DEVICE = prepared(rectifier());
  const double VTE = 1.8 * thermal(NOMINAL);
  for (const double VD : {-0.1, 0.0, 0.2, 0.6, 0.9}) {
    const double EXPECTED = 2.5e-9 * (std::exp(VD / VTE) - 1.0);
    const DiodeSpicePoint BARE = DiodeSpice::evaluate(VD, DEVICE, NO_GMIN);
    EXPECT_NEAR(BARE.current, EXPECTED, 1e-13 * std::abs(EXPECTED)) << VD;
    EXPECT_NEAR(BARE.conductance, 2.5e-9 * std::exp(VD / VTE) / VTE, 1e-13 * BARE.conductance)
        << VD;
    const DiodeSpicePoint KEPT = DiodeSpice::evaluate(VD, DEVICE, 1e-9);
    EXPECT_DOUBLE_EQ(KEPT.current, BARE.current + 1e-9 * VD) << VD;
    EXPECT_DOUBLE_EQ(KEPT.conductance, BARE.conductance + 1e-9) << VD;
  }
  EXPECT_DOUBLE_EQ(DiodeSpice::evaluate(0.6, DEVICE).current,
                   DiodeSpice::evaluate(0.6, DEVICE, 1e-12).current);
}

/**
 * @test In reverse the current is -IS (1 + (3 N vt / (e v))^3): it joins the forward branch
 *       at -3 N vt in value and in slope, and is within a part in a million of -IS at -75 V.
 */
TEST(DiodeSpiceTest, ReverseCurrentTendsToTheSaturationCurrent) {
  DiodeSpiceModel card = rectifier();
  card.bv.reset();
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double VTE = 1.8 * thermal(NOMINAL);

  const double VD = -2.0;
  const double CUBE = std::pow(3.0 * VTE / (std::numbers::e * VD), 3.0);
  const DiodeSpicePoint AT = DiodeSpice::evaluate(VD, DEVICE, NO_GMIN);
  EXPECT_NEAR(AT.current, -2.5e-9 * (1.0 + CUBE), 1e-13 * 2.5e-9);
  EXPECT_NEAR(AT.conductance, 2.5e-9 * 3.0 * CUBE / VD, 1e-12 * AT.conductance);

  // Either side of -3 N vt, where the two branches differ: the forward one above it and
  // the reverse one below.
  EXPECT_NEAR(DiodeSpice::evaluate(-2.0 * VTE, DEVICE, NO_GMIN).current,
              2.5e-9 * (std::exp(-2.0) - 1.0), 1e-13 * 2.5e-9);
  EXPECT_NEAR(DiodeSpice::evaluate(-4.0 * VTE, DEVICE, NO_GMIN).current,
              -2.5e-9 * (1.0 + std::pow(3.0 / (std::numbers::e * -4.0), 3.0)), 1e-13 * 2.5e-9);

  const double JOIN = -3.0 * VTE;
  const DiodeSpicePoint ABOVE = DiodeSpice::evaluate(JOIN, DEVICE, NO_GMIN);
  const DiodeSpicePoint BELOW = DiodeSpice::evaluate(std::nextafter(JOIN, -1.0), DEVICE, NO_GMIN);
  EXPECT_NEAR(BELOW.current, ABOVE.current, 1e-12 * std::abs(ABOVE.current));
  EXPECT_NEAR(BELOW.conductance, ABOVE.conductance, 1e-12 * ABOVE.conductance);

  EXPECT_NEAR(DiodeSpice::evaluate(-75.0, DEVICE, NO_GMIN).current, -2.5e-9, 1e-6 * 2.5e-9);
}

/**
 * @test Beyond breakdown the current is -IS exp(-(BV' + v) / (NBV vt)), and BV' is where
 *       SPICE's matching puts it: IS (exp((BV - BV') / (NBV vt)) - 1 + BV' / vt) is IBV to
 *       a thousandth.
 */
TEST(DiodeSpiceTest, BreakdownVoltageIsMatchedToIbv) {
  DiodeSpiceModel card = rectifier();
  card.nbv = 2.4;
  card.ibv = 1.0e-3;
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double VT = thermal(NOMINAL);
  const double VTB = 2.4 * VT;
  EXPECT_DOUBLE_EQ(DEVICE.vteBreakdown, VTB);
  EXPECT_LT(DEVICE.breakdownVolts, 74.5);
  EXPECT_GT(DEVICE.breakdownVolts, 73.5);
  const double MATCHED =
      2.5e-9 * (std::exp((75.0 - DEVICE.breakdownVolts) / VTB) - 1.0 + DEVICE.breakdownVolts / VT);
  EXPECT_NEAR(MATCHED, 1.0e-3, 1.0e-3 * 1.0e-3);

  const double VD = -75.3;
  const double EXPONENTIAL = std::exp(-(DEVICE.breakdownVolts + VD) / VTB);
  const DiodeSpicePoint AT = DiodeSpice::evaluate(VD, DEVICE, NO_GMIN);
  EXPECT_NEAR(AT.current, -2.5e-9 * EXPONENTIAL, 1e-13 * 2.5e-9 * EXPONENTIAL);
  EXPECT_NEAR(AT.conductance, 2.5e-9 * EXPONENTIAL / VTB, 1e-13 * AT.conductance);
}

/**
 * @test A breakdown current just above what the reverse branch carries is matched in a
 *       second pass: after one the matched expression is 0.2 % off IBV.
 */
TEST(DiodeSpiceTest, BreakdownMatchingTakesThePassesItNeeds) {
  DiodeSpiceModel card = rectifier();
  card.ibv = 7.5e-6;
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double VT = thermal(NOMINAL);
  const double VTB = 1.8 * VT;
  ASSERT_GT(7.5e-6, 2.5e-9 * 75.0 / VT);
  const double MATCHED =
      2.5e-9 * (std::exp((75.0 - DEVICE.breakdownVolts) / VTB) - 1.0 + DEVICE.breakdownVolts / VT);
  EXPECT_NEAR(MATCHED, 7.5e-6, 1.0e-3 * 7.5e-6);
  EXPECT_NEAR(DEVICE.breakdownVolts, 74.7812148, 1e-6);
}

/** @test An IBV below what the reverse branch carries at BV leaves the breakdown voltage as BV. */
TEST(DiodeSpiceTest, BreakdownCurrentBelowTheReverseCurrentLeavesBv) {
  DiodeSpiceModel card = rectifier();
  card.is = 1.0e-6;
  card.bv = 5.0;
  card.ibv = 1.0e-5; // IS BV / vt is 1.9e-4 A
  EXPECT_DOUBLE_EQ(prepared(card).breakdownVolts, 5.0);
}

/**
 * @test A knee current bends the current toward its square root: with I0 the current
 *       without a knee, the device carries I0 / (1 + sqrt(I0 / IKF)) forward and
 *       I0 / (1 + sqrt(I0 / -IKR)) beyond -3 N vt.
 */
TEST(DiodeSpiceTest, KneeCurrentsBendTheCurrent) {
  DiodeSpiceModel card = rectifier();
  const DiodeSpiceDevice PLAIN = prepared(card);
  card.ikf = 2.0e-3;
  card.ikr = 4.0e-6;
  const DiodeSpiceDevice KNEED = prepared(card);

  for (const double VD : {0.5, 0.7, 0.9}) {
    const double PLAIN_AMPERES = DiodeSpice::evaluate(VD, PLAIN, NO_GMIN).current;
    const double EXPECTED = PLAIN_AMPERES / (1.0 + std::sqrt(PLAIN_AMPERES / 2.0e-3));
    EXPECT_NEAR(DiodeSpice::evaluate(VD, KNEED, NO_GMIN).current, EXPECTED, 1e-13 * EXPECTED) << VD;
  }
  for (const double VD : {-1.0, -75.0, -75.4}) {
    const double PLAIN_AMPERES = DiodeSpice::evaluate(VD, PLAIN, NO_GMIN).current;
    const double EXPECTED = PLAIN_AMPERES / (1.0 + std::sqrt(PLAIN_AMPERES / -4.0e-6));
    EXPECT_NEAR(DiodeSpice::evaluate(VD, KNEED, NO_GMIN).current, EXPECTED,
                1e-13 * std::abs(EXPECTED))
        << VD;
  }
}

/**
 * @test The conductance is the slope of the current in every region, with and without knee
 *       currents: forward, reverse, beyond breakdown.
 */
TEST(DiodeSpiceTest, ConductanceIsTheSlopeOfTheCurrent) {
  DiodeSpiceModel card = rectifier();
  const DiodeSpiceDevice PLAIN = prepared(card);
  card.ikf = 2.0e-3;
  card.ikr = 4.0e-6;
  const DiodeSpiceDevice KNEED = prepared(card);

  // The reverse current changes by a part in ten thousand over a volt: its slope is taken
  // over a wider step than the exponentials'. No point is at rest, where a knee's square
  // root has no second derivative and a difference across it is not the slope.
  const std::vector<std::pair<double, double>> POINTS = {
      {-75.5, 1e-6}, {-75.2, 1e-6}, {-1.0, 1e-4}, {-0.5, 1e-4}, {-0.05, 1e-6},
      {0.05, 1e-6},  {0.3, 1e-6},   {0.6, 1e-6},  {0.85, 1e-6}, {1.1, 1e-6}};
  for (const DiodeSpiceDevice* device : {&PLAIN, &KNEED}) {
    for (const auto& [VD, STEP] : POINTS) {
      const double SLOPE = currentSlope(VD, *device, STEP);
      const double GIVEN = DiodeSpice::evaluate(VD, *device, NO_GMIN).conductance;
      EXPECT_NEAR(GIVEN, SLOPE, 2e-6 * std::abs(SLOPE))
          << VD << (device == &KNEED ? " with knees" : " plain");
    }
  }
}

/**
 * @test Above an exponent of 80 the forward and the breakdown exponentials go on along
 *       their tangents: five above it the value is six times the one at 80 and the slope
 *       is the one at 80.
 */
TEST(DiodeSpiceTest, ExponentialAboveEightyFollowsItsTangent) {
  DiodeSpiceModel card = rectifier();
  card.bv = 6.2;
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double VTE = 1.8 * thermal(NOMINAL);
  const double AT_EIGHTY = std::exp(80.0);

  const DiodeSpicePoint FORWARD = DiodeSpice::evaluate(85.0 * VTE, DEVICE, NO_GMIN);
  EXPECT_NEAR(FORWARD.current, DEVICE.saturation * (AT_EIGHTY * 6.0 - 1.0),
              1e-12 * DEVICE.saturation * AT_EIGHTY * 6.0);
  EXPECT_NEAR(FORWARD.conductance, DEVICE.saturation * AT_EIGHTY / VTE,
              1e-12 * FORWARD.conductance);

  const DiodeSpicePoint BROKEN =
      DiodeSpice::evaluate(-(DEVICE.breakdownVolts + 85.0 * VTE), DEVICE, NO_GMIN);
  EXPECT_NEAR(BROKEN.current, -DEVICE.saturation * AT_EIGHTY * 6.0,
              1e-12 * DEVICE.saturation * AT_EIGHTY * 6.0);
  EXPECT_NEAR(BROKEN.conductance, DEVICE.saturation * AT_EIGHTY / VTE, 1e-12 * BROKEN.conductance);
}

/** @test Far beyond what a solve passes through, either way, the values stay finite. */
TEST(DiodeSpiceTest, ValuesStayFiniteFarFromRest) {
  const DiodeSpiceDevice DEVICE = prepared(rectifier());
  for (const double VD : {-1000.0, -100.0, 20.0, 100.0, 1000.0}) {
    const DiodeSpicePoint AT = DiodeSpice::evaluate(VD, DEVICE);
    EXPECT_TRUE(std::isfinite(AT.current)) << VD;
    EXPECT_TRUE(std::isfinite(AT.conductance)) << VD;
    EXPECT_GT(AT.conductance, 0.0) << VD;
    const DiodeSpiceCharge STORED = DiodeSpice::charge(VD, AT, DEVICE);
    EXPECT_TRUE(std::isfinite(STORED.coulombs)) << VD;
    EXPECT_TRUE(std::isfinite(STORED.farads)) << VD;
  }
}

/* ----------------------------- Charge ----------------------------- */

/**
 * @test Without a transit time the charge is the depletion charge: none at rest, where the
 *       capacitance is CJO; CJO / (1 - v / VJ)^M in reverse; and the capacitance is the
 *       slope of the charge on both sides of FC VJ.
 */
TEST(DiodeSpiceTest, DepletionChargeAndItsCapacitance) {
  DiodeSpiceModel card = rectifier();
  card.tt = 0.0;
  const DiodeSpiceDevice DEVICE = prepared(card);

  EXPECT_NEAR(chargeAt(0.0, DEVICE).coulombs, 0.0, 1e-27);
  EXPECT_NEAR(chargeAt(0.0, DEVICE).farads, 4.0e-12, 4.0e-12 * 1e-12);
  EXPECT_NEAR(chargeAt(-5.0, DEVICE).farads, 4.0e-12 / std::pow(1.0 + 5.0 / 0.6, 0.33),
              4.0e-12 * 1e-12);

  for (const double VD : {-20.0, -1.0, 0.1, 0.29, 0.31, 0.5, 0.9}) {
    const double STEP = 1e-6;
    const double SLOPE =
        (chargeAt(VD + STEP, DEVICE).coulombs - chargeAt(VD - STEP, DEVICE).coulombs) /
        (2.0 * STEP);
    EXPECT_NEAR(chargeAt(VD, DEVICE).farads, SLOPE, 1e-7 * SLOPE) << VD;
  }
}

/** @test At FC VJ the charge and the capacitance of the two sides meet. */
TEST(DiodeSpiceTest, DepletionChargeIsContinuousWhereItTurnsStraight) {
  DiodeSpiceModel card = rectifier();
  card.tt = 0.0;
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double JOIN = DEVICE.straightFrom;
  const DiodeSpiceCharge BELOW = chargeAt(std::nextafter(JOIN, 0.0), DEVICE);
  const DiodeSpiceCharge ABOVE = chargeAt(JOIN, DEVICE);
  EXPECT_NEAR(BELOW.coulombs, ABOVE.coulombs, 1e-12 * ABOVE.coulombs);
  EXPECT_NEAR(BELOW.farads, ABOVE.farads, 1e-12 * ABOVE.farads);
  // Above, the capacitance is a straight line of slope CJO M / (VJ (1 - FC)^(1 + M)).
  const double SLOPE = 4.0e-12 * 0.33 / (DEVICE.potential * std::pow(0.5, 1.33));
  EXPECT_NEAR(chargeAt(JOIN + 0.2, DEVICE).farads - ABOVE.farads, 0.2 * SLOPE, 1e-10 * 0.2 * SLOPE);
}

/** @test The transit time adds TT times the current to the charge and TT times its slope. */
TEST(DiodeSpiceTest, TransitTimeAddsTheDiffusionCharge) {
  DiodeSpiceModel card = rectifier();
  const DiodeSpiceDevice WITH = prepared(card);
  card.tt = 0.0;
  const DiodeSpiceDevice WITHOUT = prepared(card);
  for (const double VD : {-1.0, 0.4, 0.8}) {
    const DiodeSpicePoint AT = DiodeSpice::evaluate(VD, WITH);
    const DiodeSpiceCharge STORED = DiodeSpice::charge(VD, AT, WITH);
    const DiodeSpiceCharge DEPLETION = DiodeSpice::charge(VD, AT, WITHOUT);
    EXPECT_DOUBLE_EQ(STORED.coulombs, 6.0e-9 * AT.current + DEPLETION.coulombs) << VD;
    EXPECT_DOUBLE_EQ(STORED.farads, 6.0e-9 * AT.conductance + DEPLETION.farads) << VD;
  }
}

/* ----------------------------- Step Limiting ----------------------------- */

/** @test A step that is not limited comes back as it was proposed, bit for bit. */
TEST(DiodeSpiceTest, UnlimitedStepIsTheProposal) {
  const DiodeSpiceDevice DEVICE = prepared(rectifier());
  const double VTE = DEVICE.vte;
  // Below the critical voltage, within two N vt of the last, and a small step in reverse.
  for (const auto& [PROPOSED, PREVIOUS] : std::vector<std::pair<double, double>>{
           {0.3, 0.0},
           {DEVICE.vCritical + 0.5, DEVICE.vCritical + 0.5 - 1.9 * VTE},
           {-3.0, -1.0},
           {-1.5, 0.6},
           {-74.0, -70.0},
           {-75.0625, -75.03125}}) {
    EXPECT_EQ(DiodeSpice::limit(PROPOSED, PREVIOUS, DEVICE), PROPOSED) << PROPOSED;
  }
}

/**
 * @test A step up the exponential is taken by its logarithm: from a forward voltage to
 *       v0 + N vt (2 + ln((v - v0) / (N vt) - 2)), from one at or below zero to
 *       N vt ln(v / (N vt)).
 */
TEST(DiodeSpiceTest, StepUpTheExponentialIsLimited) {
  const DiodeSpiceDevice DEVICE = prepared(rectifier());
  const double VTE = DEVICE.vte;
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(5.0, 0.7, DEVICE),
                   0.7 + VTE * (2.0 + std::log((5.0 - 0.7) / VTE - 2.0)));
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(5.0, 0.0, DEVICE), VTE * std::log(5.0 / VTE));
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(5.0, -2.0, DEVICE), VTE * std::log(5.0 / VTE));
  // Down from far up, still above the critical voltage.
  const double HIGH = DEVICE.vCritical + 1.0;
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(HIGH - 0.4, HIGH, DEVICE),
                   HIGH - VTE * (2.0 + std::log(0.4 / VTE + 2.0)));
}

/**
 * @test A step into reverse goes no further than twice the previous voltage less a volt,
 *       or, from a forward voltage, than a volt below its negative.
 */
TEST(DiodeSpiceTest, StepIntoReverseIsLimited) {
  const DiodeSpiceDevice DEVICE = prepared(rectifier());
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(-50.0, -1.0, DEVICE), -3.0);
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(-50.0, 0.0, DEVICE), -1.0);
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(-10.0, 0.6, DEVICE), -1.6);
}

/**
 * @test A step down the breakdown exponential is taken by its logarithm, in the voltage
 *       past BV': from p0 past it to p0 + NBV vt (2 + ln((p - p0) / (NBV vt) - 2)).
 */
TEST(DiodeSpiceTest, StepDownTheBreakdownExponentialIsLimited) {
  DiodeSpiceModel card = rectifier();
  card.is = 1.0e-12;
  card.bv = 6.2;
  card.ibv = 1.0e-3;
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double VTB = DEVICE.vteBreakdown;
  const double PAST_OLD = 0.9;
  const double PAST_NEW = 4.0;
  ASSERT_GT(PAST_NEW, DEVICE.vCritical);
  const double EXPECTED = -(PAST_OLD + VTB * (2.0 + std::log((PAST_NEW - PAST_OLD) / VTB - 2.0)) +
                            DEVICE.breakdownVolts);
  const double LIMITED = DiodeSpice::limit(-(PAST_NEW + DEVICE.breakdownVolts),
                                           -(PAST_OLD + DEVICE.breakdownVolts), DEVICE);
  EXPECT_NEAR(LIMITED, EXPECTED, 1e-12);
  EXPECT_LT(LIMITED, -(PAST_OLD + DEVICE.breakdownVolts));
  EXPECT_GT(LIMITED, -(PAST_NEW + DEVICE.breakdownVolts));
}

/**
 * @test A card with a breakdown coefficient of its own limits each exponential by its own
 *       coefficient: a step up the forward one by N vt, whatever NBV is.
 */
TEST(DiodeSpiceTest, ForwardStepIsLimitedByTheEmissionCoefficientWhateverNbvIs) {
  DiodeSpiceModel card = rectifier();
  card.is = 1.0e-12;
  card.bv = 6.2;
  card.ibv = 1.0e-3;
  card.nbv = 2.0 * card.n;
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double VTE = DEVICE.vte;
  ASSERT_DOUBLE_EQ(DEVICE.vteBreakdown, 2.0 * VTE);
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(5.0, 0.7, DEVICE),
                   0.7 + VTE * (2.0 + std::log((5.0 - 0.7) / VTE - 2.0)));
  EXPECT_DOUBLE_EQ(DiodeSpice::limit(5.0, 0.0, DEVICE), VTE * std::log(5.0 / VTE));
}

/**
 * @test A step into reverse that ends within ten thermal voltages of the breakdown voltage
 *       is read as a step along the breakdown exponential and is not held; one that ends
 *       further from it is held to twice the previous voltage less a volt.
 */
TEST(DiodeSpiceTest, StepToJustShortOfBreakdownIsNotLimited) {
  DiodeSpiceModel card = rectifier();
  card.is = 1.0e-12;
  card.bv = 6.2;
  card.ibv = 1.0e-3;
  const DiodeSpiceDevice DEVICE = prepared(card);
  const double SHORT = -DEVICE.breakdownVolts + 5.0 * DEVICE.vteBreakdown;
  ASSERT_LT(SHORT, 2.0 * -1.0 - 1.0);
  EXPECT_EQ(DiodeSpice::limit(SHORT, -1.0, DEVICE), SHORT);
  // Further from breakdown than ten of its thermal voltages, the step into reverse is held.
  const double FAR = -DEVICE.breakdownVolts + 20.0 * DEVICE.vteBreakdown;
  ASSERT_LT(FAR, 2.0 * -1.0 - 1.0);
  EXPECT_EQ(DiodeSpice::limit(FAR, -1.0, DEVICE), -3.0);
}

/* ----------------------------- Stamp ----------------------------- */

/**
 * @test The stamp of a device with a series resistance, each of its three nets held where
 *       it was linearized, takes the resistance's current at the anode, gives the
 *       junction's at the cathode, and leaves their difference at the inner node.
 */
TEST(DiodeSpiceTest, StampCarriesTheResistanceAndTheJunction) {
  const DiodeSpiceDevice DEVICE = prepared(rectifier());
  const double ANODE = 0.9;
  const double INNER = 0.78;
  const double CATHODE = 0.1;
  const double VD = INNER - CATHODE;
  const DiodeSpicePoint AT = DiodeSpice::evaluate(VD, DEVICE);
  const auto PINNED = pinTerminals({ANODE, INNER, CATHODE}, [&](MnaSystem& mna) {
    DiodeSpice::stamp(mna, terminalNet(0), terminalNet(1), terminalNet(2), VD, AT, DEVICE);
  });
  ASSERT_TRUE(PINNED.solved);
  const double THROUGH_RESISTANCE = (ANODE - INNER) / 0.6;
  expectCurrent(PINNED.into[0], THROUGH_RESISTANCE, "anode");
  expectCurrent(PINNED.into[1], AT.current - THROUGH_RESISTANCE, "inner");
  expectCurrent(PINNED.into[2], -AT.current, "cathode");
}

/** @test Without a series resistance the inner net is the anode's and the stamp is the junction. */
TEST(DiodeSpiceTest, StampWithoutResistanceIsTheJunction) {
  DiodeSpiceModel card = rectifier();
  card.rs = 0.0;
  const DiodeSpiceDevice DEVICE = prepared(card);
  EXPECT_EQ(DEVICE.seriesSiemens, 0.0);
  for (const double VD : {-75.3, -2.0, 0.65}) {
    const DiodeSpicePoint AT = DiodeSpice::evaluate(VD, DEVICE);
    const auto PINNED = pinTerminals({VD, 0.0}, [&](MnaSystem& mna) {
      DiodeSpice::stamp(mna, terminalNet(0), terminalNet(0), terminalNet(1), VD, AT, DEVICE);
    });
    ASSERT_TRUE(PINNED.solved);
    expectCurrent(PINNED.into[0], AT.current, "anode");
    expectCurrent(PINNED.into[1], -AT.current, "cathode");
  }
}

/**
 * @test A 5 V source, 1 kOhm and the diode solve by limit(), evaluate() and stamp() to the
 *       circuit's own point: the resistor's current is the junction's at the solved
 *       junction voltage, and the series resistance drops that current times RS.
 */
TEST(DiodeSpiceTest, NewtonLoopSolvesADiodeUnderAResistor) {
  const DiodeSpiceDevice DEVICE = prepared(rectifier());
  constexpr NetID SOURCE = 1;
  constexpr NetID ANODE = 2;
  constexpr NetID INNER = 3;
  constexpr double OHMS = 1.0e3;

  double vd = 0.0;
  double anode = 0.0;
  double inner = 0.0;
  bool settled = false;
  for (int iteration = 0; iteration < 100 && !settled; ++iteration) {
    const DiodeSpicePoint AT = DiodeSpice::evaluate(vd, DEVICE);
    MnaSystem mna(4);
    mna.addVoltageSource(SOURCE, 0, 5.0);
    mna.addConductance(SOURCE, ANODE, 1.0 / OHMS);
    DiodeSpice::stamp(mna, ANODE, INNER, 0, vd, AT, DEVICE);
    const auto RESULT = mna.solve();
    ASSERT_TRUE(RESULT.success);
    anode = RESULT.nodeVoltages[ANODE];
    inner = RESULT.nodeVoltages[INNER];
    const double NEXT = DiodeSpice::limit(inner, vd, DEVICE);
    settled = NEXT == inner && std::abs(NEXT - vd) < 1e-13;
    vd = NEXT;
  }
  ASSERT_TRUE(settled);
  const double AMPERES = DiodeSpice::evaluate(vd, DEVICE).current;
  EXPECT_NEAR((5.0 - anode) / OHMS, AMPERES, 1e-9 * AMPERES);
  EXPECT_NEAR(anode - inner, AMPERES * 0.6, 1e-9 * AMPERES * 0.6);
  EXPECT_GT(AMPERES, 4.0e-3);
  EXPECT_LT(AMPERES, 4.5e-3);
}
