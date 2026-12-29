/**
 * @file MosfetChargeVerification_dTest.cpp
 * @brief The charge a LEVEL=2 or LEVEL=3 device stores at a channel end, against ngspice.
 *
 * A device that is held off, its gate three volts beyond turn-off and its
 * bulk on ground, with one channel end on ground and the other behind a
 * megohm from a source that moves. What that end does in time is set by
 * what it stores: its bulk junction's depletion charge, bottom and
 * sidewall, and its overlap with the gate. The source takes it 3 V into
 * reverse and then 0.55 V forward, and the end comes to rest past the
 * FC PB where the junction's capacitance leaves its depletion law.
 *
 * The same equation is integrated here by backward Euler, with the charge
 * from depletionCharge() of the prepared device, and the end's voltage is
 * held against ngspice's, which integrates the same way at steps of its
 * own. A junction capacitance wrong by a hundredth moves the waveform by
 * millivolts; the two are within a hundredth of one.
 *
 * The cards are made up and describe no process. Skipped where libngspice
 * is not available.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetCharge.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <fmt/core.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;
using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;
using sim::electronics::devices::nonlinear::depletionCharge;
using sim::electronics::devices::nonlinear::MosfetChargeDevice;
using sim::electronics::devices::nonlinear::MosfetDepletionJunction;
using sim::electronics::devices::nonlinear::MosfetLevel2;
using sim::electronics::devices::nonlinear::MosfetLevel2Device;
using sim::electronics::devices::nonlinear::MosfetLevel2Model;
using sim::electronics::devices::nonlinear::MosfetLevel3;
using sim::electronics::devices::nonlinear::MosfetLevel3Device;
using sim::electronics::devices::nonlinear::MosfetLevel3Model;
using sim::electronics::devices::nonlinear::MosfetSpiceInstance;
using sim::electronics::devices::nonlinear::spiceCardText;

namespace {

constexpr double OHMS = 1.0e6;
constexpr double STEP = 20.0e-12;
constexpr double SPAN = 1500.0e-9;
/// How near the channel end has to be to ngspice's over the span (V).
constexpr double AGREEMENT = 1.0e-5;

/// The moving source, of an N-channel device: to 3 V between 10 and 20 ns, and to -0.55 V
/// between 200 and 210 ns.
double sourceAt(double seconds) {
  if (seconds <= 10.0e-9) {
    return 0.0;
  }
  if (seconds <= 20.0e-9) {
    return 3.0 * (seconds - 10.0e-9) / 10.0e-9;
  }
  if (seconds <= 200.0e-9) {
    return 3.0;
  }
  if (seconds <= 210.0e-9) {
    return 3.0 - 3.55 * (seconds - 200.0e-9) / 10.0e-9;
  }
  return -0.55;
}

/// A card of either level with every junction and overlap parameter, and a junction
/// saturation current too small to carry anything beside a megohm.
template <typename Model> Model card() {
  Model model;
  model.vto = 0.8;
  model.kp = 6.0e-5;
  model.gamma = 0.4;
  model.phi = 0.65;
  model.tox = 2.5e-8;
  model.is = 1.0e-30;
  model.pb = 0.85;
  model.charge.cgso = 3.0e-10;
  model.charge.cgdo = 4.0e-10;
  model.charge.cj = 2.0e-4;
  model.charge.cjsw = 1.0e-9;
  model.charge.mj = 0.4;
  model.charge.mjsw = 0.25;
  return model;
}

/// A device 10 um by 2 um, twice over, with unlike diffusions at its two ends.
MosfetSpiceInstance instanceAt(double kelvin) {
  return {.w = 10e-6,
          .l = 2e-6,
          .m = 2.0,
          .ad = 30e-12,
          .as = 44e-12,
          .pd = 26e-6,
          .ps = 34e-6,
          .temp = kelvin};
}

/**
 * @brief Run one device's channel end in time here and in ngspice.
 * @param onTheSource The end that moves is the source terminal, the drain on ground.
 * @return The largest difference over the span (V), or a negative number where ngspice
 *         is not available.
 */
