/**
 * @file JfetSpice_uTest.cpp
 * @brief Unit tests for SPICE's junction field-effect transistor.
 *
 * Expected values are written out from the model's equations in each test:
 * the thermal voltage is Boltzmann's constant over the elementary charge
 * times the temperature, and a slope is compared with a central difference
 * of the quantity it is the slope of. The comparison with ngspice's device
 * is a development test of the ngspice module.
 */

#include "src/sim/electronics/devices/nonlinear/inc/JfetSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/utst/StampProbe.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

using sim::electronics::devices::nonlinear::JfetSpice;
using sim::electronics::devices::nonlinear::JfetSpiceCharge;
using sim::electronics::devices::nonlinear::JfetSpiceDevice;
using sim::electronics::devices::nonlinear::JfetSpiceInstance;
using sim::electronics::devices::nonlinear::JfetSpiceModel;
using sim::electronics::devices::nonlinear::JfetSpiceNets;
using sim::electronics::devices::nonlinear::JfetSpicePoint;
using sim::electronics::devices::nonlinear::JfetSpiceVoltages;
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

/// A small-signal transistor's card: every part of the model present.
JfetSpiceModel smallSignal() {
  JfetSpiceModel card;
  card.vto = -1.4;
  card.beta = 1.3e-3;
  card.lambda = 4.0e-3;
  card.b = 0.8;
  card.rd = 12.0;
  card.rs = 9.0;
  card.is = 3.0e-14;
  card.cgs = 4.0e-12;
  card.cgd = 2.0e-12;
  card.pb = 0.8;
  return card;
}

/// The same card with the plain square law and no resistances.
JfetSpiceModel squareLaw() {
  JfetSpiceModel card = smallSignal();
  card.b = 1.0;
  card.rd = 0.0;
  card.rs = 0.0;
  return card;
}

/// A card's device, which the card must give.
JfetSpiceDevice prepared(const JfetSpiceModel& card, const JfetSpiceInstance& instance = {}) {
  JfetSpiceDevice device;
  EXPECT_TRUE(JfetSpice::prepare(card, instance, device));
  return device;
}

/// Whether a card is refused, and the device left as it was.
bool refused(const JfetSpiceModel& card, const JfetSpiceInstance& instance = {}) {
  JfetSpiceDevice device;
  device.saturation = -7.0;
  return !JfetSpice::prepare(card, instance, device) && device.saturation == -7.0;
}

/// One gate junction's current as the model has it: the exponential down to -3 vt, the
/// cubic below.
double junctionCurrent(double v, double saturation, double vt) {
  if (v >= -3.0 * vt) {
    return saturation * (std::exp(v / vt) - 1.0);
  }
  const double ARG = std::pow(3.0 * vt / (v * std::numbers::e), 3.0);
  return -saturation * (1.0 + ARG);
}

/// Gate junction voltage pairs (vgs, vgd) over the regions: saturated, linear and cut
/// off with the drain above the source, the same three with it below, and a gate
/// junction forward.
std::vector<std::pair<double, double>> regions() {
  return {{-0.5, -6.0}, {-1.0, -4.0}, {0.0, -0.3},  {-0.6, -0.9}, {-2.0, -7.0}, {-6.0, -0.5},
          {-4.0, -1.0}, {-0.3, 0.0},  {-0.9, -0.6}, {-7.0, -2.0}, {0.55, -3.0}, {0.3, 0.5}};
}

} // namespace

/* ----------------------------- Preparation ----------------------------- */

/** @test At the nominal temperature and an area of one the device has the card's values. */
TEST(JfetSpiceTest, PrepareAtNominalKeepsTheCardsValues) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double VT = thermal(NOMINAL);
  EXPECT_EQ(D.sign, 1.0);
  EXPECT_DOUBLE_EQ(D.beta, 1.3e-3);
  EXPECT_DOUBLE_EQ(D.threshold, -1.4);
  EXPECT_EQ(D.lambda, 4.0e-3);
  EXPECT_EQ(D.b, 0.8);
  EXPECT_DOUBLE_EQ(D.bFac, (1.0 - 0.8) / (0.8 + 1.4));
  EXPECT_DOUBLE_EQ(D.saturation, 3.0e-14);
  EXPECT_DOUBLE_EQ(D.vt, VT);
  EXPECT_DOUBLE_EQ(D.vCritical, VT * std::log(VT / (std::numbers::sqrt2 * 3.0e-14)));
  EXPECT_DOUBLE_EQ(D.drainSiemens, 1.0 / 12.0);
  EXPECT_DOUBLE_EQ(D.sourceSiemens, 1.0 / 9.0);
  EXPECT_NEAR(D.capacitanceGs, 4.0e-12, 1e-24);
  EXPECT_NEAR(D.capacitanceGd, 2.0e-12, 1e-24);
  EXPECT_NEAR(D.depletion.potential, 0.8, 1e-13);
  EXPECT_EQ(D.depletion.grading, 0.5);
  EXPECT_NEAR(D.depletion.straightFrom, 0.4, 1e-13);
  EXPECT_NEAR(D.depletion.f1, 0.8 * (1.0 - std::sqrt(0.5)) / 0.5, 1e-13);
  EXPECT_DOUBLE_EQ(D.depletion.f2, std::pow(0.5, 1.5));
  EXPECT_DOUBLE_EQ(D.depletion.f3, 1.0 - 0.5 * 1.5);
}

/** @test The default card: SPICE's defaults, and a plain square law (B = 1). */
TEST(JfetSpiceTest, DefaultCardIsSpicesDefaults) {
  const JfetSpiceDevice D = prepared(JfetSpiceModel{});
  EXPECT_DOUBLE_EQ(D.threshold, -2.0);
  EXPECT_DOUBLE_EQ(D.beta, 1.0e-4);
  EXPECT_EQ(D.lambda, 0.0);
  EXPECT_EQ(D.bFac, 0.0);
  EXPECT_DOUBLE_EQ(D.saturation, 1.0e-14);
  EXPECT_EQ(D.drainSiemens, 0.0);
  EXPECT_EQ(D.sourceSiemens, 0.0);
  EXPECT_EQ(D.capacitanceGs, 0.0);
  EXPECT_EQ(D.capacitanceGd, 0.0);
  EXPECT_NEAR(D.depletion.potential, 1.0, 1e-13);
}

/** @test A P-channel card is the N-channel device with its sign reversed. */
TEST(JfetSpiceTest, PChannelIsTheNChannelWithItsSignReversed) {
  JfetSpiceModel card = smallSignal();
  const JfetSpiceDevice N = prepared(card);
  card.pChannel = true;
  const JfetSpiceDevice P = prepared(card);
  EXPECT_EQ(P.sign, -1.0);
  EXPECT_EQ(P.beta, N.beta);
  EXPECT_EQ(P.threshold, N.threshold);
  EXPECT_EQ(P.saturation, N.saturation);
  EXPECT_EQ(P.capacitanceGs, N.capacitanceGs);
  EXPECT_EQ(P.depletion.potential, N.depletion.potential);
}

