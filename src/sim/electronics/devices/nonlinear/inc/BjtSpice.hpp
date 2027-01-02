#ifndef APEX_BJTSPICE_HPP
#define APEX_BJTSPICE_HPP
/**
 * @file BjtSpice.hpp
 * @brief SPICE's bipolar transistor, held to ngspice's device.
 *
 * The transistor of a `.model NPN` or `.model PNP` card (BjtSpiceModel.hpp)
 * at an area and a temperature. With vbe and vbc the voltages of the inner
 * base above the inner emitter and the inner collector (below them, for a
 * PNP):
 *
 * - each junction carries an ideal current `IS (exp(v / (N vt)) - 1)` and a
 *   leakage current of the same form with ISE, NE or ISC, NC; below
 *   -3 N vt each is `-IS (1 + (3 N vt / (e v))^3)`, which meets the
 *   exponential there and tends to -IS;
 * - the transport current is the difference of the two ideal currents over
 *   the base charge `qb`, which the Early voltages and the knee currents
 *   raise: `q1 = 1 / (1 - vbc / VAF - vbe / VAR)`,
 *   `q2 = ibe / IKF + ibc / IKR`, `qb = q1 (1 + (1 + 4 q2)^NKF) / 2`;
 * - the collector current is the transport current less the collector
 *   junction's own: `ic = (ibe - ibc) / qb - ibc / BR - ibcn`; the base
 *   current is `ib = ibe / BF + iben + ibc / BR + ibcn`;
 * - a conductance `gmin` across each junction, as SPICE keeps across every
 *   junction;
 * - the resistances RC and RE between a terminal and an inner node of the
 *   device's own, and the base resistance, which falls from RB toward RBM
 *   with the base charge, or with the base current when the card gives IRB;
 * - charge: on each junction the depletion charge of a graded junction,
 *   continued along a straight capacitance above FC times its potential,
 *   and the diffusion charge TF or TR times its ideal current; the forward
 *   transit time rises with the current and the collector voltage as XTF,
 *   ITF and VTF say; the share 1 - XCJC of the collector junction's
 *   depletion charge is between the base terminal and the inner collector.
 *
 * IS, ISE, ISC, the knee currents, IRB, ITF, the capacitances and the
 * inverses of the resistances scale with the area. IS, ISE, ISC, BF, BR,
 * the junction potentials and the capacitances move with temperature as
 * SPICE moves them.
 *
 * What the card leaves out is not modelled (BjtSpiceModel.hpp lists it).
 *
 * Two things differ from ngspice 42 on purpose. Above an exponent of 80 an
 * exponential is continued along its tangent, so a voltage a solve passes
 * through gives finite values; ngspice's own overflows there. And the
 * collector junction's ideal current scales with the area once: ngspice 42
 * scales it by the emitter's area and by the base's, which is the emitter's
 * again unless the instance says otherwise, so the two agree at an area of
 * one.
 *
 * The base charge has a pole where `vbc / VAF + vbe / VAR` reaches one, as
 * SPICE's has.
 *
 * RT-safety: RT-safe (static functions, no allocations, no loops).
 * Thread-safety: Safe (stateless, pure functions).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/BjtSpiceModel.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/Junction.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sim::electronics::devices::nonlinear {

using algorithms::mna::MnaSystem;
using algorithms::mna::NetID;

/// What a card does not say of one transistor.
struct BjtSpiceInstance {
  double area = 1.0;    ///< AREA: the device's size as a multiple of the card's.
  double temp = 300.15; ///< Device temperature (K).
};

/**
 * @brief One transistor ready to evaluate: what `prepare()` computes from a
 *        card and an instance and the other functions read.
 */
struct BjtSpiceDevice {
  double sign = 1.0;       ///< +1 for an NPN, -1 for a PNP.
  double vt = 0.0;         ///< Thermal voltage at the device temperature (V).
  double saturation = 0.0; ///< IS at temperature times AREA (A).
  double vCritical = 0.0;  ///< Voltage above which a step up an exponential is limited.

  double betaForward = 0.0; ///< BF at temperature.
  double betaReverse = 0.0; ///< BR at temperature.
  double vtForward = 0.0;   ///< NF vt (V).
  double vtReverse = 0.0;   ///< NR vt (V).
  double leakBe = 0.0;      ///< ISE at temperature times AREA (A).
  double vtLeakBe = 0.0;    ///< NE vt (V).
  double leakBc = 0.0;      ///< ISC at temperature times AREA (A).
  double vtLeakBc = 0.0;    ///< NC vt (V).

