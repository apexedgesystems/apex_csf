#ifndef APEX_JFETSPICE_HPP
#define APEX_JFETSPICE_HPP
/**
 * @file JfetSpice.hpp
 * @brief SPICE's junction field-effect transistor, held to ngspice's device.
 *
 * The transistor of a `.model NJF` or `PJF` card (JfetSpiceModel.hpp) at an
 * area and a temperature. With `vgst` the gate's voltage above the
 * threshold at the end of the channel that acts as the source, `vds` the
 * voltage along the channel, and `bFac = (1 - B) / (PB - VTO)`:
 *
 * - cut off at `vgst <= 0`: no channel current;
 * - saturated at `vgst < vds`:
 *   `BETA (1 + LAMBDA vds) vgst^2 (B + bFac vgst)`;
 * - linear otherwise:
 *   `BETA (1 + LAMBDA vds) vds (vds (bFac vds - B) + vgst (2 B + 3 bFac (vgst - vds)))`,
 *   which is `BETA (1 + LAMBDA vds) vds (2 vgst - vds)` at B = 1;
 * - with the drain below the source the channel's two ends change places;
 * - each gate junction's current: `IS (exp(v / vt) - 1)` down to -3 vt and
 *   `-IS (1 + (3 vt / (e v))^3)` below, with a conductance `gmin` across it;
 * - charge: each gate junction's depletion charge at a grading of one half,
 *   continued along a straight capacitance above FC PB;
 * - the drain and source resistances RD and RS, each between its terminal
 *   and a node of the device's own.
 *
 * BETA, IS, CGS, CGD, 1/RD and 1/RS scale with the area. VTO, BETA, IS, PB
 * and the capacitances move with temperature as SPICE moves them; `bFac` is
 * of the card's own PB and VTO at any temperature.
 *
 * What the card leaves out is not modelled (JfetSpiceModel.hpp lists it).
 *
 * The device is prepared once (`prepare()`), then evaluated at each pair of
 * gate junction voltages. Above an exponent of 80 a junction's exponential
 * is continued along its tangent, so a voltage a solve passes through gives
 * finite values; ngspice's own overflows there.
 *
 * RT-safety: RT-safe (static functions, no allocations).
 * Thread-safety: Safe (stateless, pure functions).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/JfetSpiceModel.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/Junction.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sim::electronics::devices::nonlinear {

using algorithms::mna::MnaSystem;
using algorithms::mna::NetID;

/// What a card does not say of one transistor.
struct JfetSpiceInstance {
  double area = 1.0;    ///< AREA: the device's size as a multiple of the card's.
  double temp = 300.15; ///< Device temperature (K).
};

/**
 * @brief One transistor ready to evaluate: what `prepare()` computes from a
 *        card and an instance and `evaluate()` reads.
 */
struct JfetSpiceDevice {
  double sign = 1.0;           ///< +1 for an N-channel device, -1 for a P-channel one.
  double beta = 0.0;           ///< BETA at temperature times AREA (A/V^2).
  double threshold = 0.0;      ///< VTO at temperature (V).
  double lambda = 0.0;         ///< LAMBDA (1/V).
  double b = 1.0;              ///< B.
  double bFac = 0.0;           ///< (1 - B) / (PB - VTO), of the card's values (1/V).
  double saturation = 0.0;     ///< IS at temperature times AREA (A).
  double vt = 0.0;             ///< Thermal voltage at the device temperature (V).
  double vCritical = 0.0;      ///< Voltage above which a step up a junction is limited.
  double drainSiemens = 0.0;   ///< AREA / RD (S); 0 without a drain resistance.
  double sourceSiemens = 0.0;  ///< AREA / RS (S); 0 without a source resistance.
  double capacitanceGs = 0.0;  ///< CGS at temperature times AREA (F).
  double capacitanceGd = 0.0;  ///< CGD at temperature times AREA (F).
  JunctionDepletion depletion; ///< The gate junctions' shape at temperature.
};