/**
 * @test The area multiplies the transconductance parameter, the saturation current, the
 *       capacitances and the resistances' conductances. The critical voltage is of the
 *       card's own saturation current at any area.
 */
TEST(JfetSpiceTest, AreaScalesTheCurrentsTheResistancesAndTheCapacitances) {
  const JfetSpiceDevice ONE = prepared(smallSignal());
  const JfetSpiceDevice THREE = prepared(smallSignal(), {.area = 3.0, .temp = NOMINAL});
  EXPECT_DOUBLE_EQ(THREE.beta, 3.0 * ONE.beta);
  EXPECT_DOUBLE_EQ(THREE.saturation, 3.0 * ONE.saturation);
  EXPECT_DOUBLE_EQ(THREE.capacitanceGs, 3.0 * ONE.capacitanceGs);
  EXPECT_DOUBLE_EQ(THREE.capacitanceGd, 3.0 * ONE.capacitanceGd);
  EXPECT_DOUBLE_EQ(THREE.drainSiemens, 3.0 * ONE.drainSiemens);
  EXPECT_DOUBLE_EQ(THREE.sourceSiemens, 3.0 * ONE.sourceSiemens);
  EXPECT_EQ(THREE.vCritical, ONE.vCritical);
  EXPECT_EQ(THREE.threshold, ONE.threshold);
  EXPECT_EQ(THREE.bFac, ONE.bFac);
  EXPECT_EQ(THREE.depletion.potential, ONE.depletion.potential);
}

/**
 * @test The threshold falls by TCV a kelvin, or rises by VTOTC a kelvin when the card
 *       gives that; the transconductance parameter goes as (T / TNOM)^BEX, or by
 *       BETATCE percent a kelvin compounded when the card gives that.
 */
TEST(JfetSpiceTest, ThresholdAndTransconductanceFollowTheirTemperatureLaws) {
  JfetSpiceModel card = smallSignal();
  card.tcv = 1.5e-3;
  card.bex = -1.6;
  const double HOT_KELVIN = 360.15;
  const JfetSpiceDevice HOT = prepared(card, {.area = 1.0, .temp = HOT_KELVIN});
  EXPECT_NEAR(HOT.threshold, -1.4 - 1.5e-3 * 60.0, 1e-13);
  EXPECT_NEAR(HOT.beta, 1.3e-3 * std::pow(HOT_KELVIN / NOMINAL, -1.6), 1e-17);

  card.vtotc = -2.0e-3;
  card.betatce = -0.4;
  const JfetSpiceDevice OTHER = prepared(card, {.area = 1.0, .temp = HOT_KELVIN});
  EXPECT_NEAR(OTHER.threshold, -1.4 - 2.0e-3 * 60.0, 1e-13);
  EXPECT_NEAR(OTHER.beta, 1.3e-3 * std::pow(1.01, -0.4 * 60.0), 1e-17);

  // A coefficient of zero that the card gives stands in place of the other law too.
  card.vtotc = 0.0;
  card.betatce = 0.0;
  const JfetSpiceDevice HELD = prepared(card, {.area = 1.0, .temp = HOT_KELVIN});
  EXPECT_DOUBLE_EQ(HELD.threshold, -1.4);
  EXPECT_DOUBLE_EQ(HELD.beta, 1.3e-3);
}

/**
 * @test The gate junctions' saturation current goes as exp((T / TNOM - 1) EG / vt), with
 *       vt at the device temperature, times (T / TNOM)^XTI when the card gives XTI.
 */
TEST(JfetSpiceTest, SaturationCurrentFollowsItsTemperatureLaw) {
  JfetSpiceModel card = smallSignal();
  card.eg = 1.05;
  const double HOT_KELVIN = 360.15;
  const double RATIO = HOT_KELVIN / NOMINAL;
  const double LAW = 3.0e-14 * std::exp((RATIO - 1.0) * 1.05 / thermal(HOT_KELVIN));
  const JfetSpiceDevice HOT = prepared(card, {.area = 1.0, .temp = HOT_KELVIN});
  EXPECT_NEAR(HOT.saturation, LAW, 1e-12 * LAW);
  EXPECT_DOUBLE_EQ(HOT.vt, thermal(HOT_KELVIN));
  EXPECT_NEAR(HOT.vCritical, HOT.vt * std::log(HOT.vt / (std::numbers::sqrt2 * LAW)), 1e-12);
  EXPECT_GT(HOT.saturation, 5.0e2 * 3.0e-14);

  card.xti = 2.4;
  const JfetSpiceDevice WITH_POWER = prepared(card, {.area = 1.0, .temp = HOT_KELVIN});
  EXPECT_NEAR(WITH_POWER.saturation, LAW * std::pow(RATIO, 2.4), 1e-12 * LAW);

  // An exponent of zero that the card gives is the exponential alone.
  card.xti = 0.0;
  EXPECT_NEAR(prepared(card, {.area = 1.0, .temp = HOT_KELVIN}).saturation, LAW, 1e-12 * LAW);
}

/**
 * @test The gate junctions' potential falls and their capacitances rise with
 *       temperature, and both are the card's at the nominal temperature whatever that is.
 */
TEST(JfetSpiceTest, JunctionPotentialAndCapacitancesMoveWithTemperature) {
  JfetSpiceModel card = smallSignal();
  card.tnom = 320.0;
  const JfetSpiceDevice AT_NOMINAL = prepared(card, {.area = 1.0, .temp = 320.0});
  EXPECT_NEAR(AT_NOMINAL.depletion.potential, 0.8, 1e-13);
  EXPECT_NEAR(AT_NOMINAL.capacitanceGs, 4.0e-12, 1e-23);
  EXPECT_NEAR(AT_NOMINAL.capacitanceGd, 2.0e-12, 1e-23);

  const JfetSpiceDevice HOT = prepared(card, {.area = 1.0, .temp = 390.0});
  EXPECT_LT(HOT.depletion.potential, 0.8 - 0.05);
  EXPECT_GT(HOT.capacitanceGs, 4.0e-12 * 1.02);
  // Both capacitances move by one factor, and the straight continuation with the
  // potential.
  EXPECT_NEAR(HOT.capacitanceGd / HOT.capacitanceGs, 0.5, 1e-13);
  EXPECT_NEAR(HOT.depletion.straightFrom, 0.5 * HOT.depletion.potential, 1e-13);
  EXPECT_NEAR(HOT.depletion.f1, HOT.depletion.potential * (1.0 - std::sqrt(0.5)) / 0.5, 1e-13);
  // The capacitance moves by half the potential's relative fall less 400e-6 per kelvin,
  // each taken from the reference temperature. The law's own reference potential is
  // within a few parts in a billion of the device's there.
  const auto FROM_REFERENCE = [](double potentialAt, double potentialReference, double kelvin) {
    return 400e-6 * (kelvin - 300.15) - (potentialAt - potentialReference) / potentialReference;
  };
  const double PBO = prepared(card, {.area = 1.0, .temp = 300.15}).depletion.potential;
  EXPECT_NEAR(HOT.capacitanceGs / AT_NOMINAL.capacitanceGs,
              (1.0 + 0.5 * FROM_REFERENCE(HOT.depletion.potential, PBO, 390.0)) /
                  (1.0 + 0.5 * FROM_REFERENCE(0.8, PBO, 320.0)),
              1e-7);
}