  double inverseEarlyForward = 0.0; ///< 1 / VAF (1/V); 0 = no forward Early effect.
  double inverseEarlyReverse = 0.0; ///< 1 / VAR (1/V); 0 = no reverse Early effect.
  double inverseKneeForward = 0.0;  ///< 1 / (IKF AREA) (1/A); 0 = no forward knee.
  double inverseKneeReverse = 0.0;  ///< 1 / (IKR AREA) (1/A); 0 = no reverse knee.
  double kneeExponent = 0.5;        ///< NKF, at most 1.

  double collectorSiemens = 0.0; ///< AREA / RC (S); 0 without a collector resistance.
  double emitterSiemens = 0.0;   ///< AREA / RE (S); 0 without an emitter resistance.
  double baseOhms = 0.0;         ///< RB / AREA (ohm); 0 without a base resistance.
  double leastBaseOhms = 0.0;    ///< RBM / AREA (ohm).
  double baseHalfAmps = 0.0;     ///< IRB AREA (A); 0 = the base resistance follows qb.

  double capacitanceBe = 0.0; ///< CJE at temperature times AREA (F).
  JunctionDepletion be{};     ///< The base-emitter depletion charge's shape.
  double capacitanceBc = 0.0; ///< CJC at temperature times AREA (F), both shares.
  JunctionDepletion bc{};     ///< The base-collector depletion charge's shape.
  double innerShare = 1.0;    ///< XCJC: the share of capacitanceBc on the inner base.

  double transitForward = 0.0;  ///< TF (s).
  double transitReverse = 0.0;  ///< TR (s).
  double transitBias = 0.0;     ///< XTF.
  double transitPerVolt = 0.0;  ///< 1 / (1.44 VTF) (1/V); 0 = no dependence on vbc.
  double transitKneeAmps = 0.0; ///< ITF AREA (A); 0 = no dependence on the current.
};

/// The transistor's currents and their slopes at a pair of junction voltages.
struct BjtSpicePoint {
  double collectorCurrent = 0.0; ///< Into the inner collector (A); out of it for a PNP.
  double baseCurrent = 0.0;      ///< Into the inner base (A); out of it for a PNP.
  double gpi = 0.0;              ///< Derivative of the base current by vbe (S).
  double gmu = 0.0;              ///< Derivative of the base current by vbc (S).
  double gm = 0.0;               ///< Derivative of the collector current by vbe, less go (S).
  double go = 0.0;               ///< Output conductance: collector current by vce at
                                 ///< a fixed vbe, less gmu (S).
  double baseSiemens = 0.0;      ///< Conductance of the base resistance at this point (S);
                                 ///< 0 without one.

  double forwardCurrent = 0.0;     ///< The emitter junction's ideal current (A).
  double forwardConductance = 0.0; ///< Its slope (S).
  double reverseCurrent = 0.0;     ///< The collector junction's ideal current (A).
  double reverseConductance = 0.0; ///< Its slope (S).
  double baseCharge = 1.0;         ///< qb: the base charge as a multiple of its rest value.
  double baseChargeByVbe = 0.0;    ///< Its derivative by vbe (1/V).
  double baseChargeByVbc = 0.0;    ///< Its derivative by vbc (1/V).
};

/// The charges the transistor stores at a set of junction voltages.
struct BjtSpiceCharge {
  double be = 0.0;            ///< On the emitter junction: depletion and diffusion charge (C).
  double beFarads = 0.0;      ///< Its derivative by vbe (F).
  double beByVbcFarads = 0.0; ///< Its derivative by vbc (F): the transit time's dependence
                              ///< on the collector voltage and the base charge.
  double bc = 0.0;            ///< On the inner base's share of the collector junction (C).
  double bcFarads = 0.0;      ///< Its derivative by vbc (F).
  double bx = 0.0;            ///< On the base terminal's share of the collector junction (C).
  double bxFarads = 0.0;      ///< Its derivative by vbx (F).
};

/// A pair of junction voltages out of limit().
struct BjtSpiceVoltages {
  double vbe = 0.0;
  double vbc = 0.0;
  bool limited = false; ///< One of the two is not the proposal.
};