template <typename Level, typename Device, typename Model>
double endInTime(const Model& model, const MosfetSpiceInstance& instance, bool onTheSource) {
  Device device;
  EXPECT_TRUE(Level::prepare(model, instance, device));
  const MosfetChargeDevice& charge = device.charge;
  const MosfetDepletionJunction& junction = onTheSource ? charge.source : charge.drain;
  const double OVERLAP = onTheSource ? charge.gateSourceOverlap : charge.gateDrainOverlap;
  EXPECT_GT(junction.bottom, 0.0);
  EXPECT_GT(junction.sidewall, 0.0);
  EXPECT_GT(OVERLAP, 0.0);
  const double SIGN = model.pChannel ? -1.0 : 1.0;

  const std::string NETLIST = fmt::format(
      "* a channel end in time\n"
      "VIN in 0 PWL(0 0 10n 0 20n {0:.17g} 200n {0:.17g} 210n {1:.17g})\n"
      "VG g 0 {2:.17g}\n"
      "R1 in x {3:.17g}\n"
      "M1 {4} g {5} 0 MOD W={6:.17g} L={7:.17g} AD={8:.17g} AS={9:.17g} PD={10:.17g} "
      "PS={11:.17g} M={12:.17g}\n"
      ".model MOD {13} ({14})\n"
      ".options temp={15:.17g} gmin=1e-15 reltol=1e-6 vntol=1e-9 method=gear maxord=1\n"
      ".end\n",
      SIGN * 3.0, SIGN * -0.55, SIGN * -3.0, OHMS, onTheSource ? "0" : "x", onTheSource ? "x" : "0",
      instance.w, instance.l, instance.ad, instance.as, instance.pd, instance.ps, instance.m,
      model.pChannel ? "PMOS" : "NMOS", spiceCardText(model), instance.temp - 273.15);
  NgspiceWrapper ngspice;
  const NgspiceStatus STATUS = ngspice.loadNetlistFromString(NETLIST);
  if (STATUS == NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE) {
    return -1.0;
  }
  EXPECT_EQ(STATUS, NgspiceStatus::OK);
  EXPECT_EQ(ngspice.runTransient(SPAN, STEP), NgspiceStatus::OK);
  std::vector<double> times;
  std::vector<double> theirs;
  EXPECT_EQ(ngspice.getNodeWaveform("x", times, theirs), NgspiceStatus::OK);
  if (times.size() < 2) {
    ADD_FAILURE() << "ngspice gave no waveform";
    return 0.0;
  }

  // The end's node: the resistor's current into it, the junction's from the bulk and the
  // overlap's from the gate sum to nothing. Over a step by backward Euler, with Q the
  // junction's charge at the bulk's voltage above the end's:
  //   STEP (source - v) / OHMS + SIGN (Q(-SIGN v) - Q(-SIGN v0)) - OVERLAP (v - v0) = 0.
  double worst = 0.0;
  double v = 0.0;
  std::size_t at = 1;
  const auto STEPS = static_cast<std::size_t>(std::llround(SPAN / STEP));
  for (std::size_t step = 1; step <= STEPS; ++step) {
    const double TIME = static_cast<double>(step) * STEP;
    const double SOURCE = SIGN * sourceAt(TIME);
    const double BEFORE = v;
    const double HELD_BEFORE = depletionCharge(-SIGN * BEFORE, junction, charge).coulombs;
    for (int iteration = 0; iteration < 50; ++iteration) {
      const auto HELD = depletionCharge(-SIGN * v, junction, charge);
      const double RESIDUAL = STEP * (SOURCE - v) / OHMS + SIGN * (HELD.coulombs - HELD_BEFORE) -
                              OVERLAP * (v - BEFORE);
      const double MOVE = RESIDUAL / (STEP / OHMS + HELD.farads + OVERLAP);
      v += MOVE;
      if (std::abs(MOVE) < 1.0e-13) {
        break;
      }
    }
    while (at + 1 < times.size() && times[at] < TIME) {
      ++at;
    }
    const double PART = std::clamp((TIME - times[at - 1]) / (times[at] - times[at - 1]), 0.0, 1.0);
    worst = std::max(worst, std::abs(v - (theirs[at - 1] + PART * (theirs[at] - theirs[at - 1]))));
  }
  // The end came to rest forward of the limit, where the capacitance is the straight line.
  EXPECT_GT(SIGN * -v, charge.limit + 0.05);
  return worst;
}

/// Hold one device's two ends, one after the other, to ngspice's.
template <typename Level, typename Device, typename Model>
void compareEnds(const Model& model, const MosfetSpiceInstance& instance, const char* what) {
  for (const bool ON_THE_SOURCE : {false, true}) {
    const double WORST = endInTime<Level, Device, Model>(model, instance, ON_THE_SOURCE);
    if (WORST < 0.0) {
      GTEST_SKIP() << "libngspice not available";
    }
    fmt::print("    {:<44} {:<6} within {:.4f} mV\n", what, ON_THE_SOURCE ? "source" : "drain",
               1e3 * WORST);
    EXPECT_LT(WORST, AGREEMENT) << what << (ON_THE_SOURCE ? ", source" : ", drain");
  }
}

/// The cases every level is taken through.
template <typename Level, typename Device, typename Model> void compareLevel(const char* level) {
  const Model BY_AREA = card<Model>();
  compareEnds<Level, Device, Model>(BY_AREA, instanceAt(300.15),
                                    fmt::format("{}, by area and perimeter", level).c_str());
  compareEnds<Level, Device, Model>(BY_AREA, instanceAt(358.15),
                                    fmt::format("{}, at 85 C", level).c_str());

  Model measuredWarm = BY_AREA;
  measuredWarm.tnom = 323.15;
  compareEnds<Level, Device, Model>(measuredWarm, instanceAt(253.15),
                                    fmt::format("{}, measured at 50 C, at -20 C", level).c_str());

  Model given = BY_AREA;
  given.charge.cbd = 5.0e-14;
  given.charge.cbs = 3.0e-14;
  given.charge.mj = 0.5;
  given.charge.mjsw = 0.5;
  given.charge.fc = 0.3;
  compareEnds<Level, Device, Model>(given, instanceAt(300.15),
                                    fmt::format("{}, CBD and CBS given, FC 0.3", level).c_str());

  Model pChannel = BY_AREA;
  pChannel.pChannel = true;
  pChannel.vto = -0.8;
  compareEnds<Level, Device, Model>(pChannel, instanceAt(358.15),
                                    fmt::format("{}, P-channel at 85 C", level).c_str());
}

} // namespace

/**
 * @test A LEVEL=2 device's two ends in time: junctions by area and perimeter at 27 C and at
 *       85 C, a card measured at 50 C on a device at -20 C, bottoms given as CBD and CBS
 *       with gradings of a half and an FC of 0.3, and a P-channel device.
 */
TEST(MosfetChargeVerification, Level2EndsFollowNgspiceInTime) {
  compareLevel<MosfetLevel2, MosfetLevel2Device, MosfetLevel2Model>("Level 2");
}

/** @test The same for a LEVEL=3 device. */
TEST(MosfetChargeVerification, Level3EndsFollowNgspiceInTime) {
  compareLevel<MosfetLevel3, MosfetLevel3Device, MosfetLevel3Model>("Level 3");
}