/** @test An FC above 0.95 is 0.95: the capacitance is straight from 0.95 PB. */
TEST(JfetSpiceTest, FcAboveItsLimitIsTheLimit) {
  JfetSpiceModel card = smallSignal();
  card.fc = 0.99;
  const JfetSpiceDevice D = prepared(card);
  EXPECT_NEAR(D.depletion.straightFrom, 0.95 * 0.8, 1e-13);
  EXPECT_NEAR(D.depletion.f2, std::pow(0.05, 1.5), 1e-15);
  EXPECT_NEAR(D.depletion.f3, 1.0 - 0.95 * 1.5, 1e-13);
  card.fc = 0.95;
  EXPECT_EQ(prepared(card).depletion.straightFrom, D.depletion.straightFrom);
}

/** @test prepare() refuses a card or an instance that cannot be a transistor. */
TEST(JfetSpiceTest, PrepareRefusesWhatCannotBeATransistor) {
  const double NAN_VALUE = std::numeric_limits<double>::quiet_NaN();
  const double INF = std::numeric_limits<double>::infinity();
  EXPECT_FALSE(refused(smallSignal()));

  for (const double KELVIN : {0.0, -5.0, NAN_VALUE, INF}) {
    EXPECT_TRUE(refused(smallSignal(), {.area = 1.0, .temp = KELVIN})) << KELVIN;
    JfetSpiceModel card = smallSignal();
    card.tnom = KELVIN;
    EXPECT_TRUE(refused(card)) << KELVIN;
  }
  for (const double AREA : {0.0, -1.0, NAN_VALUE, INF}) {
    EXPECT_TRUE(refused(smallSignal(), {.area = AREA, .temp = NOMINAL})) << AREA;
  }

  // Values that must be above zero.
  for (double JfetSpiceModel::* const FIELD :
       {&JfetSpiceModel::beta, &JfetSpiceModel::is, &JfetSpiceModel::pb}) {
    for (const double VALUE : {0.0, -1.0e-3, NAN_VALUE, INF}) {
      JfetSpiceModel card = smallSignal();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
  }
  // Values that may be zero and not below it.
  for (double JfetSpiceModel::* const FIELD :
       {&JfetSpiceModel::lambda, &JfetSpiceModel::b, &JfetSpiceModel::rd, &JfetSpiceModel::rs,
        &JfetSpiceModel::cgs, &JfetSpiceModel::cgd}) {
    for (const double VALUE : {-1.0e-3, NAN_VALUE, INF}) {
      JfetSpiceModel card = smallSignal();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
    JfetSpiceModel card = smallSignal();
    card.*FIELD = 0.0;
    EXPECT_FALSE(refused(card));
  }
  // Values that must be numbers.
  for (double JfetSpiceModel::* const FIELD :
       {&JfetSpiceModel::vto, &JfetSpiceModel::tcv, &JfetSpiceModel::bex, &JfetSpiceModel::eg}) {
    for (const double VALUE : {NAN_VALUE, INF, -INF}) {
      JfetSpiceModel card = smallSignal();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
  }
  for (std::optional<double> JfetSpiceModel::* const FIELD :
       {&JfetSpiceModel::vtotc, &JfetSpiceModel::betatce, &JfetSpiceModel::xti}) {
    for (const double VALUE : {NAN_VALUE, INF, -INF}) {
      JfetSpiceModel card = smallSignal();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
  }
  for (const double FC : {-0.1, 1.0, 1.5, NAN_VALUE}) {
    JfetSpiceModel card = smallSignal();
    card.fc = FC;
    EXPECT_TRUE(refused(card)) << FC;
  }
  // A positive threshold is an enhancement device, and a card may give one.
  JfetSpiceModel card = smallSignal();
  card.vto = 0.3;
  EXPECT_FALSE(refused(card));
}

/** @test A threshold equal to PB leaves the doping-tail factor without a value: refused. */
TEST(JfetSpiceTest, ThresholdAtTheJunctionPotentialIsRefused) {
  JfetSpiceModel card = smallSignal();
  card.vto = 0.8;
  EXPECT_TRUE(refused(card));
  card.vto = 0.8000001;
  EXPECT_FALSE(refused(card));
}

/** @test A temperature that takes the junction potential to zero or below is refused. */
TEST(JfetSpiceTest, JunctionPotentialBroughtBelowZeroIsRefused) {
  JfetSpiceModel card = smallSignal();
  card.pb = 0.2;
  EXPECT_FALSE(refused(card));
  EXPECT_TRUE(refused(card, {.area = 1.0, .temp = 500.0}));
}

/** @test A quantity that the temperature laws take out of a double's range is refused. */
TEST(JfetSpiceTest, QuantityThatIsNotFiniteIsRefused) {
  JfetSpiceModel card = smallSignal();
  card.bex = 400.0;
  EXPECT_FALSE(refused(card));
  EXPECT_TRUE(refused(card, {.area = 1.0, .temp = 2000.0}));
  card = smallSignal();
  card.xti = -400.0;
  card.tnom = 2.0;
  EXPECT_TRUE(refused(card));
}

/**
 * @test A junction potential below zero is refused where the temperature law alone would
 *       not refuse it: cold, the law adds a quarter of a volt to the card's potential.
 */
TEST(JfetSpiceTest, PotentialBelowZeroIsRefusedWhereColdWouldLiftIt) {
  const JfetSpiceInstance COLD{.area = 1.0, .temp = 233.15};
  JfetSpiceModel card = smallSignal();
  card.pb = 0.05;
  card.cgs = 0.0;
  card.cgd = 0.0;
  ASSERT_FALSE(refused(card, COLD));
  EXPECT_GT(prepared(card, COLD).depletion.potential, 0.25);
  card.pb = -0.05;
  EXPECT_TRUE(refused(card, COLD));
}

/**
 * @test A capacitance that the temperature law turns negative is refused, and so is a
 *       negative one that the law would turn positive: a potential of 50 mV, cold, is
 *       several times itself at temperature, and the law's factor is below zero.
 */
TEST(JfetSpiceTest, CapacitanceTurnedNegativeByTemperatureIsRefused) {
  const JfetSpiceInstance COLD{.area = 1.0, .temp = 233.15};
  JfetSpiceModel base = smallSignal();
  base.pb = 0.05;
  base.cgs = 0.0;
  base.cgd = 0.0;
  ASSERT_FALSE(refused(base, COLD));
  for (double JfetSpiceModel::* const FIELD : {&JfetSpiceModel::cgs, &JfetSpiceModel::cgd}) {
    JfetSpiceModel card = base;
    card.*FIELD = 4.0e-12;
    EXPECT_FALSE(refused(card));
    EXPECT_TRUE(refused(card, COLD));
    card.*FIELD = -4.0e-12;
    EXPECT_TRUE(refused(card, COLD));
  }
}

/**
 * @test A current or a transconductance that the area takes below the least double, and
 *       a resistance whose inverse is above the largest, are refused.
 */
TEST(JfetSpiceTest, QuantityThatTheAreaOrAnInverseTakesOutOfRangeIsRefused) {
  const JfetSpiceInstance SPECK{.area = 1.0e-30, .temp = NOMINAL};
  ASSERT_FALSE(refused(smallSignal(), SPECK));
  JfetSpiceModel card = smallSignal();
  card.is = 1.0e-300;
  EXPECT_FALSE(refused(card));
  EXPECT_TRUE(refused(card, SPECK));
  card = smallSignal();
  card.beta = 1.0e-300;
  EXPECT_FALSE(refused(card));
  EXPECT_TRUE(refused(card, SPECK));
  for (double JfetSpiceModel::* const FIELD : {&JfetSpiceModel::rd, &JfetSpiceModel::rs}) {
    card = smallSignal();
    card.*FIELD = 1.0e-310;
    EXPECT_TRUE(refused(card));
  }
}

/* ----------------------------- Channel Current ----------------------------- */

/** @test With the gate at or below the threshold at both ends the channel carries nothing. */
TEST(JfetSpiceTest, CutOffChannelCarriesNothing) {
  const JfetSpiceDevice D = prepared(smallSignal());
  for (const auto& [VGS, VGD] : std::vector<std::pair<double, double>>{
           {-1.4, -6.0}, {-2.0, -7.0}, {-6.0, -1.4}, {-7.0, -2.0}}) {
    const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, D, NO_GMIN);
    EXPECT_EQ(AT.channelCurrent, 0.0) << VGS << " " << VGD;
    EXPECT_EQ(AT.gm, 0.0) << VGS << " " << VGD;
    EXPECT_EQ(AT.gds, 0.0) << VGS << " " << VGD;
  }
}

/**
 * @test The plain square law (B = 1). Saturated: BETA (1 + LAMBDA vds) vgst^2, with
 *       gm = 2 BETA (1 + LAMBDA vds) vgst and gds = LAMBDA BETA vgst^2. Linear:
 *       BETA (1 + LAMBDA vds) vds (2 vgst - vds).
 */
TEST(JfetSpiceTest, PlainSquareLawSaturatedAndLinear) {
  const JfetSpiceDevice D = prepared(squareLaw());
  const double BETA = 1.3e-3;
  const double LAMBDA = 4.0e-3;
  {
    const double VGS = -0.5;
    const double VDS = 5.0;
    const double VGST = VGS + 1.4;
    const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGS - VDS, D, NO_GMIN);
    EXPECT_NEAR(AT.channelCurrent, BETA * (1.0 + LAMBDA * VDS) * VGST * VGST, 1e-18);
    EXPECT_NEAR(AT.gm, 2.0 * BETA * (1.0 + LAMBDA * VDS) * VGST, 1e-17);
    EXPECT_NEAR(AT.gds, LAMBDA * BETA * VGST * VGST, 1e-19);
    EXPECT_NEAR(AT.channelCurrent, 1.074e-3, 1e-6);
  }
  {
    const double VGS = 0.0;
    const double VDS = 0.3;
    const double VGST = 1.4;
    const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGS - VDS, D, NO_GMIN);
    EXPECT_NEAR(AT.channelCurrent, BETA * (1.0 + LAMBDA * VDS) * VDS * (2.0 * VGST - VDS), 1e-18);
    EXPECT_NEAR(AT.gm, 2.0 * BETA * (1.0 + LAMBDA * VDS) * VDS, 1e-17);
  }
}

/**
 * @test The doping tail: with bFac = (1 - B) / (PB - VTO), saturated the law is
 *       BETA (1 + LAMBDA vds) vgst^2 (B + bFac vgst), and linear it is
 *       BETA (1 + LAMBDA vds) vds (vds (bFac vds - B) + vgst (2 B + 3 bFac (vgst - vds))).
 *       At the pinch-off of the junction potential, vgst = PB - VTO, the saturated law
 *       is the plain one whatever B is.
 */
TEST(JfetSpiceTest, DopingTailBendsTheSquareLaw) {
  for (const double B : {0.0, 0.35, 0.8, 1.6}) {
    JfetSpiceModel card = squareLaw();
    card.b = B;
    const JfetSpiceDevice D = prepared(card);
    const double BETA = 1.3e-3;
    const double LAMBDA = 4.0e-3;
    const double BFAC = (1.0 - B) / (0.8 + 1.4);
    {
      const double VGST = 0.9;
      const double VDS = 5.0;
      const JfetSpicePoint AT = JfetSpice::evaluate(VGST - 1.4, VGST - 1.4 - VDS, D, NO_GMIN);
      EXPECT_NEAR(AT.channelCurrent, BETA * (1.0 + LAMBDA * VDS) * VGST * VGST * (B + BFAC * VGST),
                  1e-18)
          << B;
    }
    {
      const double VGST = 1.1;
      const double VDS = 0.4;
      const JfetSpicePoint AT = JfetSpice::evaluate(VGST - 1.4, VGST - 1.4 - VDS, D, NO_GMIN);
      EXPECT_NEAR(AT.channelCurrent,
                  BETA * (1.0 + LAMBDA * VDS) * VDS *
                      (VDS * (BFAC * VDS - B) + VGST * (2.0 * B + 3.0 * BFAC * (VGST - VDS))),
                  1e-18)
          << B;
    }
    {
      // The gate at the junction potential: forward, and the model has no limit there.
      const double VGST = 0.8 + 1.4;
      const double VDS = 5.0;
      const JfetSpicePoint AT = JfetSpice::evaluate(0.8, 0.8 - VDS, D, NO_GMIN);
      EXPECT_NEAR(AT.channelCurrent, BETA * (1.0 + LAMBDA * VDS) * VGST * VGST, 1e-15) << B;
    }
  }
}

/** @test The linear and the saturated laws meet at vds = vgst, in value and in both slopes. */
TEST(JfetSpiceTest, LinearAndSaturatedLawsMeet) {
  for (const double B : {0.35, 1.0, 1.6}) {
    JfetSpiceModel card = squareLaw();
    card.b = B;
    const JfetSpiceDevice D = prepared(card);
    const double VGS = -0.4;
    const double EDGE = VGS + 1.4;
    const JfetSpicePoint BELOW = JfetSpice::evaluate(VGS, VGS - (EDGE - 1e-9), D, NO_GMIN);
    const JfetSpicePoint ABOVE = JfetSpice::evaluate(VGS, VGS - (EDGE + 1e-9), D, NO_GMIN);
    EXPECT_NEAR(BELOW.channelCurrent, ABOVE.channelCurrent, 1e-11) << B;
    EXPECT_NEAR(BELOW.gm, ABOVE.gm, 1e-10) << B;
    EXPECT_NEAR(BELOW.gds, ABOVE.gds, 1e-10) << B;
  }
}

/**
 * @test With the drain below the source the channel is the same one turned round: the
 *       current at (vgs, vgd) is the negative of the current at (vgd, vgs), and each gate
 *       junction keeps its own current.
 */
TEST(JfetSpiceTest, DrainBelowTheSourceIsTheChannelTurnedRound) {
  const JfetSpiceDevice D = prepared(smallSignal());
  for (const auto& [VGS, VGD] : regions()) {
    const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, D);
    const JfetSpicePoint TURNED = JfetSpice::evaluate(VGD, VGS, D);
    EXPECT_NEAR(TURNED.channelCurrent, -AT.channelCurrent, 1e-18) << VGS << " " << VGD;
    EXPECT_EQ(TURNED.gateSourceCurrent, AT.gateDrainCurrent) << VGS << " " << VGD;
    EXPECT_EQ(TURNED.gateDrainCurrent, AT.gateSourceCurrent) << VGS << " " << VGD;
    EXPECT_EQ(TURNED.ggs, AT.ggd) << VGS << " " << VGD;
    // The two ends' voltages move together when vgs moves at a fixed vds, so the slope
    // by vgs is that of either way round with its sign; the slope by vds is not.
    EXPECT_NEAR(TURNED.gm, -AT.gm, 1e-15) << VGS << " " << VGD;
  }
}