/// The nets of one transistor. An inner net is the terminal's own when the
/// device has no resistance there.
struct BjtSpiceNets {
  NetID collector = 0;
  NetID base = 0;
  NetID emitter = 0;
  NetID innerCollector = 0; ///< The junctions' side of RC.
  NetID innerBase = 0;      ///< The junctions' side of the base resistance.
  NetID innerEmitter = 0;   ///< The junctions' side of RE.
};

/**
 * @brief SPICE's bipolar transistor.
 *
 * Usage:
 * @code
 * BjtSpiceModel card;
 * card.is = 1.4e-14;
 * card.bf = 255.0;
 * card.vaf = 74.0;
 * card.ikf = 0.28;
 * card.rb = 10.0;
 * card.cje = 2.2e-11;
 *
 * BjtSpiceDevice device;
 * if (!BjtSpice::prepare(card, {}, device)) {
 *   // the card or the instance is refused
 * }
 *
 * // At a Newton iterate, from the nets' voltages (NPN):
 * const auto V = BjtSpice::limit(v[nets.innerBase] - v[nets.innerEmitter],
 *                                v[nets.innerBase] - v[nets.innerCollector],
 *                                previousVbe, previousVbc, device);
 * const auto AT = BjtSpice::evaluate(V.vbe, V.vbc, device);
 * BjtSpice::stamp(mna, nets, V.vbe, V.vbc, AT, device);
 * @endcode
 */
struct BjtSpice : private MosfetSpicePhysics {
  /// SPICE's GMIN: the conductance it keeps across every junction (S).
  static constexpr double DEFAULT_GMIN = 1e-12;

  /// Largest grading coefficient the model takes: a larger one is taken as this.
  static constexpr double GRADING_MAX = 0.999;

  /// Largest FC the model takes: a larger one is taken as this.
  static constexpr double STRAIGHT_FROM_MAX = 0.9999;

  /// Largest NKF the model takes: a larger one is taken as this.
  static constexpr double KNEE_EXPONENT_MAX = 1.0;

  /// A leakage current of a card above this is a multiple of IS and not a current.
  static constexpr double LEAK_AS_MULTIPLE_ABOVE = 1e-4;

