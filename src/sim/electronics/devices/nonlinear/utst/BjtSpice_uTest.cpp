/**
 * @file BjtSpice_uTest.cpp
 * @brief Unit tests for SPICE's bipolar transistor.
 *
 * Expected values are written out from the model's equations in each test:
 * the thermal voltage is Boltzmann's constant over the elementary charge
 * times the temperature, and a slope is compared with a central difference
 * of the quantity it is the slope of. The comparison with ngspice's device
 * is a development test of the ngspice module.
 */

#include "src/sim/electronics/devices/nonlinear/inc/BjtSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/utst/StampProbe.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

using sim::electronics::devices::nonlinear::BjtSpice;
using sim::electronics::devices::nonlinear::BjtSpiceCharge;
using sim::electronics::devices::nonlinear::BjtSpiceDevice;
using sim::electronics::devices::nonlinear::BjtSpiceInstance;
using sim::electronics::devices::nonlinear::BjtSpiceModel;
using sim::electronics::devices::nonlinear::BjtSpiceNets;
using sim::electronics::devices::nonlinear::BjtSpicePoint;
using sim::electronics::devices::nonlinear::BjtSpiceVoltages;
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

/// A switching transistor's card: every part of the model present.
BjtSpiceModel switching() {
  BjtSpiceModel card;
  card.is = 1.4e-14;
  card.bf = 255.0;
  card.nf = 1.02;
  card.vaf = 74.0;
  card.ikf = 0.28;
  card.ise = 1.4e-14;
  card.ne = 1.31;
  card.br = 6.1;
  card.nr = 1.01;
  card.var = 28.0;
  card.ikr = 0.012;
  card.isc = 3.0e-13;
  card.nc = 1.9;
  card.rb = 10.0;
  card.rbm = 2.5;
  card.re = 0.4;
  card.rc = 1.0;
  card.cje = 2.2e-11;
  card.vje = 0.71;
  card.mje = 0.38;
  card.tf = 4.1e-10;
  card.xtf = 3.0;
  card.vtf = 1.7;
  card.itf = 0.6;
  card.cjc = 7.3e-12;
  card.vjc = 0.68;
  card.mjc = 0.34;
  card.xcjc = 0.6;
  card.tr = 4.6e-8;
  card.xtb = 1.5;
  return card;
}

/// A prepared device; the test fails where the card is refused.
BjtSpiceDevice prepared(const BjtSpiceModel& card, const BjtSpiceInstance& instance = {}) {
  BjtSpiceDevice device;
  EXPECT_TRUE(BjtSpice::prepare(card, instance, device));
  return device;
}

/// Whether a card is refused, and the device left as it was.
bool refused(const BjtSpiceModel& card, const BjtSpiceInstance& instance = {}) {
  BjtSpiceDevice device;
  device.saturation = -7.0;
  return !BjtSpice::prepare(card, instance, device) && device.saturation == -7.0;
}

/// One junction's current as the model has it: the exponential down to -3 N vt, the
/// cubic below.
double junctionCurrent(double v, double saturation, double nVt) {
  if (v >= -3.0 * nVt) {
    return saturation * (std::exp(v / nVt) - 1.0);
  }
  const double ARG = std::pow(3.0 * nVt / (v * std::numbers::e), 3.0);
  return -saturation * (1.0 + ARG);
}

/// The stored charges at a set of junction voltages.
BjtSpiceCharge chargeAt(double vbe, double vbc, double vbx, const BjtSpiceDevice& device) {
  return BjtSpice::charge(vbe, vbc, vbx, BjtSpice::evaluate(vbe, vbc, device, NO_GMIN), device);
}

/// Junction voltage pairs in the four regions: forward active, saturated, reverse active
/// and cut off.
std::vector<std::pair<double, double>> regions() {
  return {{0.62, -4.0}, {0.7, -1.3}, {0.74, 0.55}, {0.68, 0.61},
          {-0.4, 0.66}, {0.2, 0.7},  {-1.0, -6.0}, {0.3, 0.2}};
}

} // namespace

/* ----------------------------- Preparation ----------------------------- */

/** @test At the nominal temperature and an area of one the device has the card's values. */
TEST(BjtSpiceTest, PrepareAtNominalKeepsTheCardsValues) {
  const BjtSpiceModel CARD = switching();
  const BjtSpiceDevice D = prepared(CARD);
  const double VT = thermal(NOMINAL);
  EXPECT_EQ(D.sign, 1.0);
  EXPECT_DOUBLE_EQ(D.vt, VT);
  EXPECT_DOUBLE_EQ(D.saturation, 1.4e-14);
  EXPECT_DOUBLE_EQ(D.betaForward, 255.0);
  EXPECT_DOUBLE_EQ(D.betaReverse, 6.1);
  EXPECT_DOUBLE_EQ(D.vtForward, 1.02 * VT);
  EXPECT_DOUBLE_EQ(D.vtReverse, 1.01 * VT);
  EXPECT_DOUBLE_EQ(D.leakBe, 1.4e-14);
  EXPECT_DOUBLE_EQ(D.vtLeakBe, 1.31 * VT);
  EXPECT_DOUBLE_EQ(D.leakBc, 3.0e-13);
  EXPECT_DOUBLE_EQ(D.vtLeakBc, 1.9 * VT);
  EXPECT_DOUBLE_EQ(D.inverseEarlyForward, 1.0 / 74.0);
  EXPECT_DOUBLE_EQ(D.inverseEarlyReverse, 1.0 / 28.0);
  EXPECT_DOUBLE_EQ(D.inverseKneeForward, 1.0 / 0.28);
  EXPECT_DOUBLE_EQ(D.inverseKneeReverse, 1.0 / 0.012);
  EXPECT_EQ(D.kneeExponent, 0.5);
  EXPECT_DOUBLE_EQ(D.collectorSiemens, 1.0);
  EXPECT_DOUBLE_EQ(D.emitterSiemens, 2.5);
  EXPECT_DOUBLE_EQ(D.baseOhms, 10.0);
  EXPECT_DOUBLE_EQ(D.leastBaseOhms, 2.5);
  EXPECT_EQ(D.baseHalfAmps, 0.0);
  EXPECT_NEAR(D.capacitanceBe, 2.2e-11, 1e-24);
  EXPECT_NEAR(D.be.potential, 0.71, 1e-14);
  EXPECT_EQ(D.be.grading, 0.38);
  EXPECT_NEAR(D.capacitanceBc, 7.3e-12, 1e-24);
  EXPECT_NEAR(D.bc.potential, 0.68, 1e-14);
  EXPECT_EQ(D.bc.grading, 0.34);
  EXPECT_EQ(D.innerShare, 0.6);
  EXPECT_EQ(D.transitForward, 4.1e-10);
  EXPECT_EQ(D.transitReverse, 4.6e-8);
  EXPECT_EQ(D.transitBias, 3.0);
  EXPECT_DOUBLE_EQ(D.transitPerVolt, 1.0 / (1.7 * 1.44));
  EXPECT_EQ(D.transitKneeAmps, 0.6);
  EXPECT_DOUBLE_EQ(D.vCritical, VT * std::log(VT / (std::numbers::sqrt2 * 1.4e-14)));
}

/** @test The straight continuation's constants are FC's: where it starts and f1 to f3. */
TEST(BjtSpiceTest, StraightContinuationFollowsFc) {
  BjtSpiceModel card = switching();
  card.fc = 0.4;
  const BjtSpiceDevice D = prepared(card);
  EXPECT_DOUBLE_EQ(D.be.straightFrom, 0.4 * D.be.potential);
  EXPECT_DOUBLE_EQ(D.be.f1, D.be.potential * (1.0 - std::pow(0.6, 1.0 - 0.38)) / (1.0 - 0.38));
  EXPECT_DOUBLE_EQ(D.be.f2, std::pow(0.6, 1.38));
  EXPECT_DOUBLE_EQ(D.be.f3, 1.0 - 0.4 * 1.38);
  EXPECT_DOUBLE_EQ(D.bc.straightFrom, 0.4 * D.bc.potential);
  EXPECT_DOUBLE_EQ(D.bc.f1, D.bc.potential * (1.0 - std::pow(0.6, 1.0 - 0.34)) / (1.0 - 0.34));
  EXPECT_DOUBLE_EQ(D.bc.f2, std::pow(0.6, 1.34));
  EXPECT_DOUBLE_EQ(D.bc.f3, 1.0 - 0.4 * 1.34);
}