/**
 * @test Each conductance is the slope it is named for: gm of the channel current by vgs
 *       with vds fixed, gds of it by vds with vgs fixed, and ggs and ggd of each gate
 *       junction's current by its own voltage.
 */
TEST(JfetSpiceTest, ConductancesAreTheSlopesOfTheCurrents) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double H = 1e-6;
  for (const auto& [VGS, VGD] : regions()) {
    SCOPED_TRACE(testing::Message() << "vgs " << VGS << ", vgd " << VGD);
    const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, D);
    const auto CHANNEL = [&D](double vgs, double vgd) {
      return JfetSpice::evaluate(vgs, vgd, D).channelCurrent;
    };
    const double BY_VGS = (CHANNEL(VGS + H, VGD + H) - CHANNEL(VGS - H, VGD - H)) / (2.0 * H);
    const double BY_VDS = (CHANNEL(VGS, VGD - H) - CHANNEL(VGS, VGD + H)) / (2.0 * H);
    EXPECT_NEAR(AT.gm, BY_VGS, 1e-7 * std::abs(BY_VGS) + 1e-12);
    EXPECT_NEAR(AT.gds, BY_VDS, 1e-7 * std::abs(BY_VDS) + 1e-12);
    const double GGS = (JfetSpice::evaluate(VGS + H, VGD, D).gateSourceCurrent -
                        JfetSpice::evaluate(VGS - H, VGD, D).gateSourceCurrent) /
                       (2.0 * H);
    const double GGD = (JfetSpice::evaluate(VGS, VGD + H, D).gateDrainCurrent -
                        JfetSpice::evaluate(VGS, VGD - H, D).gateDrainCurrent) /
                       (2.0 * H);
    EXPECT_NEAR(AT.ggs, GGS, 1e-6 * std::abs(GGS) + 1e-18);
    EXPECT_NEAR(AT.ggd, GGD, 1e-6 * std::abs(GGD) + 1e-18);
  }
}