  /**
   * @brief Prepare one transistor from a card and its instance values.
   *
   * @param model The `.model` card.
   * @param instance Area and temperature.
   * @param device Receives the prepared device; left as it was when refused.
   * @return false when the card or the instance cannot be a transistor: a
   *         temperature that is not above zero; IS, BF, BR, NF, NR, NE, NC,
   *         VJE, VJC or the area not above zero; ISE, ISC, RB, RE, RC, IRB,
   *         CJE, CJC, TF, TR, XTF, ITF or FC below zero; VAF, VAR, IKF, IKR,
   *         RBM or VTF given and below zero; NKF given and not above zero;
   *         RBM above RB; XCJC outside [0, 1]; a value that is not a number;
   *         a junction potential that the temperature laws leave at or
   *         below zero; a quantity of the device that is not finite; or
   *         knee currents so near the saturation current that the base
   *         charge has no root (four times IS at temperature, over IKF and
   *         over IKR, summing to one or more).
   * @note RT-safe.
   */
  [[nodiscard]] static bool prepare(const BjtSpiceModel& model, const BjtSpiceInstance& instance,
                                    BjtSpiceDevice& device) noexcept {
    const auto POSITIVE = [](double x) { return x > 0.0 && std::isfinite(x); };
    const auto NOT_NEGATIVE = [](double x) { return x >= 0.0 && std::isfinite(x); };
    const auto GIVEN_NOT_NEGATIVE = [&NOT_NEGATIVE](const std::optional<double>& x) {
      return !x.has_value() || NOT_NEGATIVE(*x);
    };
    const double T = instance.temp;
    const double TNOM = model.tnom;
    if (!isTemperature(T) || !isTemperature(TNOM)) {
      return false;
    }
    if (!POSITIVE(model.is) || !POSITIVE(model.bf) || !POSITIVE(model.br) || !POSITIVE(model.nf) ||
        !POSITIVE(model.nr) || !POSITIVE(model.ne) || !POSITIVE(model.nc) || !POSITIVE(model.vje) ||
        !POSITIVE(model.vjc) || !POSITIVE(instance.area)) {
      return false;
    }
    if (!NOT_NEGATIVE(model.ise) || !NOT_NEGATIVE(model.isc) || !NOT_NEGATIVE(model.rb) ||
        !NOT_NEGATIVE(model.re) || !NOT_NEGATIVE(model.rc) || !NOT_NEGATIVE(model.irb) ||
        !NOT_NEGATIVE(model.cje) || !NOT_NEGATIVE(model.cjc) || !NOT_NEGATIVE(model.tf) ||
        !NOT_NEGATIVE(model.tr) || !NOT_NEGATIVE(model.xtf) || !NOT_NEGATIVE(model.itf) ||
        !NOT_NEGATIVE(model.fc)) {
      return false;
    }
    if (!GIVEN_NOT_NEGATIVE(model.vaf) || !GIVEN_NOT_NEGATIVE(model.var) ||
        !GIVEN_NOT_NEGATIVE(model.ikf) || !GIVEN_NOT_NEGATIVE(model.ikr) ||
        !GIVEN_NOT_NEGATIVE(model.rbm) || !GIVEN_NOT_NEGATIVE(model.vtf) ||
        (model.nkf.has_value() && !POSITIVE(*model.nkf)) || model.rbm.value_or(0.0) > model.rb ||
        !(model.xcjc >= 0.0 && model.xcjc <= 1.0) ||
        !allFinite({model.mje, model.mjc, model.xtb, model.eg, model.xti})) {
      return false;
    }

    BjtSpiceDevice d;
    const double AREA = instance.area;
    d.sign = model.pnp ? -1.0 : 1.0;
    d.vt = BOLTZMANN_OVER_CHARGE * T;
    d.vtForward = model.nf * d.vt;
    d.vtReverse = model.nr * d.vt;
    d.vtLeakBe = model.ne * d.vt;
    d.vtLeakBc = model.nc * d.vt;

    // The saturation and leakage currents and the gains at temperature.
    const double RATIO_LOG = std::log(T / TNOM);
    const double FACTOR_LOG = (T / TNOM - 1.0) * model.eg / d.vt + model.xti * RATIO_LOG;
    const double GAIN_FACTOR = std::exp(RATIO_LOG * model.xtb);
    const auto LEAK = [&model](double leak) {
      return leak > LEAK_AS_MULTIPLE_ABOVE ? model.is * leak : leak;
    };
    d.saturation = AREA * model.is * std::exp(FACTOR_LOG);
    d.betaForward = model.bf * GAIN_FACTOR;
    d.betaReverse = model.br * GAIN_FACTOR;
    d.leakBe = AREA * LEAK(model.ise) * std::exp(FACTOR_LOG / model.ne) / GAIN_FACTOR;
    d.leakBc = AREA * LEAK(model.isc) * std::exp(FACTOR_LOG / model.nc) / GAIN_FACTOR;
    d.vCritical = d.vt * std::log(d.vt / (std::numbers::sqrt2 * d.saturation));

    const auto INVERSE = [](const std::optional<double>& x) {
      return x.value_or(0.0) != 0.0 ? 1.0 / *x : 0.0;
    };
    d.inverseEarlyForward = INVERSE(model.vaf);
    d.inverseEarlyReverse = INVERSE(model.var);
    d.inverseKneeForward = INVERSE(model.ikf) / AREA;
    d.inverseKneeReverse = INVERSE(model.ikr) / AREA;
    d.kneeExponent = std::min(model.nkf.value_or(0.5), KNEE_EXPONENT_MAX);

    d.collectorSiemens = model.rc != 0.0 ? AREA / model.rc : 0.0;
    d.emitterSiemens = model.re != 0.0 ? AREA / model.re : 0.0;
    d.baseOhms = model.rb / AREA;
    d.leastBaseOhms = model.rbm.value_or(model.rb) / AREA;
    d.baseHalfAmps = model.irb * AREA;

    // The two junctions' potentials and capacitances at temperature, and the straight
    // continuation of each depletion capacitance.
    const double FC = std::min(model.fc, STRAIGHT_FROM_MAX);
    d.be.grading = std::min(model.mje, GRADING_MAX);
    d.bc.grading = std::min(model.mjc, GRADING_MAX);
    d.capacitanceBe = AREA * junctionAtTemperature(model.cje, model.vje, FC, T, TNOM, d.be);
    d.capacitanceBc = AREA * junctionAtTemperature(model.cjc, model.vjc, FC, T, TNOM, d.bc);
    d.innerShare = model.xcjc;
    if (!POSITIVE(d.be.potential) || !POSITIVE(d.bc.potential)) {
      return false;
    }

    d.transitForward = model.tf;
    d.transitReverse = model.tr;
    d.transitBias = model.xtf;
    d.transitPerVolt = model.vtf.value_or(0.0) != 0.0 ? 1.0 / (*model.vtf * 1.44) : 0.0;
    d.transitKneeAmps = model.itf * AREA;

    if (!allFinite({d.saturation,
                    d.vCritical,
                    d.betaForward,
                    d.betaReverse,
                    d.leakBe,
                    d.leakBc,
                    d.inverseEarlyForward,
                    d.inverseEarlyReverse,
                    d.inverseKneeForward,
                    d.inverseKneeReverse,
                    d.collectorSiemens,
                    d.emitterSiemens,
                    d.baseOhms,
                    d.leastBaseOhms,
                    d.baseHalfAmps,
                    d.capacitanceBe,
                    d.be.potential,
                    d.be.straightFrom,
                    d.be.f1,
                    d.be.f2,
                    d.be.f3,
                    d.capacitanceBc,
                    d.bc.potential,
                    d.bc.straightFrom,
                    d.bc.f1,
                    d.bc.f2,
                    d.bc.f3,
                    d.transitPerVolt,
                    d.transitKneeAmps}) ||
        !(d.saturation > 0.0) || !(d.betaForward > 0.0) || !(d.betaReverse > 0.0) ||
        !(d.capacitanceBe >= 0.0) || !(d.capacitanceBc >= 0.0)) {
      return false;
    }
    // An ideal current is above the saturation current's negative, so the base charge's
    // 1 + 4 q2 stays above zero while this holds.
    if (!(4.0 * d.saturation * (d.inverseKneeForward + d.inverseKneeReverse) < 1.0)) {
      return false;
    }
    device = d;
    return true;
  }

