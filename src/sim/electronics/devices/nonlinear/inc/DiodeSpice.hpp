#ifndef APEX_DIODESPICE_HPP
#define APEX_DIODESPICE_HPP
/**
 * @file DiodeSpice.hpp
 * @brief SPICE's diode, held to ngspice's device.
 *
 * The junction of a `.model D` card (DiodeSpiceModel.hpp) at an area and a
 * temperature:
 *
 * - forward and just below zero, down to -3 N vt: `IS (exp(v / (N vt)) - 1)`;
 * - reverse: `-IS (1 + (3 N vt / (e v))^3)`, which meets the forward branch
 *   at -3 N vt and tends to -IS;
 * - beyond the breakdown voltage, when the card gives one:
 *   `-IS exp(-(BV' + v) / (NBV vt))`, with BV' set by SPICE's matching of
 *   IBV at BV;
 * - the knee currents IKF and IKR, which bend the current toward its square
 *   root at high injection;
 * - a conductance `gmin` across the junction, as SPICE keeps across every
 *   junction;
 * - charge: the depletion charge of a graded junction, continued along a
 *   straight capacitance above FC VJ, and the diffusion charge TT times the
 *   current;
 * - the series resistance RS, between the anode and a node of the device's
 *   own that the junction's other side is on.
 *
 * IS, 1/RS, CJO and the knee currents scale with the area; IBV does not.
 * An IS below 1e-28 A is taken as 1e-28 A.
 * IS, VJ and CJO move with temperature as SPICE moves them.
 *
 * What the card leaves out is not modelled (DiodeSpiceModel.hpp lists it).
 *
 * The device is prepared once (`prepare()`), then evaluated at each junction
 * voltage. Above an exponent of 80 an exponential is continued along its
 * tangent, so a voltage a solve passes through gives finite values;
 * ngspice's own overflows there.
 *
 * RT-safety: RT-safe (static functions, no allocations). `prepare()` runs a
 * bounded loop of at most 25 passes when the card has a breakdown voltage.
 * Thread-safety: Safe (stateless, pure functions).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpiceModel.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/Junction.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sim::electronics::devices::nonlinear {

using algorithms::mna::MnaSystem;
using algorithms::mna::NetID;

/// What a card does not say of one diode.
struct DiodeSpiceInstance {
  double area = 1.0;    ///< AREA: the device's size as a multiple of the card's.
  double temp = 300.15; ///< Device temperature (K).
};

/**
 * @brief One diode ready to evaluate: what `prepare()` computes from a card
 *        and an instance and `evaluate()` reads.
 */
struct DiodeSpiceDevice {
  double saturation = 0.0;     ///< IS at temperature times AREA (A).
  double vt = 0.0;             ///< Thermal voltage at the device temperature (V).
  double vte = 0.0;            ///< N vt (V).
  double vteBreakdown = 0.0;   ///< NBV vt (V).
  double vCritical = 0.0;      ///< Voltage above which a step up the exponential is limited.
  double breakdownVolts = 0.0; ///< BV': the breakdown branch holds below its negative (V).
  bool breakdown = false;      ///< The card gives a breakdown voltage.
  double seriesSiemens = 0.0;  ///< AREA / RS (S); 0 without a series resistance.
  double capacitance = 0.0;    ///< CJO at temperature times AREA (F).
  double potential = 0.0;      ///< VJ at temperature (V).
  double grading = 0.0;        ///< M, at most 0.9.
  double straightFrom = 0.0;   ///< FC VJ: the depletion capacitance is straight above it (V).
  double f1 = 0.0;             ///< Depletion charge at FC VJ, per farad of CJO (V).
  double f2 = 0.0;             ///< (1 - FC)^(1 + M).
  double f3 = 0.0;             ///< 1 - FC (1 + M).
  double transitTime = 0.0;    ///< TT (s).
  double forwardKnee = 0.0;    ///< IKF times AREA (A); 0 = none.
  double reverseKnee = 0.0;    ///< IKR times AREA (A); 0 = none.
};

/// The junction's current and its slope at a junction voltage.
struct DiodeSpicePoint {
  double current = 0.0;     ///< Anode to cathode through the junction (A), gmin's share included.
  double conductance = 0.0; ///< Its derivative by the junction voltage (S).
};

/// The charge the junction stores at a junction voltage.
struct DiodeSpiceCharge {
  double coulombs = 0.0; ///< Depletion and diffusion charge (C).
  double farads = 0.0;   ///< Its derivative by the junction voltage (F).
};