/* ----------------------------- Gate Junctions ----------------------------- */

/**
 * @test Each gate junction carries IS (exp(v / vt) - 1) down to -3 vt and
 *       -IS (1 + (3 vt / (e v))^3) below, of its own voltage alone, and the two branches
 *       meet at -3 vt.
 */
TEST(JfetSpiceTest, GateJunctionsCarryTheirOwnCurrents) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double VT = thermal(NOMINAL);
  for (const double V : {0.6, 0.3, 0.0, -0.05, -3.0 * VT, -4.0 * VT, -0.5, -8.0}) {
    const JfetSpicePoint AT = JfetSpice::evaluate(V, -2.0, D, NO_GMIN);
    const double EXPECTED = junctionCurrent(V, 3.0e-14, VT);
    EXPECT_NEAR(AT.gateSourceCurrent, EXPECTED, 1e-12 * std::abs(EXPECTED) + 1e-30) << V;
    EXPECT_NEAR(AT.gateDrainCurrent, junctionCurrent(-2.0, 3.0e-14, VT), 1e-27) << V;
    const JfetSpicePoint OTHER = JfetSpice::evaluate(-2.0, V, D, NO_GMIN);
    EXPECT_EQ(OTHER.gateDrainCurrent, AT.gateSourceCurrent) << V;
    EXPECT_EQ(OTHER.ggd, AT.ggs) << V;
  }
  const double EDGE = -3.0 * VT;
  EXPECT_NEAR(JfetSpice::evaluate(EDGE - 1e-12, -2.0, D, NO_GMIN).gateSourceCurrent,
              JfetSpice::evaluate(EDGE + 1e-12, -2.0, D, NO_GMIN).gateSourceCurrent, 1e-24);
  EXPECT_NEAR(JfetSpice::evaluate(-50.0, -2.0, D, NO_GMIN).gateSourceCurrent, -3.0e-14, 1e-20);
}

/** @test gmin is a conductance across each gate junction: gmin v in its current, gmin in its slope.
 */