  /**
   * @brief The transistor's currents and conductances at a pair of junction voltages.
   *
   * @param vbe Inner base above inner emitter, times the device's sign (V).
   * @param vbc Inner base above inner collector, times the device's sign (V).
   * @param device A device from prepare().
   * @param gmin Conductance kept across each junction (S).
   * @note RT-safe.
   */
  [[nodiscard]] static BjtSpicePoint evaluate(double vbe, double vbc, const BjtSpiceDevice& device,
                                              double gmin = DEFAULT_GMIN) noexcept {
    const Junction::Branch BE = Junction::branch(vbe, device.saturation, device.vtForward);
    const Junction::Branch BC = Junction::branch(vbc, device.saturation, device.vtReverse);
    Junction::Branch leakBe{gmin * vbe, gmin};
    if (device.leakBe != 0.0) {
      const Junction::Branch LEAK = Junction::branch(vbe, device.leakBe, device.vtLeakBe);
      leakBe.current += LEAK.current;
      leakBe.conductance += LEAK.conductance;
    }
    Junction::Branch leakBc{gmin * vbc, gmin};
    if (device.leakBc != 0.0) {
      const Junction::Branch LEAK = Junction::branch(vbc, device.leakBc, device.vtLeakBc);
      leakBc.current += LEAK.current;
      leakBc.conductance += LEAK.conductance;
    }

    // The base charge and its slopes.
    const double Q1 =
        1.0 / (1.0 - device.inverseEarlyForward * vbc - device.inverseEarlyReverse * vbe);
    double qb = Q1;
    double byVbe = Q1 * qb * device.inverseEarlyReverse;
    double byVbc = Q1 * qb * device.inverseEarlyForward;
    if (device.inverseKneeForward != 0.0 || device.inverseKneeReverse != 0.0) {
      const double Q2 =
          device.inverseKneeForward * BE.current + device.inverseKneeReverse * BC.current;
      const double ARG = 1.0 + 4.0 * Q2;
      const bool ROOT = device.kneeExponent == 0.5;
      const double POWER = ROOT ? std::sqrt(ARG) : std::pow(ARG, device.kneeExponent);
      const double SLOPE = ROOT ? 1.0 / POWER : 2.0 * POWER * device.kneeExponent / ARG;
      qb = Q1 * (1.0 + POWER) / 2.0;
      byVbe = Q1 * (qb * device.inverseEarlyReverse +
                    device.inverseKneeForward * BE.conductance * SLOPE);
      byVbc = Q1 * (qb * device.inverseEarlyForward +
                    device.inverseKneeReverse * BC.conductance * SLOPE);
    }

    BjtSpicePoint at;
    const double TRANSPORT = BE.current - BC.current;
    at.collectorCurrent = TRANSPORT / qb - BC.current / device.betaReverse - leakBc.current;
    at.baseCurrent = BE.current / device.betaForward + leakBe.current +
                     BC.current / device.betaReverse + leakBc.current;

    // The base resistance: toward its least value as the base charge grows, or as the
    // base current does when the card gives the current of the halfway point.
    const double ABOVE_LEAST = device.baseOhms - device.leastBaseOhms;
    double ohms = device.leastBaseOhms + ABOVE_LEAST / qb;
    if (device.baseHalfAmps != 0.0) {
      const double RATIO = std::max(at.baseCurrent / device.baseHalfAmps, BASE_CURRENT_RATIO_MIN);
      const double Z = (-1.0 + std::sqrt(1.0 + 14.59025 * RATIO)) / 2.4317 / std::sqrt(RATIO);
      const double TAN_Z = std::tan(Z);
      ohms = device.leastBaseOhms + 3.0 * ABOVE_LEAST * (TAN_Z - Z) / Z / TAN_Z / TAN_Z;
    }
    at.baseSiemens = ohms != 0.0 ? 1.0 / ohms : 0.0;

    at.gpi = BE.conductance / device.betaForward + leakBe.conductance;
    at.gmu = BC.conductance / device.betaReverse + leakBc.conductance;
    at.go = (BC.conductance + TRANSPORT * byVbc / qb) / qb;
    at.gm = (BE.conductance - TRANSPORT * byVbe / qb) / qb - at.go;
    at.forwardCurrent = BE.current;
    at.forwardConductance = BE.conductance;
    at.reverseCurrent = BC.current;
    at.reverseConductance = BC.conductance;
    at.baseCharge = qb;
    at.baseChargeByVbe = byVbe;
    at.baseChargeByVbc = byVbc;
    return at;
  }

