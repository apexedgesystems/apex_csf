/**
 * @file BjtSpiceVerification_dTest.cpp
 * @brief Development tests: BjtSpice against ngspice's bipolar transistor.
 *
 * Each point is one ngspice run of a single transistor with its emitter
 * grounded and a source on its base and on its collector. ngspice reports
 * the junction voltages it last evaluated the device at, and the currents
 * and conductances it found there; the model is evaluated at those same
 * junction voltages, so the comparison is of the two models and not of
 * ngspice's convergence. With resistances the junction voltages are the
 * ones ngspice solved its inner nodes to.
 *
 * The currents and conductances come from an operating point. The charges
 * and the capacitances come from the end of a short run in time with the
 * sources constant, since ngspice evaluates a transistor's charge only in
 * time. ngspice reports no derivative of the emitter junction's charge by
 * the collector voltage; the unit tests hold that one to the charge's own
 * differences. Nor does it report the voltage of the base terminal above
 * the inner collector, which the outer share of the collector junction's
 * charge is of: with a base resistance that voltage is taken from the
 * capacitance ngspice reports for the share, so the share's charge is held
 * to ngspice's at the same capacitance.
 *
 * A PNP is given a vertical substrate (SUBS=1) on its model line. ngspice
 * takes a PNP's substrate as lateral by default and then counts the
 * conductance it keeps from the inner base to the substrate into the base
 * current it reports; the model has no substrate.
 *
 * The voltages keep every exponent at or below 80, above which the model
 * continues an exponential along its tangent and ngspice does not.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/BjtSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/BjtSpiceCard.hpp"

#include <fmt/core.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;
using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;
using sim::electronics::devices::nonlinear::BjtSpice;
using sim::electronics::devices::nonlinear::BjtSpiceCharge;
using sim::electronics::devices::nonlinear::BjtSpiceDevice;
using sim::electronics::devices::nonlinear::BjtSpiceInstance;
using sim::electronics::devices::nonlinear::BjtSpiceModel;
using sim::electronics::devices::nonlinear::BjtSpicePoint;
using sim::electronics::devices::nonlinear::spiceCardText;
using sim::electronics::devices::nonlinear::spiceTypeWord;

namespace {

/// Relative agreement required of every compared quantity.
constexpr double REL_TOL = 1e-9;

/// Absolute agreement allowed besides, for a current (A), a conductance (S), a charge (C)
/// or a capacitance (F) that is numerically zero.
constexpr double ABS_TOL = 1e-22;

constexpr double GMIN = 1e-12;

/// Source voltages of one point: base and collector above the grounded emitter (V).
struct Bias {
  double base;
  double collector;
};

/// Largest difference seen in one quantity, relative to the larger of the two values.
struct Worst {
  double relative = 0.0;

  void take(double ours, double theirs, double floor) {
    const double SCALE = std::max({std::abs(ours), std::abs(theirs), floor});
    relative = std::max(relative, std::abs(ours - theirs) / SCALE);
  }
};

/// The one-transistor circuit with its sources at a bias.
std::string netlist(const BjtSpiceModel& card, const BjtSpiceInstance& instance, const Bias& bias,
                    const char* saved) {
  return fmt::format("transistor comparison\n"
                     "Q1 c b 0 QM AREA={:.17g}\n"
                     "Vb b 0 DC {:.17g}\n"
                     "Vc c 0 DC {:.17g}\n"
                     ".model QM {} ({}{})\n"
                     ".options temp={:.17g} gmin={:.17g}\n"
                     ".save all {}\n"
                     ".end\n",
                     instance.area, bias.base, bias.collector, spiceTypeWord(card),
                     spiceCardText(card), card.pnp ? " SUBS=1" : "", instance.temp - 273.15, GMIN,
                     saved);
}

/// The last sample of a vector of a run in time.
bool lastOf(const NgspiceWrapper& ngspice, const char* name, double& value) {
  std::vector<double> times;
  std::vector<double> values;
  if (ngspice.getNodeWaveform(name, times, values) != NgspiceStatus::OK || values.empty()) {
    return false;
  }
  value = values.back();
  return true;
}

/**
 * @brief Hold one card against ngspice over a list of biases.
 *
 * @param card The card.
 * @param instance Area and temperature of the transistor.
 * @param biases Source voltages of the base and the collector. For a PNP they
 *        are given as an NPN's and applied reversed.
 * @param gmuTol Relative agreement required of gmu, which is gmin and the
 *        collector junction's own slopes.
 */