TEST(JfetSpiceTest, GminIsAcrossEachGateJunction) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double GMIN = 2.0e-9;
  const JfetSpicePoint BARE = JfetSpice::evaluate(-1.0, -4.0, D, NO_GMIN);
  const JfetSpicePoint WITH = JfetSpice::evaluate(-1.0, -4.0, D, GMIN);
  EXPECT_NEAR(WITH.gateSourceCurrent - BARE.gateSourceCurrent, GMIN * -1.0, 1e-21);
  EXPECT_NEAR(WITH.gateDrainCurrent - BARE.gateDrainCurrent, GMIN * -4.0, 1e-21);
  EXPECT_NEAR(WITH.ggs - BARE.ggs, GMIN, 1e-21);
  EXPECT_NEAR(WITH.ggd - BARE.ggd, GMIN, 1e-21);
  EXPECT_EQ(WITH.channelCurrent, BARE.channelCurrent);
  EXPECT_EQ(WITH.gm, BARE.gm);
  EXPECT_EQ(WITH.gds, BARE.gds);
  // SPICE's default.
  const JfetSpicePoint DEFAULT = JfetSpice::evaluate(-1.0, -4.0, D);
  EXPECT_NEAR(DEFAULT.ggs - BARE.ggs, 1.0e-12, 1e-24);
}

/** @test Above an exponent of 80 a gate junction's exponential follows its tangent. */
TEST(JfetSpiceTest, ExponentialAboveEightyFollowsItsTangent) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double VT = thermal(NOMINAL);
  const double AT_80 = 80.0 * VT;
  const JfetSpicePoint EDGE = JfetSpice::evaluate(AT_80, -1.0, D, NO_GMIN);
  const JfetSpicePoint BEYOND = JfetSpice::evaluate(AT_80 + 5.0, -1.0, D, NO_GMIN);
  EXPECT_NEAR(BEYOND.gateSourceCurrent, EDGE.gateSourceCurrent + EDGE.ggs * 5.0,
              1e-9 * BEYOND.gateSourceCurrent);
  EXPECT_NEAR(BEYOND.ggs, EDGE.ggs, 1e-9 * EDGE.ggs);
  EXPECT_TRUE(std::isfinite(JfetSpice::evaluate(1.0e4, 1.0e4, D).gateSourceCurrent));
}

/* ----------------------------- Charges ----------------------------- */

/**
 * @test Each gate junction stores its depletion charge at a grading of one half:
 *       2 PB C (1 - sqrt(1 - v / PB)) below FC PB, with the capacitance
 *       C / sqrt(1 - v / PB), each of its own voltage and its own capacitance.
 */
TEST(JfetSpiceTest, ChargesAreTheTwoJunctionsDepletionCharges) {
  const JfetSpiceDevice D = prepared(smallSignal());
  for (const auto& [VGS, VGD] : std::vector<std::pair<double, double>>{
           {-0.5, -6.0}, {0.0, -0.3}, {0.3, 0.39}, {-7.0, 0.1}}) {
    const JfetSpiceCharge Q = JfetSpice::charge(VGS, VGD, D);
    EXPECT_NEAR(Q.gs, 2.0 * 0.8 * 4.0e-12 * (1.0 - std::sqrt(1.0 - VGS / 0.8)), 1e-24) << VGS;
    EXPECT_NEAR(Q.gsFarads, 4.0e-12 / std::sqrt(1.0 - VGS / 0.8), 1e-24) << VGS;
    EXPECT_NEAR(Q.gd, 2.0 * 0.8 * 2.0e-12 * (1.0 - std::sqrt(1.0 - VGD / 0.8)), 1e-24) << VGD;
    EXPECT_NEAR(Q.gdFarads, 2.0e-12 / std::sqrt(1.0 - VGD / 0.8), 1e-24) << VGD;
  }
}

/**
 * @test Above FC PB the capacitance goes on along the straight line it has there, and
 *       the charge is that line's: both meet the curve at FC PB, and the capacitance
 *       rises by C / (2 PB (1 - FC)^1.5) a volt.
 */
TEST(JfetSpiceTest, CapacitanceIsStraightAboveFcTimesThePotential) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double EDGE = 0.4;
  const JfetSpiceCharge BELOW = JfetSpice::charge(EDGE - 1e-10, EDGE - 1e-10, D);
  const JfetSpiceCharge ABOVE = JfetSpice::charge(EDGE + 1e-10, EDGE + 1e-10, D);
  EXPECT_NEAR(BELOW.gs, ABOVE.gs, 1e-20);
  EXPECT_NEAR(BELOW.gsFarads, ABOVE.gsFarads, 1e-20);
  EXPECT_NEAR(BELOW.gd, ABOVE.gd, 1e-20);
  const double SLOPE = 4.0e-12 / (2.0 * 0.8 * std::pow(0.5, 1.5));
  const JfetSpiceCharge FAR = JfetSpice::charge(0.7, 0.9, D);
  EXPECT_NEAR(FAR.gsFarads, 4.0e-12 / std::sqrt(0.5) + SLOPE * 0.3, 1e-23);
  EXPECT_NEAR(FAR.gdFarads, 0.5 * (4.0e-12 / std::sqrt(0.5) + SLOPE * 0.5), 1e-23);
  // The charge is the curve's at the edge and the straight capacitance's integral from it.
  const double AT_EDGE = 2.0 * 0.8 * 4.0e-12 * (1.0 - std::sqrt(0.5));
  const double FARADS_AT_EDGE = 4.0e-12 / std::sqrt(0.5);
  EXPECT_NEAR(FAR.gs, AT_EDGE + FARADS_AT_EDGE * 0.3 + 0.5 * SLOPE * 0.3 * 0.3, 1e-23);
  EXPECT_NEAR(FAR.gd, 0.5 * (AT_EDGE + FARADS_AT_EDGE * 0.5 + 0.5 * SLOPE * 0.5 * 0.5), 1e-23);
  // Past the junction potential, where the curve has no value.
  EXPECT_TRUE(std::isfinite(JfetSpice::charge(2.0, 2.0, D).gs));
}

/** @test Each capacitance is the slope of its charge, below and above FC PB. */
TEST(JfetSpiceTest, CapacitancesAreTheSlopesOfTheCharges) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double H = 1e-6;
  for (const double V : {-6.0, -0.5, 0.0, 0.3, 0.5, 0.75}) {
    const JfetSpiceCharge AT = JfetSpice::charge(V, V - 0.2, D);
    const double GS =
        (JfetSpice::charge(V + H, V - 0.2, D).gs - JfetSpice::charge(V - H, V - 0.2, D).gs) /
        (2.0 * H);
    const double GD =
        (JfetSpice::charge(V, V - 0.2 + H, D).gd - JfetSpice::charge(V, V - 0.2 - H, D).gd) /
        (2.0 * H);
    EXPECT_NEAR(AT.gsFarads, GS, 1e-7 * GS) << V;
    EXPECT_NEAR(AT.gdFarads, GD, 1e-7 * GD) << V;
  }
}