/** @test A PNP has the NPN's device with the sign reversed. */
TEST(BjtSpiceTest, PnpIsTheNpnWithItsSignReversed) {
  BjtSpiceModel card = switching();
  const BjtSpiceDevice NPN = prepared(card);
  card.pnp = true;
  const BjtSpiceDevice PNP = prepared(card);
  EXPECT_EQ(PNP.sign, -1.0);
  EXPECT_EQ(PNP.saturation, NPN.saturation);
  EXPECT_EQ(PNP.capacitanceBc, NPN.capacitanceBc);
  const BjtSpicePoint A = BjtSpice::evaluate(0.7, -2.0, NPN);
  const BjtSpicePoint B = BjtSpice::evaluate(0.7, -2.0, PNP);
  EXPECT_EQ(A.collectorCurrent, B.collectorCurrent);
  EXPECT_EQ(A.baseCurrent, B.baseCurrent);
}

/**
 * @test The saturation and leakage currents and the gains follow their temperature laws:
 *       IS by exp((T / TNOM - 1) EG / vt) (T / TNOM)^XTI, a gain by (T / TNOM)^XTB, a
 *       leakage current by IS's factor to the power 1 / N, over the gain's factor.
 */
TEST(BjtSpiceTest, CurrentsAndGainsFollowTheirTemperatureLaws) {
  BjtSpiceModel card = switching();
  card.eg = 1.05;
  card.xti = 2.4;
  card.tnom = 290.0;
  const double T = 350.0;
  const BjtSpiceDevice D = prepared(card, {.area = 1.0, .temp = T});
  const double RATIO = T / 290.0;
  const double FACTOR_LOG = (RATIO - 1.0) * 1.05 / thermal(T) + 2.4 * std::log(RATIO);
  const double GAIN = std::pow(RATIO, 1.5);
  EXPECT_NEAR(D.saturation, 1.4e-14 * std::exp(FACTOR_LOG), 1e-12 * D.saturation);
  EXPECT_NEAR(D.betaForward, 255.0 * GAIN, 1e-12 * D.betaForward);
  EXPECT_NEAR(D.betaReverse, 6.1 * GAIN, 1e-12 * D.betaReverse);
  EXPECT_NEAR(D.leakBe, 1.4e-14 * std::exp(FACTOR_LOG / 1.31) / GAIN, 1e-12 * D.leakBe);
  EXPECT_NEAR(D.leakBc, 3.0e-13 * std::exp(FACTOR_LOG / 1.9) / GAIN, 1e-12 * D.leakBc);
  EXPECT_GT(D.saturation, 1.0e3 * 1.4e-14);
}

/**
 * @test A junction's potential falls and its capacitance rises with temperature, and both
 *       are the card's at the nominal temperature whatever that is.
 */
TEST(BjtSpiceTest, JunctionPotentialsAndCapacitancesMoveWithTemperature) {
  BjtSpiceModel card = switching();
  card.tnom = 320.0;
  const BjtSpiceDevice AT_NOMINAL = prepared(card, {.area = 1.0, .temp = 320.0});
  EXPECT_NEAR(AT_NOMINAL.be.potential, 0.71, 1e-13);
  EXPECT_NEAR(AT_NOMINAL.bc.potential, 0.68, 1e-13);
  EXPECT_NEAR(AT_NOMINAL.capacitanceBe, 2.2e-11, 1e-23);
  EXPECT_NEAR(AT_NOMINAL.capacitanceBc, 7.3e-12, 1e-23);

  const BjtSpiceDevice HOT = prepared(card, {.area = 1.0, .temp = 390.0});
  EXPECT_LT(HOT.be.potential, 0.71 - 0.05);
  EXPECT_LT(HOT.bc.potential, 0.68 - 0.05);
  EXPECT_GT(HOT.capacitanceBe, 2.2e-11 * 1.02);
  EXPECT_GT(HOT.capacitanceBc, 7.3e-12 * 1.02);
  // The capacitance moves by its grading coefficient times the potential's relative
  // fall less 400e-6 per kelvin, each taken from the reference temperature. The law's
  // own reference potential is within a few parts in a billion of the device's there.
  const auto FROM_REFERENCE = [](double potentialAt, double potentialReference, double kelvin) {
    return 400e-6 * (kelvin - 300.15) - (potentialAt - potentialReference) / potentialReference;
  };
  const BjtSpiceDevice REFERENCE = prepared(card, {.area = 1.0, .temp = 300.15});
  const double PBO = REFERENCE.be.potential;
  EXPECT_NEAR(HOT.capacitanceBe / AT_NOMINAL.capacitanceBe,
              (1.0 + 0.38 * FROM_REFERENCE(HOT.be.potential, PBO, 390.0)) /
                  (1.0 + 0.38 * FROM_REFERENCE(0.71, PBO, 320.0)),
              1e-7);
}

/**
 * @test The area multiplies the currents, the knee currents, the capacitances and the
 *       conductances of the resistances, and leaves the gains and the Early voltages.
 */
TEST(BjtSpiceTest, AreaScalesTheCurrentsTheResistancesAndTheCapacitances) {
  BjtSpiceModel card = switching();
  card.irb = 2.0e-5;
  const BjtSpiceDevice ONE = prepared(card);
  const BjtSpiceDevice FOUR = prepared(card, {.area = 4.0, .temp = NOMINAL});
  EXPECT_DOUBLE_EQ(FOUR.saturation, 4.0 * ONE.saturation);
  EXPECT_DOUBLE_EQ(FOUR.leakBe, 4.0 * ONE.leakBe);
  EXPECT_DOUBLE_EQ(FOUR.leakBc, 4.0 * ONE.leakBc);
  EXPECT_DOUBLE_EQ(FOUR.inverseKneeForward, ONE.inverseKneeForward / 4.0);
  EXPECT_DOUBLE_EQ(FOUR.inverseKneeReverse, ONE.inverseKneeReverse / 4.0);
  EXPECT_DOUBLE_EQ(FOUR.collectorSiemens, 4.0 * ONE.collectorSiemens);
  EXPECT_DOUBLE_EQ(FOUR.emitterSiemens, 4.0 * ONE.emitterSiemens);
  EXPECT_DOUBLE_EQ(FOUR.baseOhms, ONE.baseOhms / 4.0);
  EXPECT_DOUBLE_EQ(FOUR.leastBaseOhms, ONE.leastBaseOhms / 4.0);
  EXPECT_DOUBLE_EQ(FOUR.baseHalfAmps, 4.0 * ONE.baseHalfAmps);
  EXPECT_DOUBLE_EQ(FOUR.capacitanceBe, 4.0 * ONE.capacitanceBe);
  EXPECT_DOUBLE_EQ(FOUR.capacitanceBc, 4.0 * ONE.capacitanceBc);
  EXPECT_DOUBLE_EQ(FOUR.transitKneeAmps, 4.0 * ONE.transitKneeAmps);
  EXPECT_EQ(FOUR.betaForward, ONE.betaForward);
  EXPECT_EQ(FOUR.betaReverse, ONE.betaReverse);
  EXPECT_EQ(FOUR.inverseEarlyForward, ONE.inverseEarlyForward);
  EXPECT_EQ(FOUR.inverseEarlyReverse, ONE.inverseEarlyReverse);
  EXPECT_EQ(FOUR.be.potential, ONE.be.potential);
  EXPECT_EQ(FOUR.transitForward, ONE.transitForward);
  EXPECT_EQ(FOUR.transitPerVolt, ONE.transitPerVolt);
}

/** @test A grading coefficient, FC and NKF above their limits are the limits. */
TEST(BjtSpiceTest, GradingFcAndKneeExponentAboveTheirLimitsAreTheLimits) {
  BjtSpiceModel card = switching();
  card.mje = 1.2;
  card.mjc = 1.0;
  card.fc = 1.5;
  card.nkf = 1.6;
  const BjtSpiceDevice D = prepared(card);
  EXPECT_EQ(D.be.grading, 0.999);
  EXPECT_EQ(D.bc.grading, 0.999);
  EXPECT_DOUBLE_EQ(D.be.straightFrom, 0.9999 * D.be.potential);
  EXPECT_DOUBLE_EQ(D.bc.straightFrom, 0.9999 * D.bc.potential);
  EXPECT_EQ(D.kneeExponent, 1.0);

  card.mje = 0.999;
  card.mjc = 0.5;
  card.fc = 0.9999;
  card.nkf = 0.8;
  const BjtSpiceDevice AT = prepared(card);
  EXPECT_EQ(AT.be.grading, 0.999);
  EXPECT_EQ(AT.bc.grading, 0.5);
  EXPECT_DOUBLE_EQ(AT.be.straightFrom, 0.9999 * AT.be.potential);
  EXPECT_EQ(AT.kneeExponent, 0.8);
}

/** @test A leakage current above 1e-4 is a multiple of IS; at 1e-4 it is a current. */
TEST(BjtSpiceTest, LeakageCurrentAboveItsBoundIsAMultipleOfIs) {
  BjtSpiceModel card;
  card.is = 2.0e-15;
  card.ise = 3.0;
  card.isc = 1.0e-4;
  const BjtSpiceDevice D = prepared(card);
  EXPECT_DOUBLE_EQ(D.leakBe, 6.0e-15);
  EXPECT_DOUBLE_EQ(D.leakBc, 1.0e-4);
  card.ise = 1.0e-4;
  card.isc = 1.5e-4;
  const BjtSpiceDevice SWAPPED = prepared(card);
  EXPECT_DOUBLE_EQ(SWAPPED.leakBe, 1.0e-4);
  EXPECT_DOUBLE_EQ(SWAPPED.leakBc, 3.0e-19);
}