/**
 * @brief SPICE's diode.
 *
 * Usage:
 * @code
 * DiodeSpiceModel card;
 * card.is = 2.5e-9;
 * card.n = 1.8;
 * card.rs = 0.6;
 * card.bv = 75.0;
 * card.cjo = 4e-12;
 *
 * DiodeSpiceDevice device;
 * if (!DiodeSpice::prepare(card, {}, device)) {
 *   // the card or the instance is refused
 * }
 *
 * // At a Newton iterate: the junction's voltage, inner node to cathode.
 * const double VD = DiodeSpice::limit(proposed, previous, device);
 * const auto AT = DiodeSpice::evaluate(VD, device);
 * DiodeSpice::stamp(mna, anodeNet, innerNet, cathodeNet, VD, AT, device);
 * @endcode
 */
struct DiodeSpice : private MosfetSpicePhysics {
  /// SPICE's GMIN: the conductance it keeps across every junction (S).
  static constexpr double DEFAULT_GMIN = 1e-12;

  /// Largest grading coefficient the model takes: a larger one is taken as this.
  static constexpr double GRADING_MAX = 0.9;

  /// Least saturation current of a card (A): a smaller IS is taken as this.
  static constexpr double SATURATION_FLOOR = 1e-28;

  /// A knee current below this is taken as none (A).
  static constexpr double KNEE_FLOOR = 1e-28;

  /// How closely the breakdown branch is made to carry IBV at BV, as a
  /// fraction of IBV: SPICE's default relative tolerance.
  static constexpr double BREAKDOWN_MATCH = 1e-3;

  /// Passes the matching of the breakdown branch may take.
  static constexpr int BREAKDOWN_PASSES = 25;

