/**
 * @file DiodeSpiceVerification_dTest.cpp
 * @brief Development tests: DiodeSpice against ngspice's diode.
 *
 * Each point is one ngspice run of a single diode with a source across it.
 * ngspice reports the junction voltage it last evaluated the device at, and
 * the current and conductance it found there; the model is evaluated at
 * that same junction voltage, so the comparison is of the two models and
 * not of ngspice's convergence. With a series resistance the junction
 * voltage is the one ngspice solved its inner node to.
 *
 * The current and conductance come from an operating point. The charge and
 * the capacitance come from the end of a short run in time with the source
 * constant, since ngspice evaluates a diode's charge only in time.
 *
 * ngspice's options are left at their defaults but for the temperature and
 * gmin: it matches the breakdown voltage to IBV within its relative
 * tolerance, and the model takes that tolerance's default.
 *
 * The voltages keep every exponent at or below 80, above which the model
 * continues an exponential along its tangent and ngspice does not.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpiceCard.hpp"

#include <fmt/core.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;
using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;
using sim::electronics::devices::nonlinear::DiodeSpice;
using sim::electronics::devices::nonlinear::DiodeSpiceCharge;
using sim::electronics::devices::nonlinear::DiodeSpiceDevice;
using sim::electronics::devices::nonlinear::DiodeSpiceInstance;
using sim::electronics::devices::nonlinear::DiodeSpiceModel;
using sim::electronics::devices::nonlinear::DiodeSpicePoint;
using sim::electronics::devices::nonlinear::spiceCardText;

namespace {

/// Relative agreement required of every compared quantity.
constexpr double REL_TOL = 1e-9;

/// Absolute agreement allowed besides, for a current (A), a conductance (S), a charge (C)
/// or a capacitance (F) that is numerically zero.
constexpr double ABS_TOL = 1e-22;

/// Agreement required of the series resistance's current with the junction's: ngspice
/// solves the inner node to its default relative tolerance.
constexpr double SERIES_TOL = 5e-3;

constexpr double GMIN = 1e-12;

/// Largest difference seen in one quantity, relative to the larger of the two values.
struct Worst {
  double relative = 0.0;

  void take(double ours, double theirs, double floor) {
    const double SCALE = std::max({std::abs(ours), std::abs(theirs), floor});
    relative = std::max(relative, std::abs(ours - theirs) / SCALE);
  }
};

/// The one-diode circuit with a source of `volts` across it.
std::string netlist(const DiodeSpiceModel& card, const DiodeSpiceInstance& instance, double volts,
                    const char* saved) {
  return fmt::format("diode comparison\n"
                     "D1 a 0 DM AREA={:.17g}\n"
                     "Va a 0 DC {:.17g}\n"
                     ".model DM D ({})\n"
                     ".options temp={:.17g} gmin={:.17g}\n"
                     ".save all {}\n"
                     ".end\n",
                     instance.area, volts, spiceCardText(card), instance.temp - 273.15, GMIN,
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
 * @brief Hold one card against ngspice over a list of source voltages.
 *
 * @param card The card.
 * @param instance Area and temperature of the diode.
 * @param volts Source voltages across the diode, anode above cathode.
 */