/** @test An Early voltage, a knee current or a VTF of zero, or none given, is none. */
TEST(BjtSpiceTest, ZeroOrAbsentEarlyKneeAndVtfAreNone) {
  BjtSpiceModel card;
  const BjtSpiceDevice ABSENT = prepared(card);
  card.vaf = 0.0;
  card.var = 0.0;
  card.ikf = 0.0;
  card.ikr = 0.0;
  card.vtf = 0.0;
  const BjtSpiceDevice ZERO = prepared(card);
  for (const BjtSpiceDevice* d : {&ABSENT, &ZERO}) {
    EXPECT_EQ(d->inverseEarlyForward, 0.0);
    EXPECT_EQ(d->inverseEarlyReverse, 0.0);
    EXPECT_EQ(d->inverseKneeForward, 0.0);
    EXPECT_EQ(d->inverseKneeReverse, 0.0);
    EXPECT_EQ(d->transitPerVolt, 0.0);
  }
}

/** @test Without RBM the least base resistance is RB; a resistance of zero is none. */
TEST(BjtSpiceTest, LeastBaseResistanceDefaultsToRb) {
  BjtSpiceModel card;
  card.rb = 40.0;
  const BjtSpiceDevice D = prepared(card, {.area = 2.0, .temp = NOMINAL});
  EXPECT_DOUBLE_EQ(D.baseOhms, 20.0);
  EXPECT_DOUBLE_EQ(D.leastBaseOhms, 20.0);
  EXPECT_EQ(D.collectorSiemens, 0.0);
  EXPECT_EQ(D.emitterSiemens, 0.0);
  card.rbm = 0.0;
  EXPECT_EQ(prepared(card).leastBaseOhms, 0.0);
}