void compareCard(const BjtSpiceModel& card, const BjtSpiceInstance& instance,
                 const std::vector<Bias>& biases, double gmuTol = REL_TOL) {
  ASSERT_TRUE(NgspiceWrapper::isLibngspiceAvailable()) << "libngspice not available";
  NgspiceWrapper ngspice;
  BjtSpiceDevice device;
  ASSERT_TRUE(BjtSpice::prepare(card, instance, device));
  const double SIGN = device.sign;

  Worst currents;
  Worst conductances;
  Worst coulombs;
  Worst farads;
  Worst outerShare;
  for (const Bias& asNpn : biases) {
    const Bias BIAS{SIGN * asNpn.base, SIGN * asNpn.collector};
    SCOPED_TRACE(testing::Message()
                 << "base at " << BIAS.base << " V, collector at " << BIAS.collector << " V");

    // At rest: the currents and their slopes.
    ngspice.clear();
    ASSERT_EQ(ngspice.loadNetlistFromString(netlist(
                  card, instance, BIAS,
                  "@q1[vbe] @q1[vbc] @q1[ic] @q1[ib] @q1[gm] @q1[gpi] @q1[gmu] @q1[go] @q1[gx]")),
              NgspiceStatus::OK);
    ASSERT_EQ(ngspice.runDcOperatingPoint(), NgspiceStatus::OK);
    double vbe = 0.0;
    double vbc = 0.0;
    double ic = 0.0;
    double ib = 0.0;
    double gm = 0.0;
    double gpi = 0.0;
    double gmu = 0.0;
    double go = 0.0;
    double gx = 0.0;
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[vbe]", vbe), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[vbc]", vbc), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[ic]", ic), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[ib]", ib), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[gm]", gm), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[gpi]", gpi), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[gmu]", gmu), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[go]", go), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[gx]", gx), NgspiceStatus::OK);

    const BjtSpicePoint AT = BjtSpice::evaluate(vbe, vbc, device, GMIN);
    const auto NEAR = [](double ours, double theirs) {
      return std::abs(ours - theirs) <= REL_TOL * std::abs(theirs) + ABS_TOL;
    };
    EXPECT_TRUE(NEAR(SIGN * AT.collectorCurrent, ic))
        << "collector current " << SIGN * AT.collectorCurrent << " against " << ic << " at vbe "
        << vbe << ", vbc " << vbc;
    EXPECT_TRUE(NEAR(SIGN * AT.baseCurrent, ib))
        << "base current " << SIGN * AT.baseCurrent << " against " << ib << " at vbe " << vbe
        << ", vbc " << vbc;
    EXPECT_TRUE(NEAR(AT.gm, gm)) << "gm " << AT.gm << " against " << gm;
    EXPECT_TRUE(NEAR(AT.gpi, gpi)) << "gpi " << AT.gpi << " against " << gpi;
    EXPECT_NEAR(AT.gmu, gmu, gmuTol * std::abs(gmu) + ABS_TOL);
    EXPECT_TRUE(NEAR(AT.go, go)) << "go " << AT.go << " against " << go;
    EXPECT_TRUE(NEAR(AT.baseSiemens, gx)) << "gx " << AT.baseSiemens << " against " << gx;
    currents.take(SIGN * AT.collectorCurrent, ic, 1e-15);
    currents.take(SIGN * AT.baseCurrent, ib, 1e-15);
    conductances.take(AT.gm, gm, 1e-15);
    conductances.take(AT.gpi, gpi, 1e-15);
    if (gmuTol == REL_TOL) {
      conductances.take(AT.gmu, gmu, 1e-15);
    }
    conductances.take(AT.go, go, 1e-15);
    conductances.take(AT.baseSiemens, gx, 1e-15);

    // In time, with the sources constant: the charges and their slopes.
    ngspice.clear();
    ASSERT_EQ(ngspice.loadNetlistFromString(
                  netlist(card, instance, BIAS,
                          "@q1[vbe] @q1[vbc] @q1[qbe] @q1[qbc] @q1[qbx] @q1[cpi] @q1[cmu] "
                          "@q1[cbx] @q1[ib] @q1[gx]")),
              NgspiceStatus::OK);
    ASSERT_EQ(ngspice.runTransient(5.0e-9, 1.0e-9), NgspiceStatus::OK);
    double qbe = 0.0;
    double qbc = 0.0;
    double qbx = 0.0;
    double cpi = 0.0;
    double cmu = 0.0;
    double cbx = 0.0;
    ASSERT_TRUE(lastOf(ngspice, "@q1[vbe]", vbe));
    ASSERT_TRUE(lastOf(ngspice, "@q1[vbc]", vbc));
    ASSERT_TRUE(lastOf(ngspice, "@q1[qbe]", qbe));
    ASSERT_TRUE(lastOf(ngspice, "@q1[qbc]", qbc));
    ASSERT_TRUE(lastOf(ngspice, "@q1[qbx]", qbx));
    ASSERT_TRUE(lastOf(ngspice, "@q1[cpi]", cpi));
    ASSERT_TRUE(lastOf(ngspice, "@q1[cmu]", cmu));
    ASSERT_TRUE(lastOf(ngspice, "@q1[cbx]", cbx));
    ASSERT_TRUE(lastOf(ngspice, "@q1[ib]", ib));
    ASSERT_TRUE(lastOf(ngspice, "@q1[gx]", gx));
    const BjtSpicePoint IN_TIME = BjtSpice::evaluate(vbe, vbc, device, GMIN);

    // The base terminal above the inner collector. Without a base resistance it is vbc.
    // With one ngspice reports no voltage for it: it is taken from the outer share's
    // capacitance, which rises with it, and held to the base resistance's drop.
    double vbx = vbc;
    if (device.baseOhms > 0.0 && cbx != 0.0) {
      double low = -200.0;
      double high = 20.0;
      for (int pass = 0; pass < 200; ++pass) {
        const double MIDDLE = 0.5 * (low + high);
        if (BjtSpice::charge(vbe, vbc, MIDDLE, IN_TIME, device).bxFarads < cbx) {
          low = MIDDLE;
        } else {
          high = MIDDLE;
        }
      }
      vbx = 0.5 * (low + high);
      EXPECT_NEAR(vbx, vbc + SIGN * ib / gx, 1e-4) << "vbx against the base resistance's drop";
    }

    const BjtSpiceCharge STORED = BjtSpice::charge(vbe, vbc, vbx, IN_TIME, device);
    EXPECT_TRUE(NEAR(STORED.be, qbe)) << "qbe " << STORED.be << " against " << qbe;
    EXPECT_TRUE(NEAR(STORED.bc, qbc)) << "qbc " << STORED.bc << " against " << qbc;
    EXPECT_TRUE(NEAR(STORED.bx, qbx)) << "qbx " << STORED.bx << " against " << qbx;
    EXPECT_TRUE(NEAR(STORED.beFarads, cpi)) << "cpi " << STORED.beFarads << " against " << cpi;
    EXPECT_TRUE(NEAR(STORED.bcFarads, cmu)) << "cmu " << STORED.bcFarads << " against " << cmu;
    EXPECT_TRUE(NEAR(STORED.bxFarads, cbx)) << "cbx " << STORED.bxFarads << " against " << cbx;
    coulombs.take(STORED.be, qbe, 1e-18);
    coulombs.take(STORED.bc, qbc, 1e-18);
    outerShare.take(STORED.bx, qbx, 1e-18);
    farads.take(STORED.beFarads, cpi, 1e-18);
    farads.take(STORED.bcFarads, cmu, 1e-18);
    outerShare.take(STORED.bxFarads, cbx, 1e-18);
  }
  fmt::print(".model QM {} ({})  AREA={} at {:.2f} C\n", spiceTypeWord(card), spiceCardText(card),
             instance.area, instance.temp - 273.15);
  fmt::print("  {} points; worst relative difference: currents {:.1e}, conductances {:.1e}, "
             "charges {:.1e}, capacitances {:.1e}, outer share's charge and capacitance {:.1e}\n",
             biases.size(), currents.relative, conductances.relative, coulombs.relative,
             farads.relative, outerShare.relative);
}