void compareCard(const DiodeSpiceModel& card, const DiodeSpiceInstance& instance,
                 const std::vector<double>& volts) {
  ASSERT_TRUE(NgspiceWrapper::isLibngspiceAvailable()) << "libngspice not available";
  NgspiceWrapper ngspice;
  DiodeSpiceDevice device;
  ASSERT_TRUE(DiodeSpice::prepare(card, instance, device));

  Worst current;
  Worst conductance;
  Worst coulombs;
  Worst farads;
  for (const double VOLTS : volts) {
    SCOPED_TRACE(testing::Message() << "source at " << VOLTS << " V");

    // At rest: the current and its slope.
    ngspice.clear();
    ASSERT_EQ(
        ngspice.loadNetlistFromString(netlist(card, instance, VOLTS, "@d1[vd] @d1[id] @d1[gd]")),
        NgspiceStatus::OK);
    ASSERT_EQ(ngspice.runDcOperatingPoint(), NgspiceStatus::OK);
    double vd = 0.0;
    double id = 0.0;
    double gd = 0.0;
    ASSERT_EQ(ngspice.getNodeVoltage("@d1[vd]", vd), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@d1[id]", id), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@d1[gd]", gd), NgspiceStatus::OK);

    const DiodeSpicePoint AT = DiodeSpice::evaluate(vd, device, GMIN);
    EXPECT_NEAR(AT.current, id, REL_TOL * std::abs(id) + ABS_TOL) << "current at vd " << vd;
    EXPECT_NEAR(AT.conductance, gd, REL_TOL * std::abs(gd) + ABS_TOL) << "conductance at vd " << vd;
    current.take(AT.current, id, 1e-15);
    conductance.take(AT.conductance, gd, 1e-15);
    if (device.seriesSiemens > 0.0) {
      EXPECT_NEAR((VOLTS - vd) * device.seriesSiemens, id, SERIES_TOL * std::abs(id) + 1e-12)
          << "series resistance's current";
    } else {
      // The junction is across the source: ngspice's solved net is the source's value to
      // the last place or two.
      EXPECT_NEAR(vd, VOLTS, 1e-14 * std::max(1.0, std::abs(VOLTS)));
    }

    // In time, with the source constant: the charge and its slope.
    ngspice.clear();
    ASSERT_EQ(ngspice.loadNetlistFromString(
                  netlist(card, instance, VOLTS, "@d1[vd] @d1[cd] @d1[charge]")),
              NgspiceStatus::OK);
    ASSERT_EQ(ngspice.runTransient(5.0e-9, 1.0e-9), NgspiceStatus::OK);
    double vdInTime = 0.0;
    double cd = 0.0;
    double qd = 0.0;
    ASSERT_TRUE(lastOf(ngspice, "@d1[vd]", vdInTime));
    ASSERT_TRUE(lastOf(ngspice, "@d1[cd]", cd));
    ASSERT_TRUE(lastOf(ngspice, "@d1[charge]", qd));
    const DiodeSpiceCharge STORED =
        DiodeSpice::charge(vdInTime, DiodeSpice::evaluate(vdInTime, device, GMIN), device);
    EXPECT_NEAR(STORED.coulombs, qd, REL_TOL * std::abs(qd) + ABS_TOL)
        << "charge at vd " << vdInTime;
    EXPECT_NEAR(STORED.farads, cd, REL_TOL * std::abs(cd) + ABS_TOL)
        << "capacitance at vd " << vdInTime;
    coulombs.take(STORED.coulombs, qd, 1e-18);
    farads.take(STORED.farads, cd, 1e-18);
  }
  fmt::print(".model DM D ({})  AREA={} at {:.2f} C\n", spiceCardText(card), instance.area,
             instance.temp - 273.15);
  fmt::print("  {} points; worst relative difference: current {:.1e}, conductance {:.1e}, "
             "charge {:.1e}, capacitance {:.1e}\n",
             volts.size(), current.relative, conductance.relative, coulombs.relative,
             farads.relative);
}

/// A rectifier's card with every part of the model present, its breakdown voltage matched.
DiodeSpiceModel rectifier() {
  DiodeSpiceModel card;
  card.is = 2.5e-9;
  card.n = 1.8;
  card.rs = 0.6;
  card.bv = 75.0;
  card.ibv = 1.0e-3;
  card.cjo = 4.0e-12;
  card.vj = 0.6;
  card.m = 0.33;
  card.fc = 0.5;
  card.tt = 6.0e-9;
  return card;
}

/// Source voltages from beyond breakdown at 75 V to well forward.
std::vector<double> rectifierVolts() {
  return {-77.5, -76.0, -75.2, -74.6, -74.0, -60.0, -20.0, -5.0, -1.0, -0.3, -0.2, -0.13, -0.05,
          0.0,   0.05,  0.1,   0.2,   0.3,   0.4,   0.5,   0.6,  0.7,  0.8,  0.9,  1.0,   1.5};
}

} // namespace