/** @test Each value that cannot be a transistor's refuses the card and leaves the device. */
TEST(BjtSpiceTest, PrepareRefusesWhatCannotBeATransistor) {
  const double NAN_VALUE = std::numeric_limits<double>::quiet_NaN();
  const double INF = std::numeric_limits<double>::infinity();
  EXPECT_FALSE(refused(switching()));

  // Temperatures.
  for (const double KELVIN : {0.0, -1.0, NAN_VALUE, INF}) {
    EXPECT_TRUE(refused(switching(), {.area = 1.0, .temp = KELVIN})) << KELVIN;
    BjtSpiceModel card = switching();
    card.tnom = KELVIN;
    EXPECT_TRUE(refused(card)) << "TNOM " << KELVIN;
  }
  // The area.
  for (const double AREA : {0.0, -2.0, NAN_VALUE, INF}) {
    EXPECT_TRUE(refused(switching(), {.area = AREA, .temp = NOMINAL})) << AREA;
  }
  // What has to be above zero.
  for (double BjtSpiceModel::* const FIELD :
       {&BjtSpiceModel::is, &BjtSpiceModel::bf, &BjtSpiceModel::br, &BjtSpiceModel::nf,
        &BjtSpiceModel::nr, &BjtSpiceModel::ne, &BjtSpiceModel::nc, &BjtSpiceModel::vje,
        &BjtSpiceModel::vjc}) {
    for (const double VALUE : {0.0, -1.0, NAN_VALUE, INF}) {
      BjtSpiceModel card = switching();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
  }
  // What may be zero and not below it.
  for (double BjtSpiceModel::* const FIELD :
       {&BjtSpiceModel::ise, &BjtSpiceModel::isc, &BjtSpiceModel::rb, &BjtSpiceModel::re,
        &BjtSpiceModel::rc, &BjtSpiceModel::irb, &BjtSpiceModel::cje, &BjtSpiceModel::cjc,
        &BjtSpiceModel::tf, &BjtSpiceModel::tr, &BjtSpiceModel::xtf, &BjtSpiceModel::itf,
        &BjtSpiceModel::fc}) {
    for (const double VALUE : {-1.0e-30, NAN_VALUE, INF}) {
      BjtSpiceModel card = switching();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
    BjtSpiceModel card = switching();
    card.*FIELD = 0.0;
    card.rbm.reset();
    EXPECT_FALSE(refused(card));
  }
  // What may be absent or zero and not below it.
  for (std::optional<double> BjtSpiceModel::* const FIELD :
       {&BjtSpiceModel::vaf, &BjtSpiceModel::var, &BjtSpiceModel::ikf, &BjtSpiceModel::ikr,
        &BjtSpiceModel::rbm, &BjtSpiceModel::vtf}) {
    for (const double VALUE : {-1.0e-30, NAN_VALUE, INF}) {
      BjtSpiceModel card = switching();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
  }
  // The knee exponent, the least base resistance and the inner share.
  for (const double VALUE : {0.0, -0.5, NAN_VALUE, INF}) {
    BjtSpiceModel card = switching();
    card.nkf = VALUE;
    EXPECT_TRUE(refused(card)) << "NKF " << VALUE;
  }
  {
    BjtSpiceModel card = switching();
    card.rbm = 10.0;
    EXPECT_FALSE(refused(card));
    card.rbm = 10.0000001;
    EXPECT_TRUE(refused(card));
  }
  for (const double VALUE : {-1.0e-9, 1.0000001, NAN_VALUE}) {
    BjtSpiceModel card = switching();
    card.xcjc = VALUE;
    EXPECT_TRUE(refused(card)) << "XCJC " << VALUE;
  }
  for (const double VALUE : {0.0, 1.0}) {
    BjtSpiceModel card = switching();
    card.xcjc = VALUE;
    EXPECT_FALSE(refused(card)) << "XCJC " << VALUE;
  }
  // What only has to be a number.
  for (double BjtSpiceModel::* const FIELD :
       {&BjtSpiceModel::mje, &BjtSpiceModel::mjc, &BjtSpiceModel::xtb, &BjtSpiceModel::eg,
        &BjtSpiceModel::xti}) {
    for (const double VALUE : {NAN_VALUE, INF, -INF}) {
      BjtSpiceModel card = switching();
      card.*FIELD = VALUE;
      EXPECT_TRUE(refused(card)) << VALUE;
    }
    BjtSpiceModel card = switching();
    card.*FIELD = -0.25;
    EXPECT_FALSE(refused(card));
  }
}

/** @test A junction potential that the temperature laws leave at or below zero is refused. */
TEST(BjtSpiceTest, JunctionPotentialBroughtBelowZeroIsRefused) {
  BjtSpiceModel card = switching();
  card.vje = 0.05;
  EXPECT_FALSE(refused(card));
  EXPECT_TRUE(refused(card, {.area = 1.0, .temp = 500.0}));
  card.vje = 0.71;
  card.vjc = 0.05;
  EXPECT_TRUE(refused(card, {.area = 1.0, .temp = 500.0}));
}

/**
 * @test A card potential below zero is refused where the temperature laws would bring it
 *       above zero. A device's potential is its card's times T / TNOM plus a lift that
 *       does not depend on the card's: in a cold device the lift is more than a card
 *       potential of -0.3 V takes away.
 */
TEST(BjtSpiceTest, CardPotentialBelowZeroIsRefusedAtAnyTemperature) {
  const BjtSpiceInstance COLD{.area = 1.0, .temp = 200.0};
  const double SCALED = 0.3 * 200.0 / NOMINAL;
  BjtSpiceModel card = switching();
  card.vje = 0.3;
  EXPECT_GT(prepared(card, COLD).be.potential - SCALED, SCALED + 0.1);
  card.vje = -0.3;
  EXPECT_TRUE(refused(card, COLD));
  card.vje = 0.71;
  card.vjc = 0.3;
  EXPECT_GT(prepared(card, COLD).bc.potential - SCALED, SCALED + 0.1);
  card.vjc = -0.3;
  EXPECT_TRUE(refused(card, COLD));
}

/** @test A device quantity that leaves the range of a double refuses the card. */
TEST(BjtSpiceTest, QuantityThatIsNotFiniteIsRefused) {
  BjtSpiceModel card = switching();
  card.eg = 1.0e6;
  EXPECT_TRUE(refused(card, {.area = 1.0, .temp = 301.0}));
  card = switching();
  card.xtb = 1.0e6;
  EXPECT_TRUE(refused(card, {.area = 1.0, .temp = 301.0}));
  card = switching();
  card.rc = 1.0e-300;
  EXPECT_TRUE(refused(card, {.area = 1.0e10, .temp = NOMINAL}));
}

/**
 * @test A temperature so far below the nominal one that the saturation current leaves the
 *       range of a double refuses the card; at 20 K, where it is a number above zero, the
 *       card is taken.
 */
TEST(BjtSpiceTest, SaturationCurrentBroughtToZeroIsRefused) {
  const BjtSpiceModel CARD = switching();
  EXPECT_GT(prepared(CARD, {.area = 1.0, .temp = 20.0}).saturation, 0.0);
  EXPECT_TRUE(refused(CARD, {.area = 1.0, .temp = 16.0}));
}

/**
 * @test Knee currents within four times the saturation current are refused: with
 *       4 IS (1 / IKF + 1 / IKR) above one the base charge has no root, below one it has.
 */
TEST(BjtSpiceTest, KneeCurrentsNearTheSaturationCurrentAreRefused) {
  BjtSpiceModel card;
  card.is = 1.0e-16;
  card.ikf = 3.9e-16;
  EXPECT_TRUE(refused(card));
  card.ikf = 4.1e-16;
  EXPECT_FALSE(refused(card));
  card.ikr = 1.0e-13;
  EXPECT_FALSE(refused(card));
  card.ikr = 1.0e-14;
  EXPECT_TRUE(refused(card));
  card.ikf.reset();
  card.ikr = 3.9e-16;
  EXPECT_TRUE(refused(card));
  // The saturation current is the one at temperature and area cancels.
  card.ikr = 1.0e-13;
  EXPECT_FALSE(refused(card, {.area = 50.0, .temp = NOMINAL}));
  EXPECT_TRUE(refused(card, {.area = 1.0, .temp = 400.0}));
}

/* ----------------------------- Currents ----------------------------- */

/**
 * @test The ideal transistor forward active: the collector carries the emitter
 *       junction's current less the collector junction's own and its share over BR,
 *       the base the two shares over the gains.
 */
TEST(BjtSpiceTest, IdealTransistorCurrents) {
  const BjtSpiceDevice D = prepared({});
  const double VT = thermal(NOMINAL);
  for (const auto& [VBE, VBC] : regions()) {
    const double IBE = junctionCurrent(VBE, 1e-16, VT);
    const double IBC = junctionCurrent(VBC, 1e-16, VT);
    const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D, NO_GMIN);
    const double SCALE = std::abs(IBE) + std::abs(IBC);
    EXPECT_NEAR(AT.collectorCurrent, IBE - IBC - IBC / 1.0, 1e-12 * SCALE);
    EXPECT_NEAR(AT.baseCurrent, IBE / 100.0 + IBC / 1.0, 1e-12 * SCALE);
    EXPECT_NEAR(AT.forwardCurrent, IBE, 1e-12 * std::abs(IBE));
    EXPECT_NEAR(AT.reverseCurrent, IBC, 1e-12 * std::abs(IBC));
    EXPECT_EQ(AT.baseCharge, 1.0);
    EXPECT_EQ(AT.baseChargeByVbe, 0.0);
    EXPECT_EQ(AT.baseChargeByVbc, 0.0);
    EXPECT_EQ(AT.baseSiemens, 0.0);
  }
  // Forward active the gain is BF.
  const BjtSpicePoint ACTIVE = BjtSpice::evaluate(0.65, -5.0, D, NO_GMIN);
  EXPECT_NEAR(ACTIVE.collectorCurrent / ACTIVE.baseCurrent, 100.0, 1e-6);
  EXPECT_GT(ACTIVE.collectorCurrent, 5.0e-6);
}

/** @test Each junction's reverse branch meets its exponential at -3 N vt and tends to -IS. */
TEST(BjtSpiceTest, ReverseBranchMeetsTheExponentialAndTendsToTheSaturationCurrent) {
  BjtSpiceModel card;
  card.nf = 1.3;
  card.nr = 0.9;
  const BjtSpiceDevice D = prepared(card);
  const double MEET_BE = -3.0 * D.vtForward;
  const double MEET_BC = -3.0 * D.vtReverse;
  const BjtSpicePoint ABOVE = BjtSpice::evaluate(MEET_BE, MEET_BC, D, NO_GMIN);
  const BjtSpicePoint BELOW =
      BjtSpice::evaluate(MEET_BE * (1.0 + 1e-12), MEET_BC * (1.0 + 1e-12), D, NO_GMIN);
  const double AT_MEETING = 1e-16 * (std::exp(-3.0) - 1.0);
  EXPECT_NEAR(ABOVE.forwardCurrent, AT_MEETING, 1e-28);
  EXPECT_NEAR(BELOW.forwardCurrent, AT_MEETING, 1e-26);
  EXPECT_NEAR(ABOVE.reverseCurrent, AT_MEETING, 1e-28);
  EXPECT_NEAR(BELOW.reverseCurrent, AT_MEETING, 1e-26);
  // The slope of the cubic there is IS 3 arg / v with arg = -e^-3.
  EXPECT_NEAR(BELOW.forwardConductance, 1e-16 * 3.0 * -std::exp(-3.0) / MEET_BE, 1e-24);
  EXPECT_NEAR(BELOW.reverseConductance, 1e-16 * 3.0 * -std::exp(-3.0) / MEET_BC, 1e-24);

  const BjtSpicePoint FAR = BjtSpice::evaluate(-40.0, -60.0, D, NO_GMIN);
  EXPECT_NEAR(FAR.forwardCurrent, -1e-16, 1e-24);
  EXPECT_NEAR(FAR.reverseCurrent, -1e-16, 1e-24);
  // From above: the magnitude stays below the saturation current.
  EXPECT_GT(FAR.forwardCurrent, -1e-16);

  // Between the meeting and the far end the branch is the cubic, which the exponential
  // has left: at -4 N vt, -IS (1 - (3 / (4 e))^3) against the exponential's
  // IS (e^-4 - 1).
  const BjtSpicePoint PAST = BjtSpice::evaluate(-4.0 * D.vtForward, -4.0 * D.vtReverse, D, NO_GMIN);
  const double CUBIC = -1e-16 * (1.0 - std::pow(3.0 / (4.0 * std::numbers::e), 3.0));
  EXPECT_NEAR(PAST.forwardCurrent, CUBIC, 1e-28);
  EXPECT_NEAR(PAST.reverseCurrent, CUBIC, 1e-28);
  EXPECT_GT(std::abs(CUBIC - 1e-16 * (std::exp(-4.0) - 1.0)), 1e-19);
}

/** @test The leakage currents add to the base current and come out of the collector's. */
TEST(BjtSpiceTest, LeakageCurrentsAreTheBasesAndTheCollectorJunctionsOwn) {
  BjtSpiceModel card;
  card.ise = 2.0e-13;
  card.ne = 1.6;
  card.isc = 5.0e-12;
  card.nc = 2.2;
  const BjtSpiceDevice LEAKY = prepared(card);
  const BjtSpiceDevice IDEAL = prepared({});
  const double VT = thermal(NOMINAL);
  for (const auto& [VBE, VBC] : regions()) {
    const BjtSpicePoint A = BjtSpice::evaluate(VBE, VBC, LEAKY, NO_GMIN);
    const BjtSpicePoint B = BjtSpice::evaluate(VBE, VBC, IDEAL, NO_GMIN);
    const double LEAK_BE = junctionCurrent(VBE, 2.0e-13, 1.6 * VT);
    const double LEAK_BC = junctionCurrent(VBC, 5.0e-12, 2.2 * VT);
    const double SCALE = std::abs(A.baseCurrent) + std::abs(A.collectorCurrent);
    EXPECT_NEAR(A.baseCurrent - B.baseCurrent, LEAK_BE + LEAK_BC, 1e-12 * SCALE);
    EXPECT_NEAR(A.collectorCurrent - B.collectorCurrent, -LEAK_BC, 1e-12 * SCALE);
  }
}

/** @test gmin across each junction: gmin vbe + gmin vbc into the base, gmin vbc out of the
 * collector. */
TEST(BjtSpiceTest, GminIsAcrossEachJunction) {
  const BjtSpiceDevice D = prepared(switching());
  constexpr double GMIN = 1.0e-9;
  for (const auto& [VBE, VBC] : regions()) {
    const BjtSpicePoint WITH = BjtSpice::evaluate(VBE, VBC, D, GMIN);
    const BjtSpicePoint WITHOUT = BjtSpice::evaluate(VBE, VBC, D, NO_GMIN);
    const double SCALE = std::abs(WITH.baseCurrent) + std::abs(WITH.collectorCurrent) + 1e-9;
    EXPECT_NEAR(WITH.baseCurrent - WITHOUT.baseCurrent, GMIN * (VBE + VBC), 1e-12 * SCALE);
    EXPECT_NEAR(WITH.collectorCurrent - WITHOUT.collectorCurrent, -GMIN * VBC, 1e-12 * SCALE);
    EXPECT_NEAR(WITH.gpi - WITHOUT.gpi, GMIN, 1e-12 * WITH.gpi);
    EXPECT_NEAR(WITH.gmu - WITHOUT.gmu, GMIN, 1e-12 * WITH.gmu);
  }
  // The default is SPICE's 1e-12 S.
  const BjtSpicePoint DEFAULT = BjtSpice::evaluate(0.0, -10.0, D);
  const BjtSpicePoint NONE = BjtSpice::evaluate(0.0, -10.0, D, NO_GMIN);
  EXPECT_NEAR(DEFAULT.collectorCurrent - NONE.collectorCurrent, 1.0e-11, 1e-20);
}

/** @test The Early voltages alone: qb = 1 / (1 - vbc / VAF - vbe / VAR) divides the transport
 * current. */
TEST(BjtSpiceTest, EarlyVoltagesSetTheBaseCharge) {
  BjtSpiceModel card;
  card.vaf = 50.0;
  card.var = 8.0;
  const BjtSpiceDevice D = prepared(card);
  const double VT = thermal(NOMINAL);
  for (const auto& [VBE, VBC] : regions()) {
    const double QB = 1.0 / (1.0 - VBC / 50.0 - VBE / 8.0);
    const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D, NO_GMIN);
    EXPECT_NEAR(AT.baseCharge, QB, 1e-14);
    EXPECT_NEAR(AT.baseChargeByVbe, QB * QB / 8.0, 1e-14);
    EXPECT_NEAR(AT.baseChargeByVbc, QB * QB / 50.0, 1e-14);
    const double IBE = junctionCurrent(VBE, 1e-16, VT);
    const double IBC = junctionCurrent(VBC, 1e-16, VT);
    EXPECT_NEAR(AT.collectorCurrent, (IBE - IBC) / QB - IBC,
                1e-12 * (std::abs(IBE) + std::abs(IBC)));
  }
  // A collector 10 V further from the base carries 10 / 50 of the rest current more.
  const double NEAR_COLLECTOR = BjtSpice::evaluate(0.65, 0.0, D, NO_GMIN).collectorCurrent;
  const double FAR_COLLECTOR = BjtSpice::evaluate(0.65, -10.0, D, NO_GMIN).collectorCurrent;
  EXPECT_NEAR(FAR_COLLECTOR - NEAR_COLLECTOR, junctionCurrent(0.65, 1e-16, VT) * 10.0 / 50.0,
              1e-9 * FAR_COLLECTOR);
}

/**
 * @test The knee currents: qb = q1 (1 + (1 + 4 q2)^NKF) / 2 with q2 the two ideal currents
 *       over their knee currents, a square root without NKF and with an NKF of a half.
 */
TEST(BjtSpiceTest, KneeCurrentsRaiseTheBaseCharge) {
  BjtSpiceModel card;
  card.is = 1.0e-14;
  card.vaf = 60.0;
  card.ikf = 2.0e-3;
  card.ikr = 5.0e-4;
  const BjtSpiceDevice ROOT = prepared(card);
  card.nkf = 0.5;
  const BjtSpiceDevice HALF = prepared(card);
  card.nkf = 0.8;
  const BjtSpiceDevice POWER = prepared(card);
  for (const auto& [VBE, VBC] : regions()) {
    const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, ROOT, NO_GMIN);
    const double Q1 = 1.0 / (1.0 - VBC / 60.0);
    const double Q2 = AT.forwardCurrent / 2.0e-3 + AT.reverseCurrent / 5.0e-4;
    EXPECT_NEAR(AT.baseCharge, Q1 * (1.0 + std::sqrt(1.0 + 4.0 * Q2)) / 2.0, 1e-14 * AT.baseCharge);
    const BjtSpicePoint SAME = BjtSpice::evaluate(VBE, VBC, HALF, NO_GMIN);
    EXPECT_EQ(SAME.baseCharge, AT.baseCharge);
    EXPECT_EQ(SAME.baseChargeByVbe, AT.baseChargeByVbe);
    const BjtSpicePoint OTHER = BjtSpice::evaluate(VBE, VBC, POWER, NO_GMIN);
    EXPECT_NEAR(OTHER.baseCharge, Q1 * (1.0 + std::pow(1.0 + 4.0 * Q2, 0.8)) / 2.0,
                1e-14 * OTHER.baseCharge);
  }
  // Far above the forward knee the collector current is near the root of IKF times the
  // ideal current.
  const BjtSpicePoint HIGH = BjtSpice::evaluate(0.85, 0.0, ROOT, NO_GMIN);
  EXPECT_GT(HIGH.forwardCurrent, 100.0 * 2.0e-3);
  EXPECT_NEAR(HIGH.collectorCurrent, std::sqrt(2.0e-3 * HIGH.forwardCurrent),
              0.05 * HIGH.collectorCurrent);
}