/// The transistor's currents and their slopes at a pair of gate junction
/// voltages, in the device's own sense: an N-channel device's as they are, a
/// P-channel one's with every voltage and current reversed.
struct JfetSpicePoint {
  double channelCurrent = 0.0;    ///< Along the channel, inner drain to inner source (A).
  double gateSourceCurrent = 0.0; ///< Through the gate-source junction (A), gmin's included.
  double gateDrainCurrent = 0.0;  ///< Through the gate-drain junction (A), gmin's included.
  double gm = 0.0;                ///< Channel current by vgs at a fixed vds (S).
  double gds = 0.0;               ///< Channel current by vds at a fixed vgs (S).
  double ggs = 0.0;               ///< Gate-source junction current by vgs (S).
  double ggd = 0.0;               ///< Gate-drain junction current by vgd (S).
};

/// The charges the two gate junctions store.
struct JfetSpiceCharge {
  double gs = 0.0;       ///< Gate-source junction (C).
  double gsFarads = 0.0; ///< Its derivative by vgs (F).
  double gd = 0.0;       ///< Gate-drain junction (C).
  double gdFarads = 0.0; ///< Its derivative by vgd (F).
};

/// A pair of gate junction voltages to evaluate at.
struct JfetSpiceVoltages {
  double vgs = 0.0;
  double vgd = 0.0;
  bool limited = false; ///< One of the two is not the proposal.
};

/// The nets of one transistor. An inner net is the terminal's own when the
/// device has no resistance there.
struct JfetSpiceNets {
  NetID drain = 0;
  NetID gate = 0;
  NetID source = 0;
  NetID innerDrain = 0;  ///< The channel's side of RD.
  NetID innerSource = 0; ///< The channel's side of RS.
};

/**
 * @brief SPICE's junction field-effect transistor.
 *
 * Usage:
 * @code
 * JfetSpiceModel card;
 * card.vto = -1.4;
 * card.beta = 1.3e-3;
 * card.lambda = 4e-3;
 * card.rd = 12.0;
 * card.rs = 12.0;
 * card.cgs = 4e-12;
 * card.cgd = 2e-12;
 *
 * JfetSpiceDevice device;
 * if (!JfetSpice::prepare(card, {}, device)) {
 *   // the card or the instance is refused
 * }
 *
 * // At a Newton iterate: the gate above each inner net, in the device's sense.
 * const JfetSpiceVoltages V =
 *     JfetSpice::limit(vgsProposed, vgdProposed, vgsPrevious, vgdPrevious, device);
 * const JfetSpicePoint AT = JfetSpice::evaluate(V.vgs, V.vgd, device);
 * JfetSpice::stamp(mna, nets, V.vgs, V.vgd, AT, device);
 * @endcode
 */
struct JfetSpice : private MosfetSpicePhysics {
  /// SPICE's GMIN: the conductance it keeps across every junction (S).
  static constexpr double DEFAULT_GMIN = 1e-12;

  /// Largest FC the model takes: a larger one is taken as this.
  static constexpr double STRAIGHT_FROM_MAX = 0.95;

  /// The gate junctions' grading coefficient.
  static constexpr double GRADING = 0.5;