/** @test The default card: an ideal junction of IS = 1e-14 A. */
TEST(DiodeSpiceVerification, DefaultCard) {
  compareCard({}, {},
              {-20.0, -5.0, -1.0, -0.1, -0.07, 0.0, 0.1, 0.3, 0.5, 0.6, 0.7, 0.8, 1.0, 1.5, 2.0});
}

/** @test A rectifier with a series resistance, a matched breakdown voltage and both charges. */
TEST(DiodeSpiceVerification, Rectifier) { compareCard(rectifier(), {}, rectifierVolts()); }

/** @test The same junction without the series resistance: the source's voltage is its own. */
TEST(DiodeSpiceVerification, RectifierWithoutSeriesResistance) {
  DiodeSpiceModel card = rectifier();
  card.rs = 0.0;
  compareCard(card, {}, rectifierVolts());
}

/** @test Knee currents either way and a breakdown emission coefficient of its own. */
TEST(DiodeSpiceVerification, KneeCurrentsAndBreakdownCoefficient) {
  DiodeSpiceModel card = rectifier();
  card.ikf = 2.0e-3;
  card.ikr = 4.0e-6;
  card.nbv = 2.4;
  compareCard(card, {}, rectifierVolts());
}

/** @test A breakdown current below what the reverse branch carries, which is not matched. */
TEST(DiodeSpiceVerification, BreakdownCurrentBelowTheReverseCurrent) {
  DiodeSpiceModel card = rectifier();
  card.ibv = 5.0e-6;
  compareCard(card, {}, rectifierVolts());
}

/** @test A breakdown current just above the reverse branch's, matched in a second pass. */
TEST(DiodeSpiceVerification, BreakdownCurrentMatchedInTwoPasses) {
  DiodeSpiceModel card = rectifier();
  card.ibv = 7.5e-6;
  compareCard(card, {}, rectifierVolts());
}

/** @test An area of four. */
TEST(DiodeSpiceVerification, AreaOfFour) {
  DiodeSpiceModel card = rectifier();
  card.ikf = 2.0e-3;
  compareCard(card, {.area = 4.0, .temp = 300.15}, rectifierVolts());
}

/** @test Cold and hot, with an activation energy and a temperature exponent of the card's own. */
TEST(DiodeSpiceVerification, AcrossTemperature) {
  DiodeSpiceModel card = rectifier();
  card.eg = 0.69;
  card.xti = 2.0;
  card.bv.reset();
  for (const double KELVIN : {233.15, 358.15, 398.15}) {
    compareCard(card, {.area = 1.0, .temp = KELVIN},
                {-20.0, -5.0, -1.0, -0.2, -0.05, 0.0, 0.1, 0.3, 0.5, 0.7, 0.9});
  }
}

/** @test Parameters measured at another temperature than the device's and than 27 C. */
TEST(DiodeSpiceVerification, NominalTemperatureOfItsOwn) {
  DiodeSpiceModel card = rectifier();
  card.tnom = 323.15;
  compareCard(card, {.area = 1.0, .temp = 348.15},
              {-76.0, -74.0, -5.0, -0.2, 0.0, 0.1, 0.3, 0.5, 0.7, 0.9});
}

/** @test A saturation current below the 1e-28 A that SPICE takes as the least. */
TEST(DiodeSpiceVerification, SaturationCurrentBelowItsFloor) {
  DiodeSpiceModel card;
  card.is = 1.0e-31;
  compareCard(card, {.area = 2.0, .temp = 300.15}, {-5.0, -0.2, 0.0, 0.5, 0.9, 1.2, 1.6});
}

/** @test A grading coefficient above 0.9 and a junction potential above 1 / FC, both held. */
TEST(DiodeSpiceVerification, GradingAndPotentialAtTheirLimits) {
  DiodeSpiceModel card = rectifier();
  card.m = 0.95;
  card.vj = 2.5;
  card.bv.reset();
  compareCard(card, {}, {-20.0, -1.0, 0.0, 0.3, 0.6, 0.9, 1.1, 1.4});
}