/** @test A card with one knee current has that knee and not the other. */
TEST(BjtSpiceTest, OneKneeCurrentAloneIsThatKnee) {
  BjtSpiceModel card;
  card.is = 1.0e-14;
  card.ikf = 2.0e-3;
  const BjtSpiceDevice FORWARD = prepared(card);
  card.ikf.reset();
  card.ikr = 5.0e-4;
  const BjtSpiceDevice REVERSE = prepared(card);
  for (const auto& [VBE, VBC] : regions()) {
    const BjtSpicePoint F = BjtSpice::evaluate(VBE, VBC, FORWARD, NO_GMIN);
    EXPECT_NEAR(F.baseCharge, (1.0 + std::sqrt(1.0 + 4.0 * F.forwardCurrent / 2.0e-3)) / 2.0,
                1e-14 * F.baseCharge);
    const BjtSpicePoint R = BjtSpice::evaluate(VBE, VBC, REVERSE, NO_GMIN);
    EXPECT_NEAR(R.baseCharge, (1.0 + std::sqrt(1.0 + 4.0 * R.reverseCurrent / 5.0e-4)) / 2.0,
                1e-14 * R.baseCharge);
  }
  // Each knee shows where its junction is hard on.
  EXPECT_GT(BjtSpice::evaluate(0.85, 0.0, FORWARD, NO_GMIN).baseCharge, 5.0);
  EXPECT_GT(BjtSpice::evaluate(0.0, 0.85, REVERSE, NO_GMIN).baseCharge, 5.0);
}

/**
 * @test Each conductance is the slope it is named for: gm + go of the collector current
 *       by vbe, -(go + gmu) of it by vbc, gpi and gmu of the base current, and the base
 *       charge's two slopes, in every region and with every part of the model present.
 */
TEST(BjtSpiceTest, ConductancesAreTheSlopesOfTheCurrents) {
  BjtSpiceModel card = switching();
  for (const bool WITH_EXPONENT : {false, true}) {
    if (WITH_EXPONENT) {
      card.nkf = 0.7;
    }
    const BjtSpiceDevice D = prepared(card);
    constexpr double H = 1.0e-6;
    for (const auto& [VBE, VBC] : regions()) {
      SCOPED_TRACE(testing::Message() << "vbe " << VBE << ", vbc " << VBC);
      const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D);
      const BjtSpicePoint E_UP = BjtSpice::evaluate(VBE + H, VBC, D);
      const BjtSpicePoint E_DOWN = BjtSpice::evaluate(VBE - H, VBC, D);
      const BjtSpicePoint C_UP = BjtSpice::evaluate(VBE, VBC + H, D);
      const BjtSpicePoint C_DOWN = BjtSpice::evaluate(VBE, VBC - H, D);
      const auto SLOPE = [](double up, double down) { return (up - down) / (2.0 * H); };
      const auto HOLDS = [](double slope, double expected, double scale) {
        return std::abs(slope - expected) <= 1e-6 * scale + 1e-13;
      };
      const double G = std::abs(AT.gm) + std::abs(AT.go) + std::abs(AT.gmu) + std::abs(AT.gpi);
      EXPECT_TRUE(HOLDS(SLOPE(E_UP.collectorCurrent, E_DOWN.collectorCurrent), AT.gm + AT.go, G));
      EXPECT_TRUE(
          HOLDS(SLOPE(C_UP.collectorCurrent, C_DOWN.collectorCurrent), -(AT.go + AT.gmu), G));
      EXPECT_TRUE(HOLDS(SLOPE(E_UP.baseCurrent, E_DOWN.baseCurrent), AT.gpi, G));
      EXPECT_TRUE(HOLDS(SLOPE(C_UP.baseCurrent, C_DOWN.baseCurrent), AT.gmu, G));
      EXPECT_TRUE(HOLDS(SLOPE(E_UP.forwardCurrent, E_DOWN.forwardCurrent), AT.forwardConductance,
                        std::abs(AT.forwardConductance)));
      EXPECT_TRUE(HOLDS(SLOPE(C_UP.reverseCurrent, C_DOWN.reverseCurrent), AT.reverseConductance,
                        std::abs(AT.reverseConductance)));
      EXPECT_TRUE(HOLDS(SLOPE(E_UP.baseCharge, E_DOWN.baseCharge), AT.baseChargeByVbe,
                        std::abs(AT.baseChargeByVbe)));
      EXPECT_TRUE(HOLDS(SLOPE(C_UP.baseCharge, C_DOWN.baseCharge), AT.baseChargeByVbc,
                        std::abs(AT.baseChargeByVbc)));
    }
  }
}