  /**
   * @brief Prepare one transistor from a card and its instance values.
   *
   * @param model The `.model` card.
   * @param instance Area and temperature.
   * @param device Receives the prepared device; left as it was when refused.
   * @return false when the card or the instance cannot be a transistor: a
   *         temperature that is not above zero; BETA, IS, PB or the area not
   *         above zero; LAMBDA, B, RD, RS, CGS or CGD below zero; FC outside
   *         [0, 1); PB equal to VTO; a value that is not a number; or a
   *         quantity that the temperature laws leave out of range.
   * @note RT-safe.
   */
  [[nodiscard]] static bool prepare(const JfetSpiceModel& model, const JfetSpiceInstance& instance,
                                    JfetSpiceDevice& device) noexcept {
    const auto POSITIVE = [](double x) { return x > 0.0 && std::isfinite(x); };
    const auto NOT_NEGATIVE = [](double x) { return x >= 0.0 && std::isfinite(x); };
    const double T = instance.temp;
    const double TNOM = model.tnom;
    if (!isTemperature(T) || !isTemperature(TNOM)) {
      return false;
    }
    if (!std::isfinite(model.vto) || !POSITIVE(model.beta) || !NOT_NEGATIVE(model.lambda) ||
        !NOT_NEGATIVE(model.b) || !NOT_NEGATIVE(model.rd) || !NOT_NEGATIVE(model.rs) ||
        !POSITIVE(model.is) || !NOT_NEGATIVE(model.cgs) || !NOT_NEGATIVE(model.cgd) ||
        !POSITIVE(model.pb) || !(model.fc >= 0.0 && model.fc < 1.0) || !std::isfinite(model.tcv) ||
        !std::isfinite(model.vtotc.value_or(0.0)) || !std::isfinite(model.bex) ||
        !std::isfinite(model.betatce.value_or(0.0)) || !std::isfinite(model.eg) ||
        !std::isfinite(model.xti.value_or(0.0)) || !POSITIVE(instance.area) ||
        model.pb == model.vto) {
      return false;
    }

    JfetSpiceDevice d;
    d.sign = model.pChannel ? -1.0 : 1.0;
    d.vt = BOLTZMANN_OVER_CHARGE * T;
    d.lambda = model.lambda;
    d.b = model.b;
    d.bFac = (1.0 - model.b) / (model.pb - model.vto);

    // The gate junctions' potential and capacitances at temperature.
    const double FC = std::min(model.fc, STRAIGHT_FROM_MAX);
    d.depletion.grading = GRADING;
    d.capacitanceGs =
        junctionAtTemperature(model.cgs, model.pb, FC, T, TNOM, d.depletion) * instance.area;
    d.capacitanceGd =
        junctionAtTemperature(model.cgd, model.pb, FC, T, TNOM, d.depletion) * instance.area;

    // The gate junctions' saturation current, the threshold and the transconductance.
    const double RATIO = T / TNOM;
    double saturation = model.is * std::exp((RATIO - 1.0) * model.eg / d.vt);
    if (model.xti.has_value()) {
      saturation *= std::pow(RATIO, *model.xti);
    }
    d.vCritical = d.vt * std::log(d.vt / (std::numbers::sqrt2 * saturation));
    d.saturation = saturation * instance.area;
    d.threshold = model.vtotc.has_value() ? model.vto + *model.vtotc * (T - TNOM)
                                          : model.vto - model.tcv * (T - TNOM);
    const double BETA = model.betatce.has_value()
                            ? model.beta * std::pow(1.01, *model.betatce * (T - TNOM))
                            : model.beta * std::pow(RATIO, model.bex);
    d.beta = BETA * instance.area;
    d.drainSiemens = model.rd > 0.0 ? (1.0 / model.rd) * instance.area : 0.0;
    d.sourceSiemens = model.rs > 0.0 ? (1.0 / model.rs) * instance.area : 0.0;

    if (!POSITIVE(d.depletion.potential) || !NOT_NEGATIVE(d.capacitanceGs) ||
        !NOT_NEGATIVE(d.capacitanceGd) || !POSITIVE(d.saturation) || !POSITIVE(d.beta) ||
        !allFinite({d.bFac, d.vCritical, d.threshold, d.drainSiemens, d.sourceSiemens,
                    d.depletion.f1, d.depletion.f2, d.depletion.f3})) {
      return false;
    }
    device = d;
    return true;
  }

