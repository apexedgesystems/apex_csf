#ifndef APEX_MOSFETLEVEL3_HPP
#define APEX_MOSFETLEVEL3_HPP
/**
 * @file MosfetLevel3.hpp
 * @brief SPICE's level 3 MOSFET: the static currents of the channel and of
 *        the two bulk junctions, with their derivatives.
 *
 * The model takes a SPICE `.model` card of LEVEL=3 by its own parameter
 * names and units and gives the currents an ngspice device of that card
 * carries at the same terminal voltages. Level 3 is semi-empirical: where
 * level 2 integrates the bulk charge along the channel, level 3 expands it
 * to first order in the drain voltage and fits the rest. It has:
 *
 * - a threshold lowered by short channels (XJ, LD, through a fitted
 *   depletion shape under the gate's edge), raised by narrow ones (DELTA)
 *   and lowered by the drain voltage (ETA, static feedback);
 * - mobility that falls with the gate's drive (THETA);
 * - a saturation voltage and current set by the carriers' limiting velocity
 *   (VMAX);
 * - channel-length modulation in saturation (KAPPA), which needs NSUB;
 * - weak inversion below the turn-on voltage when NFS is given;
 * - electrical parameters derived from process parameters (TOX, NSUB, NSS,
 *   TPG, U0) where VTO, KP, GAMMA and PHI are left out, and their change
 *   with temperature.
 *
 * Use is in two steps. `prepare()` turns a card and one transistor's
 * geometry and temperature into a `MosfetLevel3Device`: everything that does
 * not depend on the terminal voltages, computed once. `evaluate()` then
 * gives the currents and derivatives at a set of voltages from that device
 * alone, which is what a Newton iteration repeats.
 *
 * `evaluate()` is the static device. The charge the device stores (gate,
 * overlap and junction capacitances) is beside it: `prepare()` fills the
 * device's `charge`, and MosfetCharge.hpp has the capacitances and the
 * currents over a step. Not in the model: the series resistances RD, RS and
 * RSH, and noise. A circuit that needs them adds resistors around the
 * device.
 *
 * The derivatives are the level's own expressions. The README of this
 * library gives the cards and bias grid over which currents and derivatives
 * were compared with ngspice and the largest difference found.
 *
 * RT-safety: RT-safe (static functions, no allocations).
 * Thread-safety: Safe (stateless, pure functions).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetCharge.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3Model.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace sim::electronics::devices::nonlinear {

/// One transistor of a model: SPICE's instance parameters and defaults.
using MosfetLevel3Instance = MosfetSpiceInstance;

/**
 * @brief One transistor ready to evaluate: what `prepare()` computes from a
 *        card and an instance and `evaluate()` reads.
 *
 * Voltages inside are of an N-channel device; `sign` carries the polarity.
 */
struct MosfetLevel3Device {
  double sign = 1.0;             ///< +1 N-channel, -1 P-channel.
  double beta = 0.0;             ///< KP at temperature times M Weff / Leff (A/V^2).
  double leff = 0.0;             ///< Channel length L - 2 LD + XL (m).
  double weff = 0.0;             ///< Channel width W - 2 WD + XW (m).
  double invL = 0.0;             ///< 1 / Leff.
  double vbi = 0.0;              ///< Threshold less the body term, at temperature (V).
  double phi = 0.0;              ///< Surface potential at temperature (V).
  double twoPhi = 0.0;           ///< 2 phi.
  double rootPhi = 0.0;          ///< sqrt(phi).
  double twoRootPhi3 = 0.0;      ///< 2 phi sqrt(phi).
  double gamma = 0.0;            ///< Bulk threshold parameter (V^0.5).
  double xd = 0.0;               ///< Depletion width per root volt (m/V^0.5); 0 without NSUB.
  double alpha = 0.0;            ///< xd squared (m^2/V); 0 without NSUB.
  double invXj = 0.0;            ///< 1 / XJ.
  double xjOverL = 0.0;          ///< XJ / Leff.
  double ldOverXj = 0.0;         ///< LD / XJ.
  double narrowOverW = 0.0;      ///< Narrow-width factor: the threshold gains it times (phi - vbs).
  double eta = 0.0;              ///< Threshold's fall per volt of drain voltage.
  double vt = 0.0;               ///< Thermal voltage at the device temperature (V).
  double surfaceStates = 0.0;    ///< Fast surface states' share of the weak-inversion slope factor.
  double theta = 0.0;            ///< Mobility's fall per volt of gate drive (1/V).
  double vmax = 0.0;             ///< Limiting carrier velocity (m/s); 0 = none.
  double velocityScale = 0.0;    ///< Leff VMAX over the surface mobility (V); 0 without VMAX.
  double invVelocityScale = 0.0; ///< Its reciprocal.
  double kappa = 0.0;            ///< Saturation field factor.
  double isDrain = 0.0;          ///< Bulk-drain saturation current (A).
  double isSource = 0.0;         ///< Bulk-source saturation current (A).
  bool shortChannel = false;     ///< XJ and a depletion width present: the body factor depends
                                 ///< on the bias.
  bool weak = false;             ///< NFS present: there is a weak-inversion region.
  MosfetChargeDevice charge;     ///< The charge it stores: gate, overlaps and junctions.
};