  /**
   * @brief Prepare one diode from a card and its instance values.
   *
   * @param model The `.model` card.
   * @param instance Area and temperature.
   * @param device Receives the prepared device; left as it was when refused.
   * @return false when the card or the instance cannot be a diode: a
   *         temperature that is not above zero; IS, N, IBV, NBV, VJ or the
   *         area not above zero; BV given and not above zero; RS, CJO or TT
   *         below zero; FC outside [0, 1); a value that is not a number; or
   *         a junction potential that the temperature laws leave at or below
   *         zero.
   * @note RT-safe.
   */
  [[nodiscard]] static bool prepare(const DiodeSpiceModel& model,
                                    const DiodeSpiceInstance& instance,
                                    DiodeSpiceDevice& device) noexcept {
    const auto POSITIVE = [](double x) { return x > 0.0 && std::isfinite(x); };
    const auto NOT_NEGATIVE = [](double x) { return x >= 0.0 && std::isfinite(x); };
    const double T = instance.temp;
    const double TNOM = model.tnom;
    if (!isTemperature(T) || !isTemperature(TNOM)) {
      return false;
    }
    const double NBV = model.nbv.value_or(model.n);
    if (!POSITIVE(model.is) || !POSITIVE(model.n) || !NOT_NEGATIVE(model.rs) ||
        (model.bv.has_value() && !POSITIVE(*model.bv)) || !POSITIVE(model.ibv) || !POSITIVE(NBV) ||
        !NOT_NEGATIVE(model.cjo) || !POSITIVE(model.vj) || !(model.fc >= 0.0 && model.fc < 1.0) ||
        !std::isfinite(model.m) || !NOT_NEGATIVE(model.tt) || !std::isfinite(model.eg) ||
        !std::isfinite(model.xti) || !POSITIVE(instance.area) ||
        (model.ikf.has_value() && !std::isfinite(*model.ikf)) ||
        (model.ikr.has_value() && !std::isfinite(*model.ikr))) {
      return false;
    }

    DiodeSpiceDevice d;
    d.vt = BOLTZMANN_OVER_CHARGE * T;
    d.vte = model.n * d.vt;
    d.vteBreakdown = NBV * d.vt;
    d.grading = std::min(model.m, GRADING_MAX);

    // The junction potential and capacitance, from the nominal temperature to the
    // reference one and from there to the device's.
    const double FACT2 = T / REFERENCE_KELVIN;
    const double PBFACT = potentialTerm(T, gap(T));
    const double FACT1 = TNOM / REFERENCE_KELVIN;
    const double PBFACT1 = potentialTerm(TNOM, gap(TNOM));
    const double PBO = (model.vj - PBFACT1) / FACT1;
    const double GMA_OLD = (model.vj - PBO) / PBO;
    d.capacitance =
        model.cjo * instance.area /
        (1.0 + d.grading * (CAPACITANCE_PER_KELVIN * (TNOM - REFERENCE_KELVIN) - GMA_OLD));
    d.potential = PBFACT + FACT2 * PBO;
    const double GMA_NEW = (d.potential - PBO) / PBO;
    d.capacitance *= 1.0 + d.grading * (CAPACITANCE_PER_KELVIN * (T - REFERENCE_KELVIN) - GMA_NEW);
    if (!POSITIVE(d.potential) || !NOT_NEGATIVE(d.capacitance)) {
      return false;
    }

    // The saturation current at temperature.
    const double RATIO = T / TNOM;
    d.saturation =
        std::max(model.is, SATURATION_FLOOR) * instance.area *
        std::exp((RATIO - 1.0) * model.eg / d.vte + model.xti / model.n * std::log(RATIO));
    if (!POSITIVE(d.saturation)) {
      return false;
    }

    // The straight continuation of the depletion capacitance above FC VJ.
    const double XFC = std::log(1.0 - model.fc);
    d.f1 = d.potential * (1.0 - std::exp((1.0 - d.grading) * XFC)) / (1.0 - d.grading);
    d.straightFrom = model.fc * d.potential;
    d.vCritical = d.vte * std::log(d.vte / (std::numbers::sqrt2 * d.saturation));
    // A junction potential above 1 / FC is taken as 1 / FC.
    if (d.straightFrom > 1.0) {
      d.potential = 1.0 / model.fc;
      d.straightFrom = model.fc * d.potential;
    }
    d.f2 = std::exp((1.0 + d.grading) * XFC);
    d.f3 = 1.0 - model.fc * (1.0 + d.grading);

    // BV' of the breakdown branch -IS exp(-(BV' + v) / (NBV vt)) is where
    // IS (exp((BV - BV') / (NBV vt)) - 1 + BV' / vt) is IBV, found by fixed-point passes.
    // An IBV below IS BV / vt leaves BV' = BV.
    if (model.bv.has_value()) {
      const double BV = *model.bv;
      const double IBV = model.ibv;
      double matched = BV;
      if (IBV >= d.saturation * BV / d.vt) {
        const double TOLERANCE = BREAKDOWN_MATCH * IBV;
        matched = BV - d.vteBreakdown * std::log(1.0 + IBV / d.saturation);
        for (int pass = 0; pass < BREAKDOWN_PASSES; ++pass) {
          matched = BV - d.vteBreakdown * std::log(IBV / d.saturation + 1.0 - matched / d.vt);
          const double CARRIED =
              d.saturation * (std::exp((BV - matched) / d.vteBreakdown) - 1.0 + matched / d.vt);
          if (std::abs(CARRIED - IBV) <= TOLERANCE) {
            break;
          }
        }
      }
      if (!std::isfinite(matched)) {
        return false;
      }
      d.breakdownVolts = matched;
      d.breakdown = true;
    }

    d.transitTime = model.tt;
    d.seriesSiemens = model.rs > 0.0 ? (1.0 / model.rs) * instance.area : 0.0;
    d.forwardKnee = model.ikf.value_or(0.0) >= KNEE_FLOOR ? *model.ikf * instance.area : 0.0;
    d.reverseKnee = model.ikr.value_or(0.0) >= KNEE_FLOOR ? *model.ikr * instance.area : 0.0;
    device = d;
    return true;
  }

  /**
   * @brief The junction's current and conductance at a junction voltage.
   *
   * @param vd Junction voltage: the inner node above the cathode (V).
   * @param device A device from prepare().
   * @param gmin Conductance kept across the junction (S).
   * @note RT-safe.
   */
  [[nodiscard]] static DiodeSpicePoint evaluate(double vd, const DiodeSpiceDevice& device,
                                                double gmin = DEFAULT_GMIN) noexcept {
    const bool FORWARD = vd >= -3.0 * device.vte;
    double cd = 0.0;
    double gd = 0.0;
    if (FORWARD) {
      const Junction::Exponential E = Junction::exponential(vd / device.vte);
      cd = device.saturation * (E.value - 1.0);
      gd = device.saturation * E.slope / device.vte;
    } else if (!device.breakdown || vd >= -device.breakdownVolts) {
      double arg = 3.0 * device.vte / (vd * std::numbers::e);
      arg = arg * arg * arg;
      cd = -device.saturation * (1.0 + arg);
      gd = device.saturation * 3.0 * arg / vd;
    } else {
      const Junction::Exponential E =
          Junction::exponential(-(device.breakdownVolts + vd) / device.vteBreakdown);
      cd = -device.saturation * E.value;
      gd = device.saturation * E.slope / device.vteBreakdown;
    }

    // High injection: the current bends toward the square root of what it would be.
    if (FORWARD && device.forwardKnee > 0.0 && cd > KNEE_FROM) {
      const double IKF = device.forwardKnee;
      const double ROOT = std::sqrt(cd / IKF);
      gd = ((1.0 + ROOT) * gd - cd * gd / (2.0 * ROOT * IKF)) / (1.0 + 2.0 * ROOT + cd / IKF);
      cd = cd / (1.0 + ROOT);
    } else if (!FORWARD && device.reverseKnee > 0.0 && cd < -KNEE_FROM) {
      const double IKR = device.reverseKnee;
      const double ROOT = std::sqrt(cd / (-IKR));
      gd = ((1.0 + ROOT) * gd + cd * gd / (2.0 * ROOT * IKR)) / (1.0 + 2.0 * ROOT - cd / IKR);
      cd = cd / (1.0 + ROOT);
    }
    return {cd + gmin * vd, gd + gmin};
  }