/** @test A card without capacitances stores nothing. */
TEST(JfetSpiceTest, CardWithoutCapacitancesStoresNothing) {
  JfetSpiceModel card = smallSignal();
  card.cgs = 0.0;
  card.cgd = 0.0;
  const JfetSpiceCharge Q = JfetSpice::charge(-0.5, 0.6, prepared(card));
  EXPECT_EQ(Q.gs, 0.0);
  EXPECT_EQ(Q.gsFarads, 0.0);
  EXPECT_EQ(Q.gd, 0.0);
  EXPECT_EQ(Q.gdFarads, 0.0);
}

/* ----------------------------- Step Limiting ----------------------------- */

/** @test A step that is not limited returns both proposals bit for bit. */
TEST(JfetSpiceTest, UnlimitedStepIsTheProposal) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const JfetSpiceVoltages V = JfetSpice::limit(-0.5000000001, -3.2, -0.51, -3.0, D);
  EXPECT_EQ(V.vgs, -0.5000000001);
  EXPECT_EQ(V.vgd, -3.2);
  EXPECT_FALSE(V.limited);
}

/**
 * @test Each gate junction's step up its exponential is limited on its own, with the
 *       thermal voltage and the one critical voltage: a step of 4 V up from 0.6 V
 *       becomes vt (2 + ln(4 / vt - 2)).
 */
TEST(JfetSpiceTest, EachJunctionsStepUpItsExponentialIsLimited) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const double VT = thermal(NOMINAL);
  ASSERT_GT(D.vCritical, 0.6);
  ASSERT_LT(D.vCritical, 1.0);
  const double UP = 0.6 + VT * (2.0 + std::log(4.0 / VT - 2.0));

  const JfetSpiceVoltages SOURCE = JfetSpice::limit(4.6, -3.0, 0.6, -3.1, D);
  EXPECT_DOUBLE_EQ(SOURCE.vgs, UP);
  EXPECT_EQ(SOURCE.vgd, -3.0);
  EXPECT_TRUE(SOURCE.limited);

  const JfetSpiceVoltages DRAIN = JfetSpice::limit(0.61, 4.6, 0.6, 0.6, D);
  EXPECT_EQ(DRAIN.vgs, 0.61);
  EXPECT_DOUBLE_EQ(DRAIN.vgd, UP);
  EXPECT_TRUE(DRAIN.limited);
}

/**
 * @test A gate's step across the threshold is limited about it: from 1.6 V below the
 *       threshold a step to above it stops half a volt above the threshold, and from
 *       there a step far below stops half a volt below the threshold. The threshold is
 *       the device's at its temperature.
 */
TEST(JfetSpiceTest, GateStepAcrossTheThresholdIsLimited) {
  JfetSpiceModel card = smallSignal();
  const JfetSpiceDevice D = prepared(card);
  const JfetSpiceVoltages ON = JfetSpice::limit(0.2, 0.2, -3.0, -3.0, D);
  EXPECT_DOUBLE_EQ(ON.vgs, -1.4 + 0.5);
  EXPECT_DOUBLE_EQ(ON.vgd, -1.4 + 0.5);
  EXPECT_TRUE(ON.limited);
  const JfetSpiceVoltages OFF = JfetSpice::limit(-2.5, -0.95, -0.9, -0.9, D);
  EXPECT_DOUBLE_EQ(OFF.vgs, -1.4 - 0.5);
  EXPECT_EQ(OFF.vgd, -0.95);
  EXPECT_TRUE(OFF.limited);

  card.tcv = 5.0e-3;
  const JfetSpiceDevice HOT = prepared(card, {.area = 1.0, .temp = NOMINAL + 60.0});
  EXPECT_DOUBLE_EQ(JfetSpice::limit(0.2, -3.0, -3.0, -3.0, HOT).vgs, -1.7 + 0.5);
}

/** @test A step far into reverse is limited too: to twice the previous voltage less a volt. */
TEST(JfetSpiceTest, StepIntoReverseIsLimited) {
  const JfetSpiceDevice D = prepared(smallSignal());
  const JfetSpiceVoltages V = JfetSpice::limit(-30.0, -40.0, -2.0, 0.5, D);
  EXPECT_EQ(V.vgs, -5.0);
  EXPECT_EQ(V.vgd, -1.5);
  EXPECT_TRUE(V.limited);
}

/* ----------------------------- Stamp ----------------------------- */

/**
 * @test The stamp of a device without resistances, its three nets held where it was
 *       linearized, takes the channel current less the gate-drain junction's at the
 *       drain and the two junctions' currents at the gate; a P-channel device's are
 *       reversed.
 */
TEST(JfetSpiceTest, StampWithoutResistancesCarriesTheThreeCurrents) {
  JfetSpiceModel card = smallSignal();
  card.rd = 0.0;
  card.rs = 0.0;
  for (const bool P_CHANNEL : {false, true}) {
    card.pChannel = P_CHANNEL;
    const JfetSpiceDevice D = prepared(card);
    for (const auto& [VGS, VGD] : regions()) {
      SCOPED_TRACE(testing::Message() << "p " << P_CHANNEL << ", vgs " << VGS << ", vgd " << VGD);
      const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, D);
      // Drain, gate, source: the gate is at zero.
      const auto PINNED = pinTerminals({-D.sign * VGD, 0.0, -D.sign * VGS}, [&](MnaSystem& mna) {
        const JfetSpiceNets NETS{terminalNet(0), terminalNet(1), terminalNet(2), terminalNet(0),
                                 terminalNet(2)};
        JfetSpice::stamp(mna, NETS, VGS, VGD, AT, D);
      });
      ASSERT_TRUE(PINNED.solved);
      expectCurrent(PINNED.into[0], D.sign * (AT.channelCurrent - AT.gateDrainCurrent), "drain");
      expectCurrent(PINNED.into[1], D.sign * (AT.gateSourceCurrent + AT.gateDrainCurrent), "gate");
      expectCurrent(PINNED.into[2], -D.sign * (AT.channelCurrent + AT.gateSourceCurrent), "source");
    }
  }
}

/**
 * @test The stamp is the linearization: with the nets held a little away from where the
 *       device was linearized, the terminal currents move by the conductances times the
 *       moves of the voltages.
 */
TEST(JfetSpiceTest, StampIsTheLinearizationAboutItsPoint) {
  JfetSpiceModel card = smallSignal();
  card.rd = 0.0;
  card.rs = 0.0;
  const JfetSpiceDevice D = prepared(card);
  const double VGS = 0.45;
  const double VGD = -0.6;
  const double DS = 3.0e-3;
  const double DD = -2.0e-3;
  const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, D);
  const auto PINNED = pinTerminals({-(VGD + DD), 0.0, -(VGS + DS)}, [&](MnaSystem& mna) {
    const JfetSpiceNets NETS{terminalNet(0), terminalNet(1), terminalNet(2), terminalNet(0),
                             terminalNet(2)};
    JfetSpice::stamp(mna, NETS, VGS, VGD, AT, D);
  });
  ASSERT_TRUE(PINNED.solved);
  const double CHANNEL = AT.channelCurrent + AT.gm * DS + AT.gds * (DS - DD);
  expectCurrent(PINNED.into[0], CHANNEL - (AT.gateDrainCurrent + AT.ggd * DD), "drain");
  expectCurrent(PINNED.into[1],
                AT.gateSourceCurrent + AT.ggs * DS + AT.gateDrainCurrent + AT.ggd * DD, "gate");
}