/**
 * @test The base resistance falls from RB toward RBM as the base charge grows:
 *       RBM + (RB - RBM) / qb.
 */
TEST(BjtSpiceTest, BaseResistanceFollowsTheBaseCharge) {
  const BjtSpiceDevice D = prepared(switching());
  for (const auto& [VBE, VBC] : regions()) {
    const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D);
    EXPECT_NEAR(1.0 / AT.baseSiemens, 2.5 + 7.5 / AT.baseCharge, 1e-12);
  }
  const BjtSpicePoint REST = BjtSpice::evaluate(0.0, 0.0, D);
  EXPECT_NEAR(1.0 / REST.baseSiemens, 10.0, 1e-9);
  const BjtSpicePoint HARD = BjtSpice::evaluate(1.0, 0.0, D);
  EXPECT_GT(HARD.baseCharge, 20.0);
  EXPECT_LT(1.0 / HARD.baseSiemens, 2.9);
}

/**
 * @test With IRB the base resistance follows the base current:
 *       RBM + 3 (RB - RBM) (tan z - z) / (z tan^2 z), z from the current over IRB; RB at
 *       no current, a base current of IRB halfway, and RBM far above.
 */
TEST(BjtSpiceTest, BaseResistanceFollowsTheBaseCurrentWithIrb) {
  BjtSpiceModel card = switching();
  card.irb = 2.0e-5;
  const BjtSpiceDevice D = prepared(card);
  for (const auto& [VBE, VBC] : regions()) {
    const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D);
    const double RATIO = std::max(AT.baseCurrent / 2.0e-5, 1e-9);
    const double Z = (-1.0 + std::sqrt(1.0 + 14.59025 * RATIO)) / 2.4317 / std::sqrt(RATIO);
    const double EXPECTED = 2.5 + 3.0 * 7.5 * (std::tan(Z) - Z) / (Z * std::tan(Z) * std::tan(Z));
    EXPECT_NEAR(1.0 / AT.baseSiemens, EXPECTED, 1e-10 * EXPECTED);
  }
  // No current, and a current out of the base: RB.
  EXPECT_NEAR(1.0 / BjtSpice::evaluate(0.0, 0.0, D).baseSiemens, 10.0, 1e-3);
  EXPECT_NEAR(1.0 / BjtSpice::evaluate(-1.0, -6.0, D).baseSiemens, 10.0, 1e-3);
  // A base current of IRB: halfway between RB and RBM, within a few percent.
  double vbe = 0.6;
  for (int pass = 0; pass < 60; ++pass) {
    const BjtSpicePoint AT = BjtSpice::evaluate(vbe, -2.0, D);
    vbe -= (AT.baseCurrent - 2.0e-5) / AT.gpi;
  }
  const BjtSpicePoint HALFWAY = BjtSpice::evaluate(vbe, -2.0, D);
  ASSERT_NEAR(HALFWAY.baseCurrent, 2.0e-5, 1e-14);
  EXPECT_NEAR(1.0 / HALFWAY.baseSiemens, 6.25, 0.05 * 6.25);
  // Far above: toward RBM.
  const BjtSpicePoint HARD = BjtSpice::evaluate(0.9, 0.0, D);
  EXPECT_GT(HARD.baseCurrent, 1.0e3 * 2.0e-5);
  EXPECT_LT(1.0 / HARD.baseSiemens, 2.8);
  EXPECT_GT(1.0 / HARD.baseSiemens, 2.5);
}

/** @test Above an exponent of 80 a junction's current follows its tangent and stays finite. */
TEST(BjtSpiceTest, ExponentialAboveEightyFollowsItsTangent) {
  const BjtSpiceDevice D = prepared({});
  const double VT = thermal(NOMINAL);
  const double AT_EIGHTY = 80.0 * VT;
  const BjtSpicePoint EDGE = BjtSpice::evaluate(AT_EIGHTY, 0.0, D, NO_GMIN);
  const BjtSpicePoint BEYOND = BjtSpice::evaluate(AT_EIGHTY + 10.0 * VT, 0.0, D, NO_GMIN);
  EXPECT_NEAR(BEYOND.forwardCurrent, 1e-16 * (std::exp(80.0) * 11.0 - 1.0),
              1e-9 * BEYOND.forwardCurrent);
  EXPECT_NEAR(BEYOND.forwardConductance, EDGE.forwardConductance, 1e-12 * EDGE.forwardConductance);
  const BjtSpicePoint FAR = BjtSpice::evaluate(100.0, 90.0, prepared(switching()));
  for (const double VALUE : {FAR.collectorCurrent, FAR.baseCurrent, FAR.gm, FAR.go, FAR.gpi,
                             FAR.gmu, FAR.baseSiemens, FAR.baseCharge}) {
    EXPECT_TRUE(std::isfinite(VALUE));
  }
}

/* ----------------------------- Charge ----------------------------- */

/**
 * @test Without transit times the charges are the depletion charges: the emitter
 *       junction's whole, the collector junction's split by XCJC between the inner base
 *       (at vbc) and the base terminal (at vbx).
 */
TEST(BjtSpiceTest, DepletionChargesAndTheirSplit) {
  BjtSpiceModel card = switching();
  card.tf = 0.0;
  card.tr = 0.0;
  const BjtSpiceDevice D = prepared(card);
  const auto DEPLETION = [](double v, double cj, double vj, double m) {
    return vj * cj * (1.0 - std::pow(1.0 - v / vj, 1.0 - m)) / (1.0 - m);
  };
  const auto CAPACITANCE = [](double v, double cj, double vj, double m) {
    return cj * std::pow(1.0 - v / vj, -m);
  };
  for (const auto& [VBE, VBC] :
       std::vector<std::pair<double, double>>{{0.3, -4.0}, {-2.0, 0.3}, {0.1, 0.2}, {-6.0, -9.0}}) {
    const double VBX = VBC - 0.07;
    const BjtSpiceCharge Q = chargeAt(VBE, VBC, VBX, D);
    EXPECT_NEAR(Q.be, DEPLETION(VBE, 2.2e-11, D.be.potential, 0.38), 1e-12 * std::abs(Q.be));
    EXPECT_NEAR(Q.beFarads, CAPACITANCE(VBE, 2.2e-11, D.be.potential, 0.38), 1e-12 * Q.beFarads);
    EXPECT_EQ(Q.beByVbcFarads, 0.0);
    EXPECT_NEAR(Q.bc, DEPLETION(VBC, 0.6 * 7.3e-12, D.bc.potential, 0.34), 1e-12 * std::abs(Q.bc));
    EXPECT_NEAR(Q.bcFarads, CAPACITANCE(VBC, 0.6 * 7.3e-12, D.bc.potential, 0.34),
                1e-12 * Q.bcFarads);
    EXPECT_NEAR(Q.bx, DEPLETION(VBX, 0.4 * 7.3e-12, D.bc.potential, 0.34), 1e-12 * std::abs(Q.bx));
    EXPECT_NEAR(Q.bxFarads, CAPACITANCE(VBX, 0.4 * 7.3e-12, D.bc.potential, 0.34),
                1e-12 * Q.bxFarads);
  }
  // With the whole junction on the inner base the base terminal's share is nothing.
  card.xcjc = 1.0;
  const BjtSpiceCharge WHOLE = chargeAt(0.3, -4.0, -4.1, prepared(card));
  EXPECT_EQ(WHOLE.bx, 0.0);
  EXPECT_EQ(WHOLE.bxFarads, 0.0);
  card.xcjc = 0.0;
  const BjtSpiceCharge NONE = chargeAt(0.3, -4.0, -4.1, prepared(card));
  EXPECT_EQ(NONE.bc, 0.0);
  EXPECT_LT(NONE.bx, 0.0);
}

/**
 * @test The diffusion charges: TR times the collector junction's ideal current; TF times
 *       the emitter junction's, over the base charge while that junction is forward and
 *       as it is while it is not.
 */