  /**
   * @brief The charges the transistor stores at a set of junction voltages.
   *
   * @param vbe Inner base above inner emitter, times the device's sign (V).
   * @param vbc Inner base above inner collector, times the device's sign (V).
   * @param vbx Base terminal above inner collector, times the device's sign (V); vbc
   *        for a device without a base resistance.
   * @param at evaluate()'s result at @p vbe and @p vbc.
   * @param device A device from prepare().
   * @note RT-safe.
   */
  [[nodiscard]] static BjtSpiceCharge charge(double vbe, double vbc, double vbx,
                                             const BjtSpicePoint& at,
                                             const BjtSpiceDevice& device) noexcept {
    // The forward diffusion charge: TF times the emitter junction's ideal current, over
    // the base charge and with the transit time's rise, while the junction is forward.
    double forward = at.forwardCurrent;
    double forwardSlope = at.forwardConductance;
    BjtSpiceCharge q;
    if (device.transitForward != 0.0 && vbe > 0.0) {
      double rise = 0.0;
      double riseSlope = 0.0;
      double byCollector = 0.0;
      if (device.transitBias != 0.0) {
        rise = device.transitBias;
        if (device.transitPerVolt != 0.0) {
          rise *= std::exp(vbc * device.transitPerVolt);
        }
        riseSlope = rise;
        if (device.transitKneeAmps != 0.0) {
          const double SHARE = forward / (forward + device.transitKneeAmps);
          rise *= SHARE * SHARE;
          riseSlope = rise * (3.0 - SHARE - SHARE);
        }
        byCollector = forward * rise * device.transitPerVolt;
      }
      forward = forward * (1.0 + rise) / at.baseCharge;
      forwardSlope =
          (forwardSlope * (1.0 + riseSlope) - forward * at.baseChargeByVbe) / at.baseCharge;
      q.beByVbcFarads =
          device.transitForward * (byCollector - forward * at.baseChargeByVbc) / at.baseCharge;
    }

    const JunctionStored BE = Junction::depletion(vbe, device.be);
    q.be = device.transitForward * forward + device.capacitanceBe * BE.volts;
    q.beFarads = device.transitForward * forwardSlope + device.capacitanceBe * BE.ratio;

    const double INNER = device.capacitanceBc * device.innerShare;
    const JunctionStored BC = Junction::depletion(vbc, device.bc);
    q.bc = device.transitReverse * at.reverseCurrent + INNER * BC.volts;
    q.bcFarads = device.transitReverse * at.reverseConductance + INNER * BC.ratio;

    const double OUTER = device.capacitanceBc - INNER;
    const JunctionStored BX = Junction::depletion(vbx, device.bc);
    q.bx = OUTER * BX.volts;
    q.bxFarads = OUTER * BX.ratio;
    return q;
  }