/**
 * @test With the two resistances the stamp has each between its terminal and its inner
 *       net: held at their voltages, a terminal takes its resistance's current and an
 *       inner net the difference between the device's current and that.
 */
TEST(JfetSpiceTest, StampCarriesTheTwoResistances) {
  const JfetSpiceDevice D = prepared(smallSignal());
  // Drain, gate, source, then the inner two.
  const std::vector<double> HELD = {5.0, -0.5, 0.0, 4.88, 0.09};
  const double VGS = HELD[1] - HELD[4];
  const double VGD = HELD[1] - HELD[3];
  const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, D);
  const auto PINNED = pinTerminals(HELD, [&](MnaSystem& mna) {
    const JfetSpiceNets NETS{terminalNet(0), terminalNet(1), terminalNet(2), terminalNet(3),
                             terminalNet(4)};
    JfetSpice::stamp(mna, NETS, VGS, VGD, AT, D);
  });
  ASSERT_TRUE(PINNED.solved);
  const double THROUGH_RD = (HELD[0] - HELD[3]) * D.drainSiemens;
  const double THROUGH_RS = (HELD[2] - HELD[4]) * D.sourceSiemens;
  expectCurrent(PINNED.into[0], THROUGH_RD, "drain");
  expectCurrent(PINNED.into[1], AT.gateSourceCurrent + AT.gateDrainCurrent, "gate");
  expectCurrent(PINNED.into[2], THROUGH_RS, "source");
  expectCurrent(PINNED.into[3], AT.channelCurrent - AT.gateDrainCurrent - THROUGH_RD,
                "inner drain");
  expectCurrent(PINNED.into[4], -(AT.channelCurrent + AT.gateSourceCurrent) - THROUGH_RS,
                "inner source");
  EXPECT_NEAR(THROUGH_RD, 0.01, 1e-12);
  EXPECT_NEAR(THROUGH_RS, -0.01, 1e-12);
}

/**
 * @test A self-biased common-source stage, 12 V through 2.2 kOhm to the drain, the gate
 *       to ground through 1 MOhm and the source to ground through 470 Ohm, solves by
 *       limit(), evaluate() and stamp() to the circuit's own point: each resistor
 *       carries its terminal's current and the inner nets sit a resistance's drop from
 *       their terminals. A P-channel device with the supply reversed solves to the same
 *       point reversed.
 */
TEST(JfetSpiceTest, NewtonLoopSolvesASelfBiasedStage) {
  constexpr NetID SUPPLY = 1;
  constexpr NetID DRAIN = 2;
  constexpr NetID GATE = 3;
  constexpr NetID SOURCE = 4;
  constexpr NetID INNER_DRAIN = 5;
  constexpr NetID INNER_SOURCE = 6;
  constexpr double LOAD_OHMS = 2.2e3;
  constexpr double GATE_OHMS = 1.0e6;
  constexpr double SOURCE_OHMS = 470.0;
  double nDrain = 0.0;
  for (const bool P_CHANNEL : {false, true}) {
    JfetSpiceModel card = smallSignal();
    card.pChannel = P_CHANNEL;
    const JfetSpiceDevice D = prepared(card);
    const JfetSpiceNets NETS{DRAIN, GATE, SOURCE, INNER_DRAIN, INNER_SOURCE};
    double vgs = 0.0;
    double vgd = 0.0;
    std::vector<double> v;
    bool settled = false;
    for (int iteration = 0; iteration < 200 && !settled; ++iteration) {
      const JfetSpicePoint AT = JfetSpice::evaluate(vgs, vgd, D);
      MnaSystem mna(7);
      mna.addVoltageSource(SUPPLY, 0, D.sign * 12.0);
      mna.addConductance(SUPPLY, DRAIN, 1.0 / LOAD_OHMS);
      mna.addConductance(GATE, 0, 1.0 / GATE_OHMS);
      mna.addConductance(SOURCE, 0, 1.0 / SOURCE_OHMS);
      JfetSpice::stamp(mna, NETS, vgs, vgd, AT, D);
      const auto RESULT = mna.solve();
      ASSERT_TRUE(RESULT.success);
      v = RESULT.nodeVoltages;
      const double SOLVED_GS = D.sign * (v[GATE] - v[INNER_SOURCE]);
      const double SOLVED_GD = D.sign * (v[GATE] - v[INNER_DRAIN]);
      const JfetSpiceVoltages NEXT = JfetSpice::limit(SOLVED_GS, SOLVED_GD, vgs, vgd, D);
      settled =
          !NEXT.limited && std::abs(NEXT.vgs - vgs) < 1e-13 && std::abs(NEXT.vgd - vgd) < 1e-13;
      vgs = NEXT.vgs;
      vgd = NEXT.vgd;
    }
    ASSERT_TRUE(settled);
    const JfetSpicePoint AT = JfetSpice::evaluate(vgs, vgd, D);
    const double ID = D.sign * (AT.channelCurrent - AT.gateDrainCurrent);
    const double IG = D.sign * (AT.gateSourceCurrent + AT.gateDrainCurrent);
    EXPECT_NEAR((v[SUPPLY] - v[DRAIN]) / LOAD_OHMS, ID, 1e-9 * std::abs(ID));
    EXPECT_NEAR(-v[GATE] / GATE_OHMS, IG, 1e-9 * std::abs(IG) + 1e-18);
    EXPECT_NEAR(v[SOURCE] / SOURCE_OHMS, ID + IG, 1e-9 * std::abs(ID));
    EXPECT_NEAR(v[DRAIN] - v[INNER_DRAIN], ID * 12.0, 1e-9 * std::abs(ID) * 12.0);
    EXPECT_NEAR(v[INNER_SOURCE] - v[SOURCE], (ID + IG) * 9.0, 1e-9 * std::abs(ID) * 9.0);
    // The source resistor's drop biases the gate below the source: about a milliampere,
    // the channel saturated.
    EXPECT_GT(D.sign * ID, 0.5e-3);
    EXPECT_LT(D.sign * ID, 2.0e-3);
    EXPECT_LT(vgs, -0.3);
    EXPECT_LT(vgd, vgs - 5.0);
    if (!P_CHANNEL) {
      nDrain = v[DRAIN];
    } else {
      EXPECT_NEAR(v[DRAIN], -nDrain, 1e-9);
    }
  }
}