TEST(BjtSpiceTest, TransitTimesAddTheDiffusionCharges) {
  BjtSpiceModel card = switching();
  card.xtf = 0.0;
  const BjtSpiceDevice WITH = prepared(card);
  card.tf = 0.0;
  card.tr = 0.0;
  const BjtSpiceDevice WITHOUT = prepared(card);
  for (const auto& [VBE, VBC] : regions()) {
    SCOPED_TRACE(testing::Message() << "vbe " << VBE << ", vbc " << VBC);
    const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, WITH, NO_GMIN);
    const BjtSpiceCharge A = chargeAt(VBE, VBC, VBC, WITH);
    const BjtSpiceCharge B = chargeAt(VBE, VBC, VBC, WITHOUT);
    const double FORWARD = VBE > 0.0 ? AT.forwardCurrent / AT.baseCharge : AT.forwardCurrent;
    EXPECT_NEAR(A.be - B.be, 4.1e-10 * FORWARD, 1e-9 * std::abs(A.be) + 1e-30);
    EXPECT_NEAR(A.bc - B.bc, 4.6e-8 * AT.reverseCurrent, 1e-9 * std::abs(A.bc) + 1e-30);
    EXPECT_NEAR(A.bcFarads - B.bcFarads, 4.6e-8 * AT.reverseConductance, 1e-9 * A.bcFarads + 1e-30);
    EXPECT_EQ(A.bx, B.bx);
  }
}

/**
 * @test The transit time's rise: the forward diffusion charge is multiplied by
 *       1 + XTF exp(vbc / (1.44 VTF)) (ibe / (ibe + ITF))^2, each factor present only
 *       when the card gives its parameter.
 */
TEST(BjtSpiceTest, TransitTimeRisesWithCurrentAndCollectorVoltage) {
  BjtSpiceModel card = switching();
  card.cje = 0.0;
  for (const int FORM : {0, 1, 2, 3}) {
    card.vtf = (FORM & 1) != 0 ? std::optional<double>(1.7) : std::nullopt;
    card.itf = (FORM & 2) != 0 ? 0.6 : 0.0;
    const BjtSpiceDevice D = prepared(card);
    for (const auto& [VBE, VBC] :
         std::vector<std::pair<double, double>>{{0.7, -3.0}, {0.82, 0.4}, {0.9, -0.5}}) {
      SCOPED_TRACE(testing::Message() << "form " << FORM << ", vbe " << VBE << ", vbc " << VBC);
      const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D, NO_GMIN);
      double rise = 3.0;
      if ((FORM & 1) != 0) {
        rise *= std::exp(VBC / (1.44 * 1.7));
      }
      if ((FORM & 2) != 0) {
        rise *= std::pow(AT.forwardCurrent / (AT.forwardCurrent + 0.6), 2.0);
      }
      const BjtSpiceCharge Q = chargeAt(VBE, VBC, VBC, D);
      EXPECT_NEAR(Q.be, 4.1e-10 * AT.forwardCurrent * (1.0 + rise) / AT.baseCharge, 1e-12 * Q.be);
    }
  }
  // Without XTF there is no rise whatever the two scales.
  card.xtf = 0.0;
  card.vtf = 1.7;
  card.itf = 0.6;
  const BjtSpiceDevice FLAT = prepared(card);
  const BjtSpicePoint AT = BjtSpice::evaluate(0.82, 0.4, FLAT, NO_GMIN);
  EXPECT_NEAR(chargeAt(0.82, 0.4, 0.4, FLAT).be, 4.1e-10 * AT.forwardCurrent / AT.baseCharge,
              1e-24);
}

/**
 * @test Each capacitance is the slope of its charge: the emitter junction's by vbe and by
 *       vbc, the inner collector share's by vbc, the outer share's by vbx, below and
 *       above where each depletion capacitance turns straight.
 */
TEST(BjtSpiceTest, CapacitancesAreTheSlopesOfTheCharges) {
  for (const int FORM : {0, 1, 2}) {
    BjtSpiceModel card = switching();
    if (FORM == 1) {
      card.itf = 0.0;
      card.nkf = 0.7;
    } else if (FORM == 2) {
      card.vtf.reset();
    }
    const BjtSpiceDevice D = prepared(card);
    constexpr double H = 1.0e-6;
    for (const auto& [VBE, VBC] : std::vector<std::pair<double, double>>{
             {0.62, -4.0}, {0.3, 0.2}, {0.74, 0.55}, {0.68, 0.61}, {-0.4, 0.66}, {-1.0, -6.0}}) {
      SCOPED_TRACE(testing::Message() << "form " << FORM << ", vbe " << VBE << ", vbc " << VBC);
      const double VBX = VBC + 0.03;
      const BjtSpiceCharge AT = chargeAt(VBE, VBC, VBX, D);
      // A difference of two charges is good to the charge's rounding over the step.
      const double ROUNDING = 1e-9 * (AT.beFarads + AT.bcFarads + AT.bxFarads);
      const auto HOLDS = [ROUNDING](double up, double down, double expected) {
        return std::abs((up - down) / (2.0 * H) - expected) <= 2e-6 * std::abs(expected) + ROUNDING;
      };
      EXPECT_TRUE(
          HOLDS(chargeAt(VBE + H, VBC, VBX, D).be, chargeAt(VBE - H, VBC, VBX, D).be, AT.beFarads));
      EXPECT_TRUE(HOLDS(chargeAt(VBE, VBC + H, VBX, D).be, chargeAt(VBE, VBC - H, VBX, D).be,
                        AT.beByVbcFarads));
      EXPECT_TRUE(
          HOLDS(chargeAt(VBE, VBC + H, VBX, D).bc, chargeAt(VBE, VBC - H, VBX, D).bc, AT.bcFarads));
      EXPECT_TRUE(
          HOLDS(chargeAt(VBE, VBC, VBX + H, D).bx, chargeAt(VBE, VBC, VBX - H, D).bx, AT.bxFarads));
    }
    // The emitter junction's charge does depend on the collector voltage where it is forward.
    EXPECT_NE(chargeAt(0.74, 0.55, 0.55, D).beByVbcFarads, 0.0);
    EXPECT_EQ(chargeAt(-0.4, 0.66, 0.66, D).beByVbcFarads, 0.0);
  }
}

/* ----------------------------- Step Limiting ----------------------------- */

/** @test A step that is not limited returns both proposals bit for bit. */
TEST(BjtSpiceTest, UnlimitedStepIsTheProposal) {
  const BjtSpiceDevice D = prepared(switching());
  const BjtSpiceVoltages V = BjtSpice::limit(0.6500000001, -3.2, 0.64, -3.0, D);
  EXPECT_EQ(V.vbe, 0.6500000001);
  EXPECT_EQ(V.vbc, -3.2);
  EXPECT_FALSE(V.limited);
}

/**
 * @test Each junction is limited on its own, with the thermal voltage and the one
 *       critical voltage: a step of 4 V up from 0.6 V becomes vt (2 + ln(4 / vt - 2)).
 */
TEST(BjtSpiceTest, EachJunctionIsLimitedOnItsOwn) {
  const BjtSpiceDevice D = prepared(switching());
  const double VT = thermal(NOMINAL);
  ASSERT_GT(D.vCritical, 0.6);
  ASSERT_LT(D.vCritical, 1.0);
  const double UP = 0.6 + VT * (2.0 + std::log(4.0 / VT - 2.0));

  const BjtSpiceVoltages EMITTER = BjtSpice::limit(4.6, -3.0, 0.6, -3.1, D);
  EXPECT_DOUBLE_EQ(EMITTER.vbe, UP);
  EXPECT_EQ(EMITTER.vbc, -3.0);
  EXPECT_TRUE(EMITTER.limited);

  const BjtSpiceVoltages COLLECTOR = BjtSpice::limit(0.61, 4.6, 0.6, 0.6, D);
  EXPECT_EQ(COLLECTOR.vbe, 0.61);
  EXPECT_DOUBLE_EQ(COLLECTOR.vbc, UP);
  EXPECT_TRUE(COLLECTOR.limited);

  const BjtSpiceVoltages BOTH = BjtSpice::limit(4.6, 4.6, 0.6, 0.6, D);
  EXPECT_DOUBLE_EQ(BOTH.vbe, UP);
  EXPECT_DOUBLE_EQ(BOTH.vbc, UP);
  EXPECT_TRUE(BOTH.limited);
}

/** @test A step far into reverse is limited too: to twice the previous voltage less a volt. */
TEST(BjtSpiceTest, StepIntoReverseIsLimited) {
  const BjtSpiceDevice D = prepared(switching());
  const BjtSpiceVoltages V = BjtSpice::limit(-30.0, -40.0, -2.0, 0.5, D);
  EXPECT_EQ(V.vbe, -5.0);
  EXPECT_EQ(V.vbc, -1.5);
  EXPECT_TRUE(V.limited);
}

/* ----------------------------- Stamp ----------------------------- */

/**
 * @test The stamp of a device without resistances, its three nets held where it was
 *       linearized, takes the collector and base currents at their terminals and gives
 *       their sum at the emitter; a PNP's are reversed.
 */