/// A small-signal switching transistor's card with every part of the model present.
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

/// The same junctions without the three resistances: the sources' voltages are the junctions'.
BjtSpiceModel switchingWithoutResistances() {
  BjtSpiceModel card = switching();
  card.rb = 0.0;
  card.rbm.reset();
  card.re = 0.0;
  card.rc = 0.0;
  return card;
}

/// Biases over the four regions: cut off, forward active, saturated and reverse active.
std::vector<Bias> regions() {
  return {{-5.0, 5.0},  {-0.5, 3.0},  {-0.05, 1.0}, {0.0, 0.0},   {0.0, 5.0},   {0.3, 5.0},
          {0.5, 5.0},   {0.6, 0.2},   {0.6, 1.0},   {0.6, 12.0},  {0.65, 5.0},  {0.7, 5.0},
          {0.75, 3.0},  {0.8, 2.0},   {0.9, 5.0},   {0.7, 0.05},  {0.7, 0.1},   {0.75, 0.0},
          {0.8, 0.3},   {0.3, -0.3},  {0.0, -0.6},  {-0.2, -0.9}, {-1.0, -1.7}, {-2.0, -2.75},
          {0.05, 0.02}, {-0.05, -0.1}};
}

} // namespace

/** @test The default card: an ideal transistor of IS = 1e-16 A and a gain of 100. */
TEST(BjtSpiceVerification, DefaultCard) { compareCard({}, {}, regions()); }

