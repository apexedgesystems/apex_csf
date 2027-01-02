/**
 * @file JfetSpiceVerification_dTest.cpp
 * @brief Development tests: JfetSpice against ngspice's junction field-effect
 *        transistor.
 *
 * Each point is one ngspice run of a single transistor with its source
 * grounded and a source on its gate and on its drain. ngspice reports the
 * gate junction voltages it last evaluated the device at, and the currents
 * and conductances it found there; the model is evaluated at those same
 * voltages, so the comparison is of the two models and not of ngspice's
 * convergence. With resistances the voltages are the ones ngspice solved
 * its inner nodes to.
 *
 * The currents and conductances come from an operating point. The charges
 * come from the end of a short run in time with the sources constant, since
 * ngspice evaluates a transistor's charge only in time. ngspice reports no
 * capacitance of a gate junction; the unit tests hold each to its charge's
 * own differences.
 *
 * ngspice reports a P-channel device's voltages, currents and charges in
 * the device's own sense, as the model has them.
 *
 * The voltages keep every exponent at or below 80, above which the model
 * continues an exponential along its tangent and ngspice does not.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/JfetSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/JfetSpiceCard.hpp"

#include <fmt/core.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;
using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;
using sim::electronics::devices::nonlinear::JfetSpice;
using sim::electronics::devices::nonlinear::JfetSpiceCharge;
using sim::electronics::devices::nonlinear::JfetSpiceDevice;
using sim::electronics::devices::nonlinear::JfetSpiceInstance;
using sim::electronics::devices::nonlinear::JfetSpiceModel;
using sim::electronics::devices::nonlinear::JfetSpicePoint;
using sim::electronics::devices::nonlinear::spiceCardText;
using sim::electronics::devices::nonlinear::spiceTypeWord;

namespace {

/// Relative agreement required of every compared quantity.
constexpr double REL_TOL = 1e-9;

/// Absolute agreement allowed besides, for a current (A), a conductance (S) or a charge
/// (C) that is numerically zero.
constexpr double ABS_TOL = 1e-22;

constexpr double GMIN = 1e-12;

/// Source voltages of one point: gate and drain above the grounded source (V).
struct Bias {
  double gate;
  double drain;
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
std::string netlist(const JfetSpiceModel& card, const JfetSpiceInstance& instance, const Bias& bias,
                    const char* saved) {
  return fmt::format("transistor comparison\n"
                     "J1 d g 0 JM {:.17g}\n"
                     "Vg g 0 DC {:.17g}\n"
                     "Vd d 0 DC {:.17g}\n"
                     ".model JM {} ({})\n"
                     ".options temp={:.17g} gmin={:.17g}\n"
                     ".save all {}\n"
                     ".end\n",
                     instance.area, bias.gate, bias.drain, spiceTypeWord(card), spiceCardText(card),
                     instance.temp - 273.15, GMIN, saved);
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
 * @param biases Source voltages of the gate and the drain. For a P-channel
 *        device they are given as an N-channel one's and applied reversed.
 */