TEST(BjtSpiceTest, StampWithoutResistancesCarriesTheTwoCurrents) {
  BjtSpiceModel card = switching();
  card.rb = 0.0;
  card.rbm.reset();
  card.re = 0.0;
  card.rc = 0.0;
  for (const bool PNP : {false, true}) {
    card.pnp = PNP;
    const BjtSpiceDevice D = prepared(card);
    for (const auto& [VBE, VBC] : regions()) {
      SCOPED_TRACE(testing::Message() << "pnp " << PNP << ", vbe " << VBE << ", vbc " << VBC);
      const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D);
      // Collector, base, emitter: the base is at zero.
      const auto PINNED = pinTerminals({-D.sign * VBC, 0.0, -D.sign * VBE}, [&](MnaSystem& mna) {
        const BjtSpiceNets NETS{terminalNet(0), terminalNet(1), terminalNet(2),
                                terminalNet(0), terminalNet(1), terminalNet(2)};
        BjtSpice::stamp(mna, NETS, VBE, VBC, AT, D);
      });
      ASSERT_TRUE(PINNED.solved);
      expectCurrent(PINNED.into[0], D.sign * AT.collectorCurrent, "collector");
      expectCurrent(PINNED.into[1], D.sign * AT.baseCurrent, "base");
      expectCurrent(PINNED.into[2], -D.sign * (AT.collectorCurrent + AT.baseCurrent), "emitter");
    }
  }
}

/**
 * @test The stamp is the linearization: with the nets held a little away from where the
 *       device was linearized, the terminal currents move by the conductances times the
 *       moves of the two junction voltages.
 */
TEST(BjtSpiceTest, StampIsTheLinearizationAboutItsPoint) {
  BjtSpiceModel card = switching();
  card.rb = 0.0;
  card.rbm.reset();
  card.re = 0.0;
  card.rc = 0.0;
  const BjtSpiceDevice D = prepared(card);
  const double VBE = 0.7;
  const double VBC = 0.4;
  const double DE = 3.0e-3;
  const double DC = -2.0e-3;
  const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D);
  const auto PINNED = pinTerminals({-(VBC + DC), 0.0, -(VBE + DE)}, [&](MnaSystem& mna) {
    const BjtSpiceNets NETS{terminalNet(0), terminalNet(1), terminalNet(2),
                            terminalNet(0), terminalNet(1), terminalNet(2)};
    BjtSpice::stamp(mna, NETS, VBE, VBC, AT, D);
  });
  ASSERT_TRUE(PINNED.solved);
  expectCurrent(PINNED.into[0], AT.collectorCurrent + (AT.gm + AT.go) * DE - (AT.go + AT.gmu) * DC,
                "collector");
  expectCurrent(PINNED.into[1], AT.baseCurrent + AT.gpi * DE + AT.gmu * DC, "base");
}

/**
 * @test With the three resistances the stamp has each between its terminal and its inner
 *       net: held at their voltages, a terminal takes its resistance's current and an
 *       inner net the difference between the device's current and that.
 */
TEST(BjtSpiceTest, StampCarriesTheThreeResistances) {
  const BjtSpiceDevice D = prepared(switching());
  // Collector, base, emitter, then the inner three.
  const std::vector<double> HELD = {2.0, 0.78, 0.0, 1.97, 0.74, 0.004};
  const double VBE = HELD[4] - HELD[5];
  const double VBC = HELD[4] - HELD[3];
  const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, D);
  const auto PINNED = pinTerminals(HELD, [&](MnaSystem& mna) {
    const BjtSpiceNets NETS{terminalNet(0), terminalNet(1), terminalNet(2),
                            terminalNet(3), terminalNet(4), terminalNet(5)};
    BjtSpice::stamp(mna, NETS, VBE, VBC, AT, D);
  });
  ASSERT_TRUE(PINNED.solved);
  const double THROUGH_RC = (HELD[0] - HELD[3]) * D.collectorSiemens;
  const double THROUGH_RB = (HELD[1] - HELD[4]) * AT.baseSiemens;
  const double THROUGH_RE = (HELD[2] - HELD[5]) * D.emitterSiemens;
  expectCurrent(PINNED.into[0], THROUGH_RC, "collector");
  expectCurrent(PINNED.into[1], THROUGH_RB, "base");
  expectCurrent(PINNED.into[2], THROUGH_RE, "emitter");
  expectCurrent(PINNED.into[3], AT.collectorCurrent - THROUGH_RC, "inner collector");
  expectCurrent(PINNED.into[4], AT.baseCurrent - THROUGH_RB, "inner base");
  expectCurrent(PINNED.into[5], -(AT.collectorCurrent + AT.baseCurrent) - THROUGH_RE,
                "inner emitter");
  EXPECT_NEAR(THROUGH_RC, 0.03, 1e-12);
  EXPECT_NEAR(THROUGH_RE, -0.01, 1e-12);
}

/**
 * @test A common-emitter stage, 5 V through 1 kOhm to the collector and through 100 kOhm
 *       to the base, solves by limit(), evaluate() and stamp() to the circuit's own
 *       point: each resistor carries its terminal's current and the inner nets sit a
 *       resistance's drop from their terminals. A PNP with every source reversed solves
 *       to the same point reversed.
 */
TEST(BjtSpiceTest, NewtonLoopSolvesACommonEmitterStage) {
  constexpr NetID SUPPLY = 1;
  constexpr NetID COLLECTOR = 2;
  constexpr NetID BASE = 3;
  constexpr NetID INNER_COLLECTOR = 4;
  constexpr NetID INNER_BASE = 5;
  constexpr NetID INNER_EMITTER = 6;
  constexpr double LOAD_OHMS = 1.0e3;
  constexpr double BIAS_OHMS = 1.0e5;
  double npnCollector = 0.0;
  for (const bool PNP : {false, true}) {
    BjtSpiceModel card = switching();
    card.pnp = PNP;
    const BjtSpiceDevice D = prepared(card);
    const BjtSpiceNets NETS{COLLECTOR, BASE, 0, INNER_COLLECTOR, INNER_BASE, INNER_EMITTER};
    double vbe = 0.0;
    double vbc = 0.0;
    std::vector<double> v;
    bool settled = false;
    for (int iteration = 0; iteration < 200 && !settled; ++iteration) {
      const BjtSpicePoint AT = BjtSpice::evaluate(vbe, vbc, D);
      MnaSystem mna(7);
      mna.addVoltageSource(SUPPLY, 0, D.sign * 5.0);
      mna.addConductance(SUPPLY, COLLECTOR, 1.0 / LOAD_OHMS);
      mna.addConductance(SUPPLY, BASE, 1.0 / BIAS_OHMS);
      BjtSpice::stamp(mna, NETS, vbe, vbc, AT, D);
      const auto RESULT = mna.solve();
      ASSERT_TRUE(RESULT.success);
      v = RESULT.nodeVoltages;
      const double SOLVED_BE = D.sign * (v[INNER_BASE] - v[INNER_EMITTER]);
      const double SOLVED_BC = D.sign * (v[INNER_BASE] - v[INNER_COLLECTOR]);
      const BjtSpiceVoltages NEXT = BjtSpice::limit(SOLVED_BE, SOLVED_BC, vbe, vbc, D);
      settled =
          !NEXT.limited && std::abs(NEXT.vbe - vbe) < 1e-13 && std::abs(NEXT.vbc - vbc) < 1e-13;
      vbe = NEXT.vbe;
      vbc = NEXT.vbc;
    }
    ASSERT_TRUE(settled);
    const BjtSpicePoint AT = BjtSpice::evaluate(vbe, vbc, D);
    const double IC = D.sign * AT.collectorCurrent;
    const double IB = D.sign * AT.baseCurrent;
    EXPECT_NEAR((v[SUPPLY] - v[COLLECTOR]) / LOAD_OHMS, IC, 1e-9 * std::abs(IC));
    EXPECT_NEAR((v[SUPPLY] - v[BASE]) / BIAS_OHMS, IB, 1e-9 * std::abs(IB));
    EXPECT_NEAR(v[COLLECTOR] - v[INNER_COLLECTOR], IC * 1.0, 1e-9 * std::abs(IC));
    EXPECT_NEAR(v[BASE] - v[INNER_BASE], IB / AT.baseSiemens, 1e-9 * std::abs(IB) * 10.0);
    EXPECT_NEAR(v[INNER_EMITTER], (IC + IB) * 0.4, 1e-9 * std::abs(IC));
    // About 43 uA into the base, which a gain in the hundreds turns into more than the
    // load can carry: the stage is saturated, both junctions forward.
    EXPECT_GT(vbc, 0.3);
    EXPECT_GT(D.sign * v[COLLECTOR], 0.02);
    EXPECT_LT(D.sign * v[COLLECTOR], 4.9);
    EXPECT_NEAR(D.sign * IB, 43.0e-6, 2.0e-6);
    if (!PNP) {
      npnCollector = v[COLLECTOR];
    } else {
      EXPECT_NEAR(v[COLLECTOR], -npnCollector, 1e-9);
    }
  }
}