  /**
   * @brief The charge the junction stores at a junction voltage.
   *
   * @param vd Junction voltage (V).
   * @param at evaluate()'s result at @p vd: the diffusion charge is TT times its current.
   * @param device A device from prepare().
   * @note RT-safe.
   */
  [[nodiscard]] static DiodeSpiceCharge charge(double vd, const DiodeSpicePoint& at,
                                               const DiodeSpiceDevice& device) noexcept {
    const JunctionStored DEPLETION =
        Junction::depletion(vd, {device.potential, device.grading, device.straightFrom, device.f1,
                                 device.f2, device.f3});
    return {device.transitTime * at.current + device.capacitance * DEPLETION.volts,
            device.transitTime * at.conductance + device.capacitance * DEPLETION.ratio};
  }

  /**
   * @brief Limit the change of the junction voltage between two iterations.
   *
   * A step up the forward exponential, or down the breakdown one, that
   * would move the current by many factors of e is taken in current
   * instead: the voltage moves by about the logarithm of the step. A step
   * into reverse bias goes no further than to twice the previous voltage
   * less a volt (to a volt below the previous voltage's negative, from a
   * forward one).
   *
   * @param vNew Junction voltage proposed by the linear solve (V).
   * @param vOld Junction voltage the device was last evaluated at (V).
   * @param device A device from prepare().
   * @return The voltage to evaluate at: @p vNew itself, bit for bit, when
   *         the step is not limited.
   * @note RT-safe.
   */
  [[nodiscard]] static double limit(double vNew, double vOld,
                                    const DiodeSpiceDevice& device) noexcept {
    bool limited = false;
    if (device.breakdown &&
        vNew < std::min(0.0, -device.breakdownVolts + 10.0 * device.vteBreakdown)) {
      // The breakdown exponential, read as a forward one of the voltage past BV'.
      const double PAST =
          Junction::limitStep(-(vNew + device.breakdownVolts), -(vOld + device.breakdownVolts),
                              device.vteBreakdown, device.vCritical, limited);
      return limited ? -(PAST + device.breakdownVolts) : vNew;
    }
    const double LIMITED = Junction::limitStep(vNew, vOld, device.vte, device.vCritical, limited);
    return limited ? LIMITED : vNew;
  }

  /**
   * @brief Stamp the diode linearized at a junction voltage into a dense system.
   *
   * @param mna System to stamp into.
   * @param anodeNet The anode's net.
   * @param innerNet The junction's side of the series resistance: a net of
   *        the device's own when it has one (`seriesSiemens` above zero),
   *        the anode's net when it has none.
   * @param cathodeNet The cathode's net.
   * @param vd Junction voltage the device was evaluated at (V).
   * @param at evaluate()'s result at @p vd.
   * @param device A device from prepare().
   * @note RT-safe: stamps into a pre-allocated matrix and vector.
   */
  static void stamp(MnaSystem& mna, NetID anodeNet, NetID innerNet, NetID cathodeNet, double vd,
                    const DiodeSpicePoint& at, const DiodeSpiceDevice& device) {
    if (device.seriesSiemens > 0.0) {
      mna.addConductance(anodeNet, innerNet, device.seriesSiemens);
    }
    mna.addConductance(innerNet, cathodeNet, at.conductance);
    mna.addCurrent(innerNet, cathodeNet, -(at.current - at.conductance * vd));
  }

private:
  /// Fall of a junction capacitance's reference per kelvin (1/K).
  static constexpr double CAPACITANCE_PER_KELVIN = 400e-6;

  /// A current has a knee only above this magnitude (A).
  static constexpr double KNEE_FROM = 1.0e-18;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_DIODESPICE_HPP