  /**
   * @brief The transistor's currents and their slopes at a pair of gate
   *        junction voltages.
   *
   * @param vgs The gate above the inner source, in the device's sense (V).
   * @param vgd The gate above the inner drain, in the device's sense (V).
   * @param device A device from prepare().
   * @param gmin Conductance kept across each gate junction (S).
   * @note RT-safe.
   */
  [[nodiscard]] static JfetSpicePoint evaluate(double vgs, double vgd,
                                               const JfetSpiceDevice& device,
                                               double gmin = DEFAULT_GMIN) noexcept {
    JfetSpicePoint p;
    const Junction::Branch GS = Junction::branch(vgs, device.saturation, device.vt);
    const Junction::Branch GD = Junction::branch(vgd, device.saturation, device.vt);
    p.gateSourceCurrent = GS.current + gmin * vgs;
    p.ggs = GS.conductance + gmin;
    p.gateDrainCurrent = GD.current + gmin * vgd;
    p.ggd = GD.conductance + gmin;

    const double VDS = vgs - vgd;
    const double B = device.b;
    if (VDS >= 0.0) {
      const double VGST = vgs - device.threshold;
      if (VGST <= 0.0) {
        return p;
      }
      const double BETAP = device.beta * (1.0 + device.lambda * VDS);
      if (VGST >= VDS) {
        const double APART = 2.0 * B + 3.0 * device.bFac * (VGST - VDS);
        const double CPART = VDS * (VDS * (device.bFac * VDS - B) + VGST * APART);
        p.channelCurrent = BETAP * CPART;
        p.gm = BETAP * VDS * (APART + 3.0 * device.bFac * VGST);
        p.gds = BETAP * (VGST - VDS) * APART + device.beta * device.lambda * CPART;
      } else {
        const double TAIL = VGST * device.bFac;
        const double CPART = VGST * VGST * (B + TAIL);
        p.channelCurrent = BETAP * CPART;
        p.gm = BETAP * VGST * (2.0 * B + 3.0 * TAIL);
        p.gds = device.lambda * device.beta * CPART;
      }
      return p;
    }
    // The drain below the source: the drain's end of the channel acts as the source.
    // gm and gds stay the slopes by vgs at a fixed vds and by vds at a fixed vgs.
    const double VGDT = vgd - device.threshold;
    if (VGDT <= 0.0) {
      return p;
    }
    const double BETAP = device.beta * (1.0 - device.lambda * VDS);
    if (VGDT + VDS >= 0.0) {
      const double APART = 2.0 * B + 3.0 * device.bFac * (VGDT + VDS);
      const double CPART = VDS * (-VDS * (-device.bFac * VDS - B) + VGDT * APART);
      p.channelCurrent = BETAP * CPART;
      p.gm = BETAP * VDS * (APART + 3.0 * device.bFac * VGDT);
      p.gds = BETAP * (VGDT + VDS) * APART - device.beta * device.lambda * CPART - p.gm;
    } else {
      const double TAIL = VGDT * device.bFac;
      const double CPART = VGDT * VGDT * (B + TAIL);
      p.channelCurrent = -BETAP * CPART;
      p.gm = -BETAP * VGDT * (2.0 * B + 3.0 * TAIL);
      p.gds = device.lambda * device.beta * CPART - p.gm;
    }
    return p;
  }

  /**
   * @brief The charges the two gate junctions store at a pair of voltages.
   *
   * @param vgs The gate above the inner source, in the device's sense (V).
   * @param vgd The gate above the inner drain, in the device's sense (V).
   * @param device A device from prepare().
   * @note RT-safe.
   */
  [[nodiscard]] static JfetSpiceCharge charge(double vgs, double vgd,
                                              const JfetSpiceDevice& device) noexcept {
    const JunctionStored GS = gateJunction(vgs, device.depletion);
    const JunctionStored GD = gateJunction(vgd, device.depletion);
    return {device.capacitanceGs * GS.volts, device.capacitanceGs * GS.ratio,
            device.capacitanceGd * GD.volts, device.capacitanceGd * GD.ratio};
  }