  /**
   * @brief Limit the change of the two junction voltages between two iterations.
   *
   * Each junction's step is limited as SPICE limits it (Junction::limitStep),
   * with the thermal voltage and one critical voltage for both.
   *
   * @param vbeNew Emitter junction voltage proposed by the linear solve (V).
   * @param vbcNew Collector junction voltage proposed by the linear solve (V).
   * @param vbeOld Emitter junction voltage the device was last evaluated at (V).
   * @param vbcOld Collector junction voltage the device was last evaluated at (V).
   * @param device A device from prepare().
   * @return The voltages to evaluate at: each proposal itself, bit for bit,
   *         where its step is not limited.
   * @note RT-safe.
   */
  [[nodiscard]] static BjtSpiceVoltages limit(double vbeNew, double vbcNew, double vbeOld,
                                              double vbcOld,
                                              const BjtSpiceDevice& device) noexcept {
    bool limitedBe = false;
    bool limitedBc = false;
    const double VBE = Junction::limitStep(vbeNew, vbeOld, device.vt, device.vCritical, limitedBe);
    const double VBC = Junction::limitStep(vbcNew, vbcOld, device.vt, device.vCritical, limitedBc);
    return {VBE, VBC, limitedBe || limitedBc};
  }

  /**
   * @brief Stamp the transistor linearized at a pair of junction voltages into a dense
   *        system: its resistances and its currents, without its charges.
   *
   * @param mna System to stamp into.
   * @param nets The device's nets; an inner net is the terminal's own where the device
   *        has no resistance (`collectorSiemens`, `emitterSiemens` or `baseOhms` zero).
   * @param vbe Emitter junction voltage the device was evaluated at (V).
   * @param vbc Collector junction voltage the device was evaluated at (V).
   * @param at evaluate()'s result at @p vbe and @p vbc.
   * @param device A device from prepare().
   * @note RT-safe: stamps into a pre-allocated matrix and vector.
   */
  static void stamp(MnaSystem& mna, const BjtSpiceNets& nets, double vbe, double vbc,
                    const BjtSpicePoint& at, const BjtSpiceDevice& device) {
    if (device.collectorSiemens > 0.0) {
      mna.addConductance(nets.collector, nets.innerCollector, device.collectorSiemens);
    }
    if (device.emitterSiemens > 0.0) {
      mna.addConductance(nets.emitter, nets.innerEmitter, device.emitterSiemens);
    }
    if (device.baseOhms > 0.0) {
      mna.addConductance(nets.base, nets.innerBase, at.baseSiemens);
    }
    mna.addConductance(nets.innerBase, nets.innerEmitter, at.gpi);
    mna.addConductance(nets.innerBase, nets.innerCollector, at.gmu);
    mna.addConductance(nets.innerCollector, nets.innerEmitter, at.go);
    mna.addTransconductance(nets.innerCollector, nets.innerEmitter, nets.innerBase,
                            nets.innerEmitter, at.gm);

    // What the linearization leaves of the two currents at zero volts: the collector
    // current from the inner collector to the inner base's side, and the sum of the
    // two from there to the inner emitter.
    const double REST_BE = device.sign * (at.collectorCurrent + at.baseCurrent -
                                          vbe * (at.gm + at.go + at.gpi) + vbc * at.go);
    const double REST_BC =
        device.sign * (-at.collectorCurrent + vbe * (at.gm + at.go) - vbc * (at.gmu + at.go));
    mna.addCurrent(nets.innerCollector, nets.innerBase, REST_BC);
    mna.addCurrent(nets.innerEmitter, nets.innerBase, REST_BE);
  }

private:
  /// Least ratio of the base current to IRB the base resistance is evaluated at.
  static constexpr double BASE_CURRENT_RATIO_MIN = 1e-9;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_BJTSPICE_HPP