void compareCard(const JfetSpiceModel& card, const JfetSpiceInstance& instance,
                 const std::vector<Bias>& biases) {
  ASSERT_TRUE(NgspiceWrapper::isLibngspiceAvailable()) << "libngspice not available";
  NgspiceWrapper ngspice;
  JfetSpiceDevice device;
  ASSERT_TRUE(JfetSpice::prepare(card, instance, device));
  const double SIGN = device.sign;

  Worst currents;
  Worst conductances;
  Worst coulombs;
  for (const Bias& asN : biases) {
    const Bias BIAS{SIGN * asN.gate, SIGN * asN.drain};
    SCOPED_TRACE(testing::Message()
                 << "gate at " << BIAS.gate << " V, drain at " << BIAS.drain << " V");

    // At rest: the currents and their slopes.
    ngspice.clear();
    ASSERT_EQ(ngspice.loadNetlistFromString(netlist(
                  card, instance, BIAS,
                  "@j1[vgs] @j1[vgd] @j1[id] @j1[ig] @j1[igd] @j1[gm] @j1[gds] @j1[ggs] @j1[ggd]")),
              NgspiceStatus::OK);
    ASSERT_EQ(ngspice.runDcOperatingPoint(), NgspiceStatus::OK);
    double vgs = 0.0;
    double vgd = 0.0;
    double id = 0.0;
    double ig = 0.0;
    double igd = 0.0;
    double gm = 0.0;
    double gds = 0.0;
    double ggs = 0.0;
    double ggd = 0.0;
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[vgs]", vgs), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[vgd]", vgd), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[id]", id), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[ig]", ig), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[igd]", igd), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[gm]", gm), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[gds]", gds), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[ggs]", ggs), NgspiceStatus::OK);
    ASSERT_EQ(ngspice.getNodeVoltage("@j1[ggd]", ggd), NgspiceStatus::OK);

    const JfetSpicePoint AT = JfetSpice::evaluate(vgs, vgd, device, GMIN);
    const auto NEAR = [](double ours, double theirs) {
      return std::abs(ours - theirs) <= REL_TOL * std::abs(theirs) + ABS_TOL;
    };
    const double DRAIN = AT.channelCurrent - AT.gateDrainCurrent;
    const double GATE = AT.gateSourceCurrent + AT.gateDrainCurrent;
    EXPECT_TRUE(NEAR(DRAIN, id)) << "drain current " << DRAIN << " against " << id << " at vgs "
                                 << vgs << ", vgd " << vgd;
    EXPECT_TRUE(NEAR(GATE, ig)) << "gate current " << GATE << " against " << ig << " at vgs " << vgs
                                << ", vgd " << vgd;
    EXPECT_TRUE(NEAR(AT.gateDrainCurrent, igd))
        << "gate-drain current " << AT.gateDrainCurrent << " against " << igd;
    EXPECT_TRUE(NEAR(AT.gm, gm)) << "gm " << AT.gm << " against " << gm;
    EXPECT_TRUE(NEAR(AT.gds, gds)) << "gds " << AT.gds << " against " << gds;
    EXPECT_TRUE(NEAR(AT.ggs, ggs)) << "ggs " << AT.ggs << " against " << ggs;
    EXPECT_TRUE(NEAR(AT.ggd, ggd)) << "ggd " << AT.ggd << " against " << ggd;
    currents.take(DRAIN, id, 1e-15);
    currents.take(GATE, ig, 1e-15);
    currents.take(AT.gateDrainCurrent, igd, 1e-15);
    conductances.take(AT.gm, gm, 1e-15);
    conductances.take(AT.gds, gds, 1e-15);
    conductances.take(AT.ggs, ggs, 1e-15);
    conductances.take(AT.ggd, ggd, 1e-15);

    // In time, with the sources constant: the charges.
    ngspice.clear();
    ASSERT_EQ(ngspice.loadNetlistFromString(
                  netlist(card, instance, BIAS, "@j1[vgs] @j1[vgd] @j1[qgs] @j1[qgd]")),
              NgspiceStatus::OK);
    ASSERT_EQ(ngspice.runTransient(5.0e-9, 1.0e-9), NgspiceStatus::OK);
    double qgs = 0.0;
    double qgd = 0.0;
    ASSERT_TRUE(lastOf(ngspice, "@j1[vgs]", vgs));
    ASSERT_TRUE(lastOf(ngspice, "@j1[vgd]", vgd));
    ASSERT_TRUE(lastOf(ngspice, "@j1[qgs]", qgs));
    ASSERT_TRUE(lastOf(ngspice, "@j1[qgd]", qgd));
    const JfetSpiceCharge STORED = JfetSpice::charge(vgs, vgd, device);
    EXPECT_TRUE(NEAR(STORED.gs, qgs)) << "qgs " << STORED.gs << " against " << qgs;
    EXPECT_TRUE(NEAR(STORED.gd, qgd)) << "qgd " << STORED.gd << " against " << qgd;
    coulombs.take(STORED.gs, qgs, 1e-18);
    coulombs.take(STORED.gd, qgd, 1e-18);
  }
  fmt::print(".model JM {} ({})  AREA={} at {:.2f} C\n", spiceTypeWord(card), spiceCardText(card),
             instance.area, instance.temp - 273.15);
  fmt::print("  {} points; worst relative difference: currents {:.1e}, conductances {:.1e}, "
             "charges {:.1e}\n",
             biases.size(), currents.relative, conductances.relative, coulombs.relative);
}

/// A small-signal transistor's card with every part of the model present.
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