/** @test A switching transistor with every part of the model present. */
TEST(BjtSpiceVerification, SwitchingTransistor) { compareCard(switching(), {}, regions()); }

/** @test The same junctions without resistances: the sources' voltages are the junctions'. */
TEST(BjtSpiceVerification, SwitchingTransistorWithoutResistances) {
  compareCard(switchingWithoutResistances(), {}, regions());
}

/** @test The same card as a PNP, every source reversed. */
TEST(BjtSpiceVerification, Pnp) {
  BjtSpiceModel card = switching();
  card.pnp = true;
  compareCard(card, {}, regions());
}

/** @test A base resistance that falls with the base current (IRB). */
TEST(BjtSpiceVerification, BaseResistanceByCurrent) {
  BjtSpiceModel card = switching();
  card.irb = 2.0e-5;
  compareCard(card, {}, regions());
}

/** @test A knee exponent of the card's own. */
TEST(BjtSpiceVerification, KneeExponent) {
  BjtSpiceModel card = switching();
  card.nkf = 0.7;
  compareCard(card, {}, regions());
}

/** @test Leakage currents given as multiples of IS, the older form of a card. */
TEST(BjtSpiceVerification, LeakageAsMultiplesOfIs) {
  BjtSpiceModel card = switching();
  card.ise = 2.0;
  card.isc = 40.0;
  compareCard(card, {}, regions());
}

/** @test A transit time that rises with bias, without and with each of its two scales. */
TEST(BjtSpiceVerification, TransitTimeRise) {
  BjtSpiceModel card = switchingWithoutResistances();
  card.vtf.reset();
  card.itf = 0.0;
  compareCard(card, {}, regions());
  card.vtf = 1.7;
  compareCard(card, {}, regions());
  card.vtf.reset();
  card.itf = 0.6;
  compareCard(card, {}, regions());
}

