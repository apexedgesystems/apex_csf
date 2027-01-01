#ifndef APEX_MOSFETLEVELVERIFICATION_HPP
#define APEX_MOSFETLEVELVERIFICATION_HPP
/**
 * @file MosfetLevelVerification.hpp
 * @brief What the development tests of the SPICE-level MOSFET models share:
 *        the bias grid, the one-transistor ngspice circuit and the comparison
 *        of a model with ngspice's device over the grid.
 *
 * Each point is one ngspice operating point of a single transistor whose
 * drain, gate and bulk are held by sources, the source grounded. ngspice's
 * convergence tolerances are tightened so the comparison is of the two
 * models, not of ngspice's default 1e-3 relative tolerance. Compared at each
 * point: the drain current, the three derivatives of the channel current,
 * the turn-on and saturation voltages and the two junction currents, each as
 * ngspice reports it for the device.
 *
 * What is compared is evaluate()'s result as it returns it: at the terminal
 * voltages ngspice's load holds the device at, which at some biases are a
 * few representable values off the bias's (up to 123 on this grid), and
 * there at the bias's own as well.
 *
 * The grid crosses both body-bias signs, cut-off, weak and strong inversion,
 * the linear region, saturation, a channel with no voltage across it and a
 * reversed channel.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"

#include <fmt/core.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace sim::electronics::algorithms::spice::ngspice::verification {

using devices::nonlinear::MosfetSpiceInstance;

/// Relative agreement required of every compared quantity.
constexpr double REL_TOL = 1e-9;

/// Absolute agreement allowed besides, for a current (A) or a derivative (S)
/// that is numerically zero.
constexpr double ABS_TOL = 1e-18;

/// Absolute agreement allowed besides for the turn-on and saturation voltages
/// (V). Both are sums of terms of the order of a volt, so a value that should
/// be zero is the rounding of those terms.
constexpr double VOLTAGE_ABS_TOL = 1e-12;

/// Voltages of the device with its channel type taken out: an N-channel
/// device's own, a P-channel device's reversed.
struct Bias {
  double vgs;
  double vds;
  double vbs;
};

/// One bias at which a card's `gmbs`, evaluated at the bias's own voltages, is held to
/// a tolerance of its own in place of REL_TOL. It is for a bias where ngspice holds
/// the device on the other side of zero at the drain end and the level's body-bias
/// expression changes there; it applies at that bias alone, and only where the two
/// are in fact on opposite sides.
struct GmbsAllowance {
  Bias at;         ///< The bias it applies at.
  double relative; ///< Agreement required there, relative to ngspice's value.
};

/// What ngspice reports for the device at one bias.
struct Reference {
  double id;
  double gm;
  double gds;
  double gmbs;
  double von;
  double vdsat;
  double ibd;
  double ibs;
};

/// Scales below which a difference is not reported as a fraction of the
/// value: 1 pA, 1 pS and 1 mV.
constexpr double REPORT_FLOOR = 1e-12;
constexpr double VOLTAGE_REPORT_FLOOR = 1e-3;

/// Largest difference seen in one quantity, relative to the larger of the two
/// values and at least to the quantity's floor.
struct Worst {
  double relative = 0.0;

  void take(double ours, double theirs, double floor) {
    const double SCALE = std::max({std::abs(ours), std::abs(theirs), floor});
    relative = std::max(relative, std::abs(ours - theirs) / SCALE);
  }
};

/// The grid: 4 body biases x 8 gate voltages x 10 drain voltages. The 10 mV
/// drain voltage is below the saturation voltage of a channel in weak
/// inversion, a few thermal voltages.
inline std::vector<Bias> grid() {
  std::vector<Bias> points;
  for (const double VBS : {0.0, -1.0, -3.0, 0.3}) {
    for (const double VGS : {0.0, 0.4, 0.8, 1.0, 1.5, 2.0, 3.0, 5.0}) {
      for (const double VDS : {-2.0, -0.5, 0.0, 0.01, 0.05, 0.2, 0.5, 1.0, 2.0, 5.0}) {
        points.push_back({VGS, VDS, VBS});
      }
    }
  }
  return points;
}

/// The drain and bulk voltages ngspice's load evaluates the device at for a bias.
///
/// Its step limiter takes the drain voltage as vgs - (vgs - vds) in floating point,
/// which at some biases is off vds by the rounding of the two subtractions (1 to 123
/// representable values on this grid), and for a channel biased the other way takes
/// the bulk-source voltage as the bulk-drain voltage plus that drain voltage.
struct Held {
  double vds;
  double vbs;

  /// Whether these are the bias's own voltages.
  [[nodiscard]] bool isThe(const Bias& bias) const noexcept {
    return vds == bias.vds && vbs == bias.vbs;
  }
};

inline Held ngspiceHolds(const Bias& bias) {
  const double VDS = bias.vgs - (bias.vgs - bias.vds);
  return {VDS, VDS < 0.0 ? (bias.vbs - bias.vds) + VDS : bias.vbs};
}

/// The bulk's voltage above the channel's acting drain end (V). A level's body-bias
/// expression at that end is one at zero and below and another above.
inline double bulkAboveDrainEnd(double vds, double vbs) noexcept {
  return vds < 0.0 ? vbs : vbs - vds;
}

/// ngspice's operating point of the one-transistor circuit at a bias.
///
/// @param pChannel The device is a PMOS.
/// @param parameters The .model parameter list, LEVEL included.
inline bool ngspiceAt(NgspiceWrapper& ngspice, bool pChannel, const std::string& parameters,
                      const MosfetSpiceInstance& instance, const Bias& bias, Reference& reference) {
  const double SIGN = pChannel ? -1.0 : 1.0;
  std::string geometry =
      fmt::format("W={:.17g} L={:.17g} M={:.17g}", instance.w, instance.l, instance.m);
  if (instance.ad != 0.0) {
    geometry += fmt::format(" AD={:.17g}", instance.ad);
  }
  if (instance.as != 0.0) {
    geometry += fmt::format(" AS={:.17g}", instance.as);
  }
  const std::string NETLIST = fmt::format(
      "mosfet level comparison\n"
      "M1 d g 0 b NM {}\n"
      "Vd d 0 DC {:.17g}\n"
      "Vg g 0 DC {:.17g}\n"
      "Vb b 0 DC {:.17g}\n"
      ".model NM {} ({})\n"
      ".options temp={:.17g} reltol=1e-12 abstol=1e-20 vntol=1e-14\n"
      ".save all @m1[id] @m1[gm] @m1[gds] @m1[gmbs] @m1[von] @m1[vdsat] @m1[ibd] @m1[ibs]\n"
      ".end\n",
      geometry, SIGN * bias.vds, SIGN * bias.vgs, SIGN * bias.vbs, pChannel ? "PMOS" : "NMOS",
      parameters, instance.temp - 273.15);

  ngspice.clear();
  if (ngspice.loadNetlistFromString(NETLIST) != NgspiceStatus::OK ||
      ngspice.runDcOperatingPoint() != NgspiceStatus::OK) {
    return false;
  }
  const auto READ = [&ngspice](const char* name, double& value) {
    return ngspice.getNodeVoltage(name, value) == NgspiceStatus::OK;
  };
  return READ("@m1[id]", reference.id) && READ("@m1[gm]", reference.gm) &&
         READ("@m1[gds]", reference.gds) && READ("@m1[gmbs]", reference.gmbs) &&
         READ("@m1[von]", reference.von) && READ("@m1[vdsat]", reference.vdsat) &&
         READ("@m1[ibd]", reference.ibd) && READ("@m1[ibs]", reference.ibs);
}

/**
 * @brief Hold one card of a level against ngspice over the grid.
 *
 * @tparam Level The model: its `prepare()`, `evaluate()` and `channel()`.
 * @tparam Device The model's prepared device.
 * @param card The model's `.model` card.
 * @param parameters The same card as a .model parameter list, LEVEL included.
 * @param instance Geometry and temperature of the transistor.
 * @param allowance The one bias, if any, at which this card's `gmbs` at the bias's
 *                  own voltages is held to another tolerance. Everything else, at
 *                  every bias of every card, is held to REL_TOL.
 */