/// The same channel and junctions without the two resistances: the sources' voltages
/// are the junctions'.
JfetSpiceModel smallSignalWithoutResistances() {
  JfetSpiceModel card = smallSignal();
  card.rd = 0.0;
  card.rs = 0.0;
  return card;
}

/// Biases over the regions, the drain above the source and below it: cut off, saturated
/// and linear each way, a gate junction forward, and both junctions far in reverse. A
/// millivolt to each side of the small-signal card's threshold and not at it: there the
/// transconductance is the last bit of the gate's voltage above the threshold, and the
/// two differ by that bit.
std::vector<Bias> regions() {
  return {{-3.0, 5.0},   {-5.0, 12.0},  {-1.401, 5.0}, {-1.399, 5.0}, {-1.3, 5.0},  {-1.0, 5.0},
          {-0.5, 10.0},  {0.0, 5.0},    {0.0, 0.0},    {0.0, 0.1},    {0.0, 0.5},   {-0.5, 0.3},
          {-1.0, 0.4},   {0.3, 2.0},    {0.5, 5.0},    {0.6, 0.1},    {0.65, 0.05}, {0.45, 0.45},
          {-0.05, 0.02}, {-1.5, -0.3},  {-1.0, -0.2},  {-3.0, -2.0},  {-2.6, -1.5}, {-4.0, -1.0},
          {-0.2, -0.6},  {-0.1, -0.75}, {0.02, -0.02}, {0.5, -0.1}};
}

} // namespace

/** @test The default card: a threshold of -2 V and a transconductance parameter of 1e-4. */
TEST(JfetSpiceVerification, DefaultCard) { compareCard({}, {}, regions()); }

/** @test A small-signal transistor with every part of the model present. */
TEST(JfetSpiceVerification, SmallSignalTransistor) { compareCard(smallSignal(), {}, regions()); }

/** @test The same card without resistances: the sources' voltages are the junctions'. */
TEST(JfetSpiceVerification, SmallSignalTransistorWithoutResistances) {
  compareCard(smallSignalWithoutResistances(), {}, regions());
}

/** @test The same card as a P-channel device, every source reversed. */
TEST(JfetSpiceVerification, PChannel) {
  JfetSpiceModel card = smallSignal();
  card.pChannel = true;
  compareCard(card, {}, regions());
}

/** @test Doping-tail parameters to either side of the plain square law's one. */
TEST(JfetSpiceVerification, DopingTail) {
  JfetSpiceModel card = smallSignalWithoutResistances();
  for (const double B : {0.0, 0.35, 1.0, 1.6}) {
    card.b = B;
    compareCard(card, {}, regions());
  }
}

/** @test Cold and hot, by each of the two laws the threshold and the transconductance have. */
TEST(JfetSpiceVerification, AcrossTemperature) {
  JfetSpiceModel card = smallSignal();
  card.tcv = 1.5e-3;
  card.bex = -1.6;
  card.eg = 1.05;
  for (const double KELVIN : {233.15, 358.15, 398.15}) {
    compareCard(card, {.area = 1.0, .temp = KELVIN}, regions());
  }
  card.vtotc = -2.0e-3;
  card.betatce = -0.4;
  card.xti = 2.4;
  for (const double KELVIN : {233.15, 358.15}) {
    compareCard(card, {.area = 1.0, .temp = KELVIN}, regions());
  }
}

/** @test Parameters measured at another temperature than the device's and than 27 C. */
TEST(JfetSpiceVerification, NominalTemperatureOfItsOwn) {
  JfetSpiceModel card = smallSignal();
  card.tcv = 1.5e-3;
  card.bex = -1.6;
  card.xti = 3.0;
  card.tnom = 323.15;
  compareCard(card, {.area = 1.0, .temp = 348.15}, regions());
}

/** @test An FC above 0.95, which both take as 0.95, and one of zero. */
TEST(JfetSpiceVerification, FcAtItsLimits) {
  JfetSpiceModel card = smallSignalWithoutResistances();
  card.fc = 0.99;
  compareCard(card, {}, regions());
  card.fc = 0.0;
  compareCard(card, {}, regions());
}

/** @test An area of three: three of the card's device side by side. */
TEST(JfetSpiceVerification, AreaOfThree) {
  compareCard(smallSignal(), {.area = 3.0, .temp = 300.15}, regions());
}