/**
 * @brief SPICE's level 3 MOSFET, static part.
 *
 * Usage:
 * @code
 * MosfetLevel3Model card;
 * card.vto = 0.8;
 * card.tox = 20e-9;
 * card.nsub = 5e16;
 * card.theta = 0.08;
 * card.eta = 0.03;
 *
 * MosfetLevel3Device device;
 * if (!MosfetLevel3::prepare(card, {.w = 10e-6, .l = 1e-6}, device)) {
 *   // the card or the geometry is refused
 * }
 *
 * // At a Newton iterate: terminal voltages, drain, gate, source, bulk.
 * const auto AT = MosfetLevel3::evaluate(vd, vg, vs, vb, device);
 * MosfetLevel3::stamp(mna, drainNet, gateNet, sourceNet, bulkNet, vd, vg, vs, vb, AT);
 * @endcode
 */
struct MosfetLevel3 : private MosfetSpicePhysics {
  using Channel = MosfetChannelPoint;
  using Operating = MosfetOperatingPoint;

  /* ----------------------------- Preparation ----------------------------- */

  /**
   * @brief Compute a transistor's bias-independent quantities.
   *
   * Derives the electrical parameters the card leaves out, moves them from
   * TNOM to the device temperature, and applies the geometry.
   *
   * @param model The `.model` card.
   * @param instance Geometry and temperature of one transistor.
   * @param device Receives the prepared device.
   * @return False when the card, the geometry or the temperature cannot be a
   *         device: PHI not positive, NSUB given at or below the intrinsic
   *         concentration at TNOM, TOX, M, the channel length L - 2 LD + XL or
   *         the channel width W - 2 WD + XW not positive, the device
   *         temperature or TNOM not a finite number of kelvins above zero, PHI
   *         not positive at the device temperature, or any quantity the
   *         prepared device keeps not a finite number: KP at the device
   *         temperature, each junction's saturation current as the device
   *         takes it (IS, or JS times the junction's area where JS and both
   *         areas are given), at the device temperature and times M, and a
   *         surface potential derived from NSUB among them. A card value the
   *         device does not take is not examined. `device` is then not
   *         written.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static bool prepare(const MosfetLevel3Model& model,
                                    const MosfetLevel3Instance& instance,
                                    MosfetLevel3Device& device) noexcept {
    const double TYPE = model.pChannel ? -1.0 : 1.0;
    const double WEFF = instance.w - 2.0 * model.wd + model.xw;
    const double LEFF = instance.l - 2.0 * model.ld + model.xl;
    if (!(model.tox > 0.0) || !(WEFF > 0.0) || !(LEFF > 0.0) || !(instance.m > 0.0)) {
      return false;
    }
    if (!isTemperature(instance.temp) || !isTemperature(model.tnom)) {
      return false;
    }

    // Silicon's gap, the junction potential's temperature term and the
    // intrinsic concentration at TNOM.
    const double VT_NOM = model.tnom * BOLTZMANN_OVER_CHARGE;
    const double GAP_NOM = gap(model.tnom);
    const double FACT_NOM = model.tnom / REFERENCE_KELVIN;
    const double PB_TERM_NOM = potentialTerm(model.tnom, GAP_NOM);
    double intrinsicFactor = (model.tnom / 300.0) * std::sqrt(model.tnom / 300.0);
    intrinsicFactor *=
        std::exp(0.5 * GAP_NOM * ((1.0 / 300.0) - (1.0 / model.tnom)) / BOLTZMANN_OVER_CHARGE);
    const double INTRINSIC = 1.45e16 * intrinsicFactor; // 1/m^3

    double phi = model.phi.value_or(0.6);
    if (!(phi > 0.0)) {
      return false;
    }

    const double COX = EPS_OXIDE / model.tox; // F/m^2
    const double KP = model.kp.value_or(model.u0 * COX * 1e-4);
    double gamma = model.gamma.value_or(0.0);
    double vto = model.vto.value_or(0.0);
    double alpha = 0.0;
    if (model.nsub != 0.0) {
      const double NSUB = model.nsub * 1e6; // 1/m^3
      if (!(NSUB > INTRINSIC)) {
        return false;
      }
      if (!model.phi) {
        phi = std::max(0.1, 2.0 * VT_NOM * std::log(NSUB / INTRINSIC));
      }
      // Work function difference between gate and substrate.
      const double FERMI_SUBSTRATE = TYPE * 0.5 * phi;
      double gateWork = 3.2;
      if (model.tpg != 0) {
        const double FERMI_GATE = TYPE * static_cast<double>(model.tpg) * 0.5 * GAP_NOM;
        gateWork = 3.25 + 0.5 * GAP_NOM - FERMI_GATE;
      }
      const double WORK_DIFFERENCE = gateWork - (3.25 + 0.5 * GAP_NOM + FERMI_SUBSTRATE);
      if (!model.gamma) {
        gamma = std::sqrt(2.0 * EPS_SILICON * CHARGE * NSUB) / COX;
      }
      if (!model.vto) {
        const double FLAT_BAND = WORK_DIFFERENCE - model.nss * 1e4 * CHARGE / COX;
        vto = FLAT_BAND + TYPE * (gamma * std::sqrt(phi) + phi);
      }
      alpha = (EPS_SILICON + EPS_SILICON) / (CHARGE * NSUB);
    }

    // From TNOM to the device temperature.
    const double VT = instance.temp * BOLTZMANN_OVER_CHARGE;
    const double RATIO = instance.temp / model.tnom;
    const double FACT = instance.temp / REFERENCE_KELVIN;
    const double GAP = gap(instance.temp);
    const double PB_TERM = potentialTerm(instance.temp, GAP);
    const double RATIO_POWER = RATIO * std::sqrt(RATIO);
    const double KP_T = KP / RATIO_POWER;
    const double PHI_T = FACT * ((phi - PB_TERM_NOM) / FACT_NOM) + PB_TERM;
    const double VBI_T = model.delvto + vto - TYPE * (gamma * std::sqrt(phi)) +
                         0.5 * (GAP_NOM - GAP) + TYPE * 0.5 * (PHI_T - phi);
    const double SATURATION_FACTOR = std::exp(-GAP / VT + GAP_NOM / VT_NOM);
    const double IS_T = model.is * SATURATION_FACTOR;
    const double JS_T = model.js * SATURATION_FACTOR;
    // The model takes the root of the surface potential, which falls as the device heats.
    if (!(PHI_T > 0.0)) {
      return false;
    }

    // Geometry.
    const double OXIDE_CAP = COX * LEFF * instance.m * WEFF; // F
    MosfetLevel3Device d;
    d.sign = TYPE;
    d.beta = KP_T * instance.m * WEFF / LEFF;
    d.leff = LEFF;
    d.weff = WEFF;
    d.invL = 1.0 / LEFF;
    d.vbi = VBI_T * TYPE;
    d.phi = PHI_T;
    d.twoPhi = PHI_T + PHI_T;
    d.rootPhi = std::sqrt(PHI_T);
    d.twoRootPhi3 = PHI_T * d.rootPhi + PHI_T * d.rootPhi;
    d.gamma = gamma;
    d.alpha = alpha;
    d.xd = std::sqrt(alpha);
    d.narrowOverW = model.delta * 0.5 * std::numbers::pi * EPS_SILICON / COX / WEFF;
    d.eta = model.eta * 8.15e-22 / (COX * LEFF * LEFF * LEFF);
    d.vt = VT;
    d.surfaceStates = CHARGE * model.nfs * 1e4 * LEFF * WEFF * instance.m / OXIDE_CAP;
    d.theta = model.theta;
    d.vmax = model.vmax;
    d.kappa = model.kappa;
    if (JS_T == 0.0 || instance.ad == 0.0 || instance.as == 0.0) {
      d.isDrain = instance.m * IS_T;
      d.isSource = instance.m * IS_T;
    } else {
      d.isDrain = instance.m * JS_T * instance.ad;
      d.isSource = instance.m * JS_T * instance.as;
    }
    d.shortChannel = model.xj != 0.0 && d.xd != 0.0;
    if (d.shortChannel) {
      d.invXj = 1.0 / model.xj;
      d.xjOverL = model.xj * d.invL;
      d.ldOverXj = model.ld * d.invXj;
    }
    d.weak = model.nfs != 0.0;
    if (model.vmax > 0.0) {
      const double MOBILITY = model.u0 / RATIO_POWER * 1e-4; // m^2/V/s
      d.velocityScale = LEFF * model.vmax / MOBILITY;
      d.invVelocityScale = 1.0 / d.velocityScale;
    }
    // A device is given out only with every quantity it keeps a finite
    // number: the saturation current taken above times its area or M, or a
    // surface potential from an intrinsic concentration that is zero in a
    // double, can pass every test above and not be one.
    if (!allFinite({d.beta,
                    d.leff,
                    d.weff,
                    d.invL,
                    d.vbi,
                    d.phi,
                    d.twoPhi,
                    d.rootPhi,
                    d.twoRootPhi3,
                    d.gamma,
                    d.xd,
                    d.alpha,
                    d.invXj,
                    d.xjOverL,
                    d.ldOverXj,
                    d.narrowOverW,
                    d.eta,
                    d.vt,
                    d.surfaceStates,
                    d.theta,
                    d.vmax,
                    d.velocityScale,
                    d.invVelocityScale,
                    d.kappa,
                    d.isDrain,
                    d.isSource})) {
      return false;
    }
    if (!prepareMosfetCharge(model.charge, instance,
                             {.oxide = OXIDE_CAP,
                              .overlapWidth = instance.m * WEFF,
                              .overlapLength = instance.m * LEFF,
                              .potential = FACT * ((model.pb - PB_TERM_NOM) / FACT_NOM) + PB_TERM,
                              .potentialAtNominal = model.pb,
                              .potentialAtReference = (model.pb - PB_TERM_NOM) / FACT_NOM,
                              .tnom = model.tnom},
                             d.charge)) {
      return false;
    }
    device = d;
    return true;
  }

  /* ----------------------------- Evaluation ----------------------------- */