template <typename Level, typename Device, typename Model>
void compareCard(const Model& card, const std::string& parameters,
                 const MosfetSpiceInstance& instance,
                 const std::optional<GmbsAllowance>& allowance = std::nullopt) {
  ASSERT_TRUE(NgspiceWrapper::isLibngspiceAvailable()) << "libngspice not available";
  NgspiceWrapper ngspice;

  Device device;
  ASSERT_TRUE(Level::prepare(card, instance, device));
  const double SIGN = device.sign;

  Worst id;
  Worst gm;
  Worst gds;
  Worst gmbs;
  Worst von;
  Worst vdsat;
  Worst junctions;
  Worst gmbsAllowed;
  int points = 0;
  int conducting = 0;
  int moved = 0;
  int across = 0;
  int allowed = 0;
  for (const Bias& bias : grid()) {
    SCOPED_TRACE(testing::Message()
                 << "vgs = " << bias.vgs << ", vds = " << bias.vds << ", vbs = " << bias.vbs);
    Reference reference{};
    ASSERT_TRUE(ngspiceAt(ngspice, card.pChannel, parameters, instance, bias, reference))
        << "ngspice gave no answer";
    ++points;
    if (std::abs(reference.id) > 1e-9) {
      ++conducting;
    }

    // The device as evaluate() gives it at the voltages ngspice holds it at. ngspice
    // reports it in the N-channel frame: its drain current is the channel's, signed
    // by its direction, less the drain junction's.
    const Held HELD = ngspiceHolds(bias);
    const auto OURS =
        Level::evaluate(SIGN * HELD.vds, SIGN * bias.vgs, 0.0, SIGN * HELD.vbs, device);
    const double OUR_ID = (OURS.reversed ? -OURS.channel.id : OURS.channel.id) - OURS.ibd;
    const auto COMPARE = [](Worst& worst, double value, double expected, const char* what) {
      EXPECT_NEAR(value, expected, REL_TOL * std::abs(expected) + ABS_TOL) << what;
      worst.take(value, expected, REPORT_FLOOR);
    };
    const auto COMPARE_VOLTAGE = [](Worst& worst, double value, double expected, const char* what) {
      EXPECT_NEAR(value, expected, REL_TOL * std::abs(expected) + VOLTAGE_ABS_TOL) << what;
      worst.take(value, expected, VOLTAGE_REPORT_FLOOR);
    };
    COMPARE(id, OUR_ID, reference.id, "id");
    COMPARE(gm, OURS.channel.gm, reference.gm, "gm");
    COMPARE(gds, OURS.channel.gds, reference.gds, "gds");
    COMPARE(gmbs, OURS.channel.gmbs, reference.gmbs, "gmbs");
    COMPARE_VOLTAGE(von, SIGN * OURS.channel.von, reference.von, "von");
    COMPARE_VOLTAGE(vdsat, SIGN * OURS.channel.vdsat, reference.vdsat, "vdsat");
    COMPARE(junctions, OURS.ibd, reference.ibd, "ibd");
    COMPARE(junctions, OURS.ibs, reference.ibs, "ibs");

    // At the bias's own voltages, where ngspice holds the device at others: the same
    // to the same tolerance, but for gmbs at the one bias the card has an allowance
    // for, where the two are on either side of zero at the drain end.
    if (!HELD.isThe(bias)) {
      SCOPED_TRACE("at the bias's own voltages");
      ++moved;
      const auto AT =
          Level::evaluate(SIGN * bias.vds, SIGN * bias.vgs, 0.0, SIGN * bias.vbs, device);
      const double ID = (AT.reversed ? -AT.channel.id : AT.channel.id) - AT.ibd;
      COMPARE(id, ID, reference.id, "id");
      COMPARE(gm, AT.channel.gm, reference.gm, "gm");
      COMPARE(gds, AT.channel.gds, reference.gds, "gds");
      const bool ACROSS = (bulkAboveDrainEnd(bias.vds, bias.vbs) <= 0.0) !=
                          (bulkAboveDrainEnd(HELD.vds, HELD.vbs) <= 0.0);
      if (ACROSS) {
        ++across;
      }
      if (ACROSS && allowance && allowance->at.vgs == bias.vgs && allowance->at.vds == bias.vds &&
          allowance->at.vbs == bias.vbs) {
        ++allowed;
        EXPECT_NEAR(AT.channel.gmbs, reference.gmbs,
                    allowance->relative * std::abs(reference.gmbs) + ABS_TOL)
            << "gmbs across zero, at the card's allowance";
        gmbsAllowed.take(AT.channel.gmbs, reference.gmbs, REPORT_FLOOR);
      } else {
        COMPARE(gmbs, AT.channel.gmbs, reference.gmbs, "gmbs");
      }
      COMPARE_VOLTAGE(von, SIGN * AT.channel.von, reference.von, "von");
      COMPARE_VOLTAGE(vdsat, SIGN * AT.channel.vdsat, reference.vdsat, "vdsat");
      COMPARE(junctions, AT.ibd, reference.ibd, "ibd");
      COMPARE(junctions, AT.ibs, reference.ibs, "ibs");
    }
  }

  fmt::print(".model NM {} ({})  W={} L={} M={} at {:.2f} C\n", card.pChannel ? "PMOS" : "NMOS",
             parameters, instance.w, instance.l, instance.m, instance.temp - 273.15);
  fmt::print("  {} points, {} above 1 nA; worst relative difference: id {:.1e}, gm {:.1e}, "
             "gds {:.1e}, gmbs {:.1e}, von {:.1e}, vdsat {:.1e}, junctions {:.1e}\n",
             points, conducting, id.relative, gm.relative, gds.relative, gmbs.relative,
             von.relative, vdsat.relative, junctions.relative);
  fmt::print("  {} of them held by ngspice at other voltages than the bias's, {} across zero "
             "at the drain end\n",
             moved, across);
  if (allowance) {
    fmt::print("  gmbs at the bias's own voltages held to {:.1e} at {} bias (vgs = {}, vds = {}, "
               "vbs = {}); it differs there by {:.1e}\n",
               allowance->relative, allowed, allowance->at.vgs, allowance->at.vds,
               allowance->at.vbs, gmbsAllowed.relative);
  }
}

} // namespace sim::electronics::algorithms::spice::ngspice::verification

#endif // APEX_MOSFETLEVELVERIFICATION_HPP