  /**
   * @brief Limit the change of the two gate junction voltages between two iterations.
   *
   * Each junction's step is limited as SPICE limits a junction's
   * (Junction::limitStep), and then as it limits a gate's about the threshold
   * (MosfetLevel1::fetlim).
   *
   * @param vgsNew Gate-source voltage proposed by the linear solve (V).
   * @param vgdNew Gate-drain voltage proposed by the linear solve (V).
   * @param vgsOld Gate-source voltage the device was last evaluated at (V).
   * @param vgdOld Gate-drain voltage the device was last evaluated at (V).
   * @param device A device from prepare().
   * @return The voltages to evaluate at: each proposal itself, bit for bit,
   *         where its step is not limited.
   * @note RT-safe.
   */
  [[nodiscard]] static JfetSpiceVoltages limit(double vgsNew, double vgdNew, double vgsOld,
                                               double vgdOld,
                                               const JfetSpiceDevice& device) noexcept {
    bool limitedGs = false;
    bool limitedGd = false;
    const double VGS = MosfetLevel1::fetlim(
        Junction::limitStep(vgsNew, vgsOld, device.vt, device.vCritical, limitedGs), vgsOld,
        device.threshold);
    const double VGD = MosfetLevel1::fetlim(
        Junction::limitStep(vgdNew, vgdOld, device.vt, device.vCritical, limitedGd), vgdOld,
        device.threshold);
    return {VGS, VGD, VGS != vgsNew || VGD != vgdNew};
  }

  /**
   * @brief Stamp the transistor linearized at a pair of gate junction voltages into a
   *        dense system: its resistances and its currents, without its charges.
   *
   * @param mna System to stamp into.
   * @param nets The device's nets; an inner net is the terminal's own where the device
   *        has no resistance (`drainSiemens` or `sourceSiemens` zero).
   * @param vgs Gate-source voltage the device was evaluated at (V).
   * @param vgd Gate-drain voltage the device was evaluated at (V).
   * @param at evaluate()'s result at @p vgs and @p vgd.
   * @param device A device from prepare().
   * @note RT-safe: stamps into a pre-allocated matrix and vector.
   */
  static void stamp(MnaSystem& mna, const JfetSpiceNets& nets, double vgs, double vgd,
                    const JfetSpicePoint& at, const JfetSpiceDevice& device) {
    if (device.drainSiemens > 0.0) {
      mna.addConductance(nets.drain, nets.innerDrain, device.drainSiemens);
    }
    if (device.sourceSiemens > 0.0) {
      mna.addConductance(nets.source, nets.innerSource, device.sourceSiemens);
    }
    mna.addConductance(nets.gate, nets.innerSource, at.ggs);
    mna.addConductance(nets.gate, nets.innerDrain, at.ggd);
    mna.addConductance(nets.innerDrain, nets.innerSource, at.gds);
    mna.addTransconductance(nets.innerDrain, nets.innerSource, nets.gate, nets.innerSource, at.gm);

    // What the linearization leaves of each current at zero volts.
    const double VDS = vgs - vgd;
    mna.addCurrent(nets.gate, nets.innerSource,
                   -device.sign * (at.gateSourceCurrent - at.ggs * vgs));
    mna.addCurrent(nets.gate, nets.innerDrain, -device.sign * (at.gateDrainCurrent - at.ggd * vgd));
    mna.addCurrent(nets.innerDrain, nets.innerSource,
                   -device.sign * (at.channelCurrent - at.gds * VDS - at.gm * vgs));
  }

private:
  /// One gate junction's depletion charge and capacitance per farad of zero-bias
  /// capacitance: Junction::depletion() at the grading of one half, where the power is a
  /// square root.
  [[nodiscard]] static JunctionStored gateJunction(double v,
                                                   const JunctionDepletion& shape) noexcept {
    const double TWICE = shape.potential + shape.potential;
    if (v < shape.straightFrom) {
      const double ROOT = std::sqrt(1.0 - v / shape.potential);
      return {TWICE * (1.0 - ROOT), 1.0 / ROOT};
    }
    return {shape.f1 + (shape.f3 * (v - shape.straightFrom) +
                        (v * v - shape.straightFrom * shape.straightFrom) / (TWICE + TWICE)) /
                           shape.f2,
            (shape.f3 + v / TWICE) / shape.f2};
  }
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_JFETSPICE_HPP