  /**
   * @brief The channel current and its derivatives at one bias.
   *
   * @param vgs Gate-source voltage (V) of an N-channel device.
   * @param vds Drain-source voltage (V), not negative: for a channel biased
   *            the other way the caller exchanges the ends, as `evaluate()`
   *            does.
   * @param vbs Bulk-source voltage (V).
   * @param d The prepared device.
   *
   * With no drain voltage the current, gm and gmbs are zero and gds is the
   * channel's conductance.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static Channel channel(double vgs, double vds, double vbs,
                                       const MosfetLevel3Device& d) noexcept {
    Channel out;

    // The root of the surface potential less the body voltage. Under forward
    // body bias it is continued by a rational form that stays positive. The
    // root's reciprocal serves every later division by the root or its square.
    double phiBody = 0.0;
    double root = 0.0;
    double invRoot = 0.0;
    double drootDvbs = 0.0;
    if (vbs <= 0.0) {
      phiBody = d.phi - vbs;
      root = std::sqrt(phiBody);
      invRoot = 1.0 / root;
      drootDvbs = -0.5 * invRoot;
    } else {
      root = d.rootPhi / (1.0 + vbs / d.twoPhi);
      invRoot = 1.0 / root;
      phiBody = root * root;
      drootDvbs = -phiBody / d.twoRootPhi3;
    }
    const double INV_PHI_BODY = invRoot * invRoot;

    // Short channel: the share of the depletion charge under the gate that
    // the gate itself balances. The depletion region at the junction's edge
    // is a fitted quadratic in its width over the junction depth.
    double shortFactor = 1.0;
    double dshortDvbs = 0.0;
    if (d.shortChannel) {
      const double WIDTH = d.xd * root;
      const double WIDTH_OVER_XJ = WIDTH * d.invXj;
      const double EDGE =
          FIT_0 + FIT_1 * WIDTH_OVER_XJ + FIT_2 * WIDTH_OVER_XJ * WIDTH_OVER_XJ + d.ldOverXj;
      const double RATIO = WIDTH_OVER_XJ / (1.0 + WIDTH_OVER_XJ);
      const double CHORD = std::sqrt(1.0 - RATIO * RATIO);
      shortFactor = 1.0 - d.xjOverL * (EDGE * CHORD - d.ldOverXj);
      const double DWIDTH = d.xd * drootDvbs;
      const double DEDGE = (FIT_1 + FIT_2 * (WIDTH_OVER_XJ + WIDTH_OVER_XJ)) * DWIDTH * d.invXj;
      const double DCHORD = -RATIO * RATIO * (1.0 - RATIO) * (drootDvbs * invRoot) / CHORD;
      dshortDvbs = -d.xjOverL * (DEDGE * CHORD + EDGE * DCHORD);
    }

    // Body effect, to first order in the drain voltage, and the narrow
    // channel's share.
    const double GAMMA_SHORT = d.gamma * shortFactor;
    const double QUARTER_OVER_ROOT = 0.25 * invRoot;
    const double BODY_SHORT = GAMMA_SHORT * QUARTER_OVER_ROOT;
    const double BODY = BODY_SHORT + d.narrowOverW;
    const double INV_ONE_PLUS_BODY = 1.0 / (1.0 + BODY);
    const double DBODY_DVBS =
        -BODY_SHORT * drootDvbs * invRoot + d.gamma * QUARTER_OVER_ROOT * dshortDvbs;
    const double BULK_CHARGE = GAMMA_SHORT * root + d.narrowOverW * phiBody;
    const double DBULK_DVBS = GAMMA_SHORT * drootDvbs + d.gamma * dshortDvbs * root - d.narrowOverW;

    // Threshold: lowered by the drain voltage (static feedback).
    const double VTH = d.vbi - d.eta * vds + BULK_CHARGE;
    const double DVTH_DVDS = -d.eta;
    const double DVTH_DVBS = DBULK_DVBS;

    // Turn-on voltage. With weak inversion it sits a slope factor of thermal
    // voltages above the threshold.
    double von = VTH;
    double slope = 0.0;
    double dslopeDvbs = 0.0;
    double dvonDvds = 0.0;
    double dvonDvbs = 0.0;
    if (d.weak) {
      const double HALF_OVER_PHI_BODY = 0.5 * INV_PHI_BODY;
      slope = 1.0 + d.surfaceStates + BULK_CHARGE * HALF_OVER_PHI_BODY;
      von = VTH + d.vt * slope;
      dslopeDvbs =
          DBULK_DVBS * HALF_OVER_PHI_BODY - BULK_CHARGE * drootDvbs * (INV_PHI_BODY * invRoot);
      dvonDvds = DVTH_DVDS;
      dvonDvbs = DVTH_DVBS + d.vt * dslopeDvbs;
    } else if (vgs <= von) {
      out.von = von;
      return out;
    }
    out.von = von;

    // Above turn-on the gate voltage is itself; below, the strong-inversion
    // expressions are taken at turn-on and scaled down afterwards.
    const double VGSX = std::max(vgs, von);

    // Mobility falling with the gate's drive.
    const double ONE_PLUS_DRIVE = 1.0 + d.theta * (VGSX - VTH);
    const double GATE = 1.0 / ONE_PLUS_DRIVE;
    const double DGATE_DVGS = -d.theta * GATE * GATE;
    const double DGATE_DVDS = -DGATE_DVGS * DVTH_DVDS;
    const double DGATE_DVBS = -DGATE_DVGS * DVTH_DVBS;

    // Saturation voltage: where the channel pinches off, or, with a limiting
    // velocity, where the carriers reach it first.
    double vdsat = (VGSX - VTH) * INV_ONE_PLUS_BODY;
    double dvdsatDvgs = 0.0;
    double dvdsatDvds = 0.0;
    double dvdsatDvbs = 0.0;
    double invVelocityVoltage = 0.0;
    if (d.vmax <= 0.0) {
      dvdsatDvgs = INV_ONE_PLUS_BODY;
      dvdsatDvds = -dvdsatDvgs * DVTH_DVDS;
      dvdsatDvbs = -dvdsatDvgs * DVTH_DVBS - vdsat * DBODY_DVBS * INV_ONE_PLUS_BODY;
    } else {
      // The voltage at which carriers along the whole channel would be at
      // their limit: Leff VMAX over the mobility.
      const double VELOCITY_VOLTAGE = d.velocityScale * ONE_PLUS_DRIVE;
      invVelocityVoltage = d.invVelocityScale * GATE;
      const double PINCH = (VGSX - VTH) * INV_ONE_PLUS_BODY;
      const double HYPOT = std::sqrt(PINCH * PINCH + VELOCITY_VOLTAGE * VELOCITY_VOLTAGE);
      vdsat = PINCH + VELOCITY_VOLTAGE - HYPOT;
      const double INV_HYPOT = 1.0 / HYPOT;
      const double DVDSAT_DPINCH = (1.0 - PINCH * INV_HYPOT) * INV_ONE_PLUS_BODY;
      dvdsatDvgs = DVDSAT_DPINCH - (1.0 - VELOCITY_VOLTAGE * INV_HYPOT) * VELOCITY_VOLTAGE *
                                       DGATE_DVGS * ONE_PLUS_DRIVE;
      dvdsatDvds = -dvdsatDvgs * DVTH_DVDS;
      dvdsatDvbs = -dvdsatDvgs * DVTH_DVBS - PINCH * DVDSAT_DPINCH * DBODY_DVBS;
    }
    out.vdsat = vdsat;
    const bool SATURATED = vds > vdsat;
    const double VDSX = std::min(vds, vdsat);

    double beta = d.beta;
    if (VDSX == 0.0) {
      // No voltage along the channel: its conductance alone.
      beta = beta * GATE;
      out.gds = beta * (VGSX - VTH);
      if (d.weak && vgs < von) {
        out.gds *= std::exp((vgs - von) / (d.vt * slope));
      }
      return out;
    }

    // The current of the linear region at the smaller of the drain and
    // saturation voltages.
    const double DRIVE = VGSX - VTH - 0.5 * (1.0 + BODY) * VDSX;
    const double DDRIVE_DVBS = -DVTH_DVBS - 0.5 * DBODY_DVBS * VDSX;
    const double NORMALIZED = DRIVE * VDSX;
    double gm = VDSX;
    double gds = SATURATED ? -DVTH_DVDS * VDSX : VGSX - VTH - (1.0 + BODY + DVTH_DVDS) * VDSX;
    double gmbs = DDRIVE_DVBS * VDSX;

    // Mobility.
    const double UNSCALED = beta * NORMALIZED;
    beta = beta * GATE;
    double id = beta * NORMALIZED;
    gm = beta * gm + DGATE_DVGS * UNSCALED;
    gds = beta * gds + DGATE_DVDS * UNSCALED;
    gmbs = beta * gmbs + DGATE_DVBS * UNSCALED;

    // Velocity saturation: the current falls by the field along the channel
    // over the field at which the carriers reach their limit.
    double velocity = 0.0;
    double dvelocityDvgs = 0.0;
    double dvelocityDvds = 0.0;
    double dvelocityDvbs = 0.0;
    if (d.vmax > 0.0) {
      velocity = 1.0 / (1.0 + VDSX * invVelocityVoltage);
      const double VELOCITY_2 = velocity * velocity;
      const double TERM = VELOCITY_2 * VDSX * invVelocityVoltage * ONE_PLUS_DRIVE;
      dvelocityDvgs = -DGATE_DVGS * TERM;
      dvelocityDvds =
          SATURATED ? -DGATE_DVDS * TERM : -DGATE_DVDS * TERM - VELOCITY_2 * invVelocityVoltage;
      dvelocityDvbs = -DGATE_DVBS * TERM;
      gm = velocity * gm + dvelocityDvgs * id;
      gds = velocity * gds + dvelocityDvds * id;
      gmbs = velocity * gmbs + dvelocityDvbs * id;
      id = velocity * id;
    }

    // Channel-length modulation: the length by which the channel is
    // shortened, and its derivatives.
    double shortening = 0.0;
    double dshorteningDvds = 0.0; // of the shortening at fixed saturation voltage
    double dlDvgs = 0.0;
    double dlDvds = 0.0;
    double dlDvbs = 0.0;
    double gdsOfLength = 0.0;
    bool modulated = true;
    if (!SATURATED) {
      if (d.vmax > 0.0 || d.alpha == 0.0) {
        modulated = false;
      } else {
        // Below saturation the shortening rises as the fourth power of the
        // drain voltage over the saturation voltage, to meet the saturation
        // form at the saturation voltage.
        double fraction = vds / vdsat;
        shortening = std::sqrt(d.kappa * d.alpha * vdsat / 8.0);
        dshorteningDvds = 4.0 * shortening * fraction * fraction * fraction / vdsat;
        fraction *= fraction;
        fraction *= fraction;
        shortening *= fraction;
        dlDvds = -dshorteningDvds;
      }
    } else if (d.alpha == 0.0) {
      modulated = false;
    } else if (d.vmax <= 0.0) {
      const double EXCESS = vds - vdsat + (vdsat / 8.0);
      shortening = std::sqrt(d.kappa * d.alpha * EXCESS);
      dshorteningDvds = 0.5 * shortening / EXCESS;
      dlDvds = -dshorteningDvds;
    } else {
      // With a limiting velocity the shortening follows from the field at
      // the drain end of the channel at saturation.
      const double ID_SAT = id;
      const double GDSAT = std::max(1.0e-12, ID_SAT * (1.0 - velocity) * invVelocityVoltage);
      const double GD_OVER_ID = GDSAT / ID_SAT;
      const double GD_OVER_VELOCITY = GDSAT / (1.0 - velocity);
      const double GD_OVER_GATE = GDSAT * ONE_PLUS_DRIVE;
      const double DGD_DVGS =
          GD_OVER_ID * gm - GD_OVER_VELOCITY * dvelocityDvgs + GD_OVER_GATE * DGATE_DVGS;
      const double DGD_DVDS =
          GD_OVER_ID * gds - GD_OVER_VELOCITY * dvelocityDvds + GD_OVER_GATE * DGATE_DVDS;
      const double DGD_DVBS =
          GD_OVER_ID * gmbs - GD_OVER_VELOCITY * dvelocityDvbs + GD_OVER_GATE * DGATE_DVBS;

      const double INV_GDSAT = 1.0 / GDSAT;
      const double FIELD_OVER_ID = d.kappa * d.invL * INV_GDSAT;
      const double FIELD = FIELD_OVER_ID * ID_SAT;
      const double FIELD_OVER_GD = FIELD * INV_GDSAT;
      const double DFIELD_DVGS = FIELD_OVER_ID * gm - FIELD_OVER_GD * DGD_DVGS;
      const double DFIELD_DVDS = FIELD_OVER_ID * gds - FIELD_OVER_GD * DGD_DVDS;
      const double DFIELD_DVBS = FIELD_OVER_ID * gmbs - FIELD_OVER_GD * DGD_DVBS;

      const double HALF = 0.5 * FIELD * d.alpha;
      const double PRODUCT = d.kappa * d.alpha;
      const double ROOT = std::sqrt(HALF * HALF + PRODUCT * (vds - vdsat));
      shortening = ROOT - HALF;
      double dshorteningDfield = 0.0;
      if (ROOT != 0.0) {
        const double INV_ROOT = 1.0 / ROOT;
        dshorteningDvds = 0.5 * PRODUCT * INV_ROOT;
        dshorteningDfield = 0.5 * (HALF * INV_ROOT - 1.0) * d.alpha;
      }
      dlDvgs = dshorteningDfield * DFIELD_DVGS;
      dlDvds = dshorteningDfield * DFIELD_DVDS - dshorteningDvds;
      dlDvbs = dshorteningDfield * DFIELD_DVBS;
    }

    if (modulated) {
      // Punch-through: past half the channel the shortening is bent to
      // approach the whole length and never reach it.
      if (shortening > (0.5 * d.leff)) {
        shortening = d.leff - (d.leff * d.leff / (4.0 * shortening));
        const double BEND = 4.0 * (d.leff - shortening) * (d.leff - shortening) / (d.leff * d.leff);
        dlDvgs = dlDvgs * BEND;
        dlDvds = dlDvds * BEND;
        dlDvbs = dlDvbs * BEND;
        dshorteningDvds = dshorteningDvds * BEND;
      }
      const double LENGTH_FACTOR = 1.0 / (1.0 - shortening * d.invL);
      id = id * LENGTH_FACTOR;
      const double DID_DLENGTH = id * LENGTH_FACTOR * d.invL;
      gm = gm * LENGTH_FACTOR + DID_DLENGTH * dlDvgs;
      gmbs = gmbs * LENGTH_FACTOR + DID_DLENGTH * dlDvbs;
      gdsOfLength = DID_DLENGTH * dlDvds;
      gm = gm + gdsOfLength * dvdsatDvgs;
      gmbs = gmbs + gdsOfLength * dvdsatDvbs;
      gds = gds * LENGTH_FACTOR + DID_DLENGTH * dshorteningDvds + gdsOfLength * dvdsatDvds;
    }

    // Weak inversion: the current at turn-on falls exponentially below it.
    if (vgs < von) {
      const double INV_SLOPE = 1.0 / slope;
      const double INV_SLOPE_VT = INV_SLOPE / d.vt;
      const double FALL = std::exp((vgs - von) * INV_SLOPE_VT);
      id = id * FALL;
      const double GM_STRONG = gm * FALL;
      const double GM_WEAK = id * INV_SLOPE_VT;
      gm = GM_WEAK;
      if (SATURATED) {
        gm = gm + gdsOfLength * dvdsatDvgs * FALL;
      }
      gds = gds * FALL + (GM_STRONG - GM_WEAK) * dvonDvds;
      gmbs = gmbs * FALL + (GM_STRONG - GM_WEAK) * dvonDvbs -
             GM_WEAK * (vgs - von) * INV_SLOPE * dslopeDvbs;
    }

    out.id = id;
    out.gm = gm;
    out.gds = gds;
    out.gmbs = gmbs;
    return out;
  }

  /**
   * @brief A device at its four terminal voltages.
   *
   * Takes the voltages as they are in the circuit. A P-channel device is
   * evaluated on the negated voltages; a channel whose drain is below its
   * source is evaluated with the ends exchanged and `reversed` set.
   *
   * @param vd Drain voltage (V).
   * @param vg Gate voltage (V).
   * @param vs Source voltage (V).
   * @param vb Bulk voltage (V).
   * @param d The prepared device.
   * @param gmin Conductance placed across each bulk junction (S).
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static Operating evaluate(double vd, double vg, double vs, double vb,
                                          const MosfetLevel3Device& d,
                                          double gmin = 1e-12) noexcept {
    const double VGS = d.sign * (vg - vs);
    const double VDS = d.sign * (vd - vs);
    const double VBS = d.sign * (vb - vs);
    const double VBD = VBS - VDS;

    Operating at;
    at.sign = d.sign;
    junction(VBS, d.isSource, d.vt, gmin, at.ibs, at.gbs);
    junction(VBD, d.isDrain, d.vt, gmin, at.ibd, at.gbd);
    at.reversed = VDS < 0.0;
    at.channel = at.reversed ? channel(VGS - VDS, -VDS, VBD, d) : channel(VGS, VDS, VBS, d);
    return at;
  }

  /**
   * @brief Stamp a device's linearization at the voltages it was evaluated at.
   *
   * @param mna System to stamp into.
   * @param drainNet Drain net.
   * @param gateNet Gate net.
   * @param sourceNet Source net.
   * @param bulkNet Bulk net.
   * @param vd Drain voltage the device was evaluated at (V); likewise vg, vs, vb.
   * @param at The device at those voltages, from `evaluate()`.
   *
   * @note RT-safe (stamps into pre-allocated matrix/vector).
   */
  static void stamp(MnaSystem& mna, NetID drainNet, NetID gateNet, NetID sourceNet, NetID bulkNet,
                    double vd, double vg, double vs, double vb, const Operating& at) {
    stampMosfetOperatingPoint(mna, drainNet, gateNet, sourceNet, bulkNet, vd, vg, vs, vb, at);
  }

private:
  /// The fitted depletion shape at a junction's edge: coefficients of the
  /// quadratic in the depletion width over the junction depth.
  static constexpr double FIT_0 = 0.0631353;
  static constexpr double FIT_1 = 0.8013292;
  static constexpr double FIT_2 = -0.01110777;

  /// A bulk junction: an ideal diode with gmin across it. Below three thermal
  /// voltages of reverse bias the exponential is replaced by a cubic in the
  /// reciprocal of the voltage, which meets it there in value and slope and
  /// brings the diode's current to its saturation current smoothly.
  static void junction(double v, double saturation, double vt, double gmin, double& current,
                       double& conductance) noexcept {
    if (v <= -3.0 * vt) {
      double arg = 3.0 * vt / (v * std::numbers::e);
      arg = arg * arg * arg;
      current = -saturation * (1.0 + arg) + gmin * v;
      conductance = saturation * 3.0 * arg / v + gmin;
    } else {
      const double E = std::exp(std::min(MAX_EXPONENT, v / vt));
      conductance = saturation * E / vt + gmin;
      current = saturation * (E - 1.0) + gmin * v;
    }
  }
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETLEVEL3_HPP