/** @test Cold and hot, with an activation energy and temperature exponents of the card's own. */
TEST(BjtSpiceVerification, AcrossTemperature) {
  BjtSpiceModel card = switching();
  card.eg = 1.05;
  card.xti = 2.4;
  for (const double KELVIN : {233.15, 358.15, 398.15}) {
    compareCard(card, {.area = 1.0, .temp = KELVIN}, regions());
  }
}

/** @test Parameters measured at another temperature than the device's and than 27 C. */
TEST(BjtSpiceVerification, NominalTemperatureOfItsOwn) {
  BjtSpiceModel card = switching();
  card.tnom = 323.15;
  compareCard(card, {.area = 1.0, .temp = 348.15}, regions());
}

/** @test Grading coefficients above 0.999 and an FC above 0.9999, all held. */
TEST(BjtSpiceVerification, GradingAndFcAtTheirLimits) {
  BjtSpiceModel card = switchingWithoutResistances();
  card.mje = 1.2;
  card.mjc = 1.0;
  card.fc = 1.5;
  compareCard(card, {}, regions());
}

/**
 * @test An area of four, well forward: the collector junction's ideal current, which
 *       ngspice 42 scales by the area twice, is far below every compared quantity but
 *       gmu. Its slope is about a millionth of the gmin that gmu is there, and gmu is
 *       held to a hundred-thousandth.
 */
TEST(BjtSpiceVerification, AreaOfFourForward) {
  compareCard(switching(), {.area = 4.0, .temp = 300.15},
              {{0.75, 3.0}, {0.8, 2.0}, {0.85, 4.0}, {0.9, 5.0}}, 1e-5);
}

/**
 * @test Where the two differ on purpose: at an area of four ngspice 42's collector junction
 *       carries four times the model's ideal current, the area counted twice, and the same
 *       leakage current.
 *
 * The default card with a leakage current, reverse active with the base at the emitter's
 * voltage: the emitter junction carries nothing and the base charge is one, so the
 * collector current is the collector junction's ideal current times -(1 + 1 / BR), less
 * its leakage. ngspice's is the model's with three more ideal currents.
 */
TEST(BjtSpiceVerification, CollectorJunctionAreaIsCountedOnce) {
  ASSERT_TRUE(NgspiceWrapper::isLibngspiceAvailable()) << "libngspice not available";
  BjtSpiceModel card;
  card.isc = 1.0e-13;
  const BjtSpiceInstance FOUR{.area = 4.0, .temp = 300.15};
  BjtSpiceDevice device;
  ASSERT_TRUE(BjtSpice::prepare(card, FOUR, device));

  NgspiceWrapper ngspice;
  for (const double COLLECTOR : {-0.3, -0.5, -0.65}) {
    SCOPED_TRACE(testing::Message() << "collector at " << COLLECTOR << " V");
    ngspice.clear();
    ASSERT_EQ(ngspice.loadNetlistFromString(
                  netlist(card, FOUR, {0.0, COLLECTOR}, "@q1[vbe] @q1[vbc] @q1[ic]")),
              NgspiceStatus::OK);
    ASSERT_EQ(ngspice.runDcOperatingPoint(), NgspiceStatus::OK);
    double vbe = 0.0;
    double vbc = 0.0;
    double ic = 0.0;
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[vbe]", vbe), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[vbc]", vbc), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@q1[ic]", ic), NgspiceStatus::OK);
    ASSERT_EQ(vbe, 0.0);

    const BjtSpicePoint AT = BjtSpice::evaluate(vbe, vbc, device, GMIN);
    const double COUNTED_TWICE =
        AT.collectorCurrent - 3.0 * AT.reverseCurrent * (1.0 + 1.0 / device.betaReverse);
    EXPECT_NEAR(ic, COUNTED_TWICE, REL_TOL * std::abs(ic));
    // The three further ideal currents are no rounding matter.
    EXPECT_GT(std::abs(ic - AT.collectorCurrent), 1e-3 * std::abs(ic));
  }
}
