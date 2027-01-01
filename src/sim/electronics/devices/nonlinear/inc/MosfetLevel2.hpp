#ifndef APEX_MOSFETLEVEL2_HPP
#define APEX_MOSFETLEVEL2_HPP
/**
 * @file MosfetLevel2.hpp
 * @brief SPICE's level 2 MOSFET: the static currents of the channel and of
 *        the two bulk junctions, with their derivatives.
 *
 * The model takes a SPICE `.model` card of LEVEL=2 by its own parameter
 * names and units and gives the currents an ngspice device of that card
 * carries at the same terminal voltages. On top of the square law it has:
 *
 * - bulk charge in the channel current (the 3/2-power terms in GAMMA), so the
 *   current and the saturation voltage follow the body bias along the
 *   channel and not only at the source;
 * - a threshold moved by short channels (XJ, through the depletion widths at
 *   source and drain) and by narrow ones (DELTA);
 * - mobility that falls with the gate's drive (UCRIT, UEXP);
 * - a saturation voltage set by the carriers' limiting velocity (VMAX);
 * - channel-length modulation, either the given LAMBDA or computed from the
 *   drain's depletion width when LAMBDA is zero and NSUB is given;
 * - weak inversion below the turn-on voltage when NFS is given;
 * - electrical parameters derived from process parameters (TOX, NSUB, NSS,
 *   TPG, U0) where VTO, KP, GAMMA and PHI are left out, and their change
 *   with temperature.
 *
 * Use is in two steps. `prepare()` turns a card and one transistor's
 * geometry and temperature into a `MosfetLevel2Device`: everything that does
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
 * The derivatives are the level's own expressions, which are the slopes of
 * the current in strong inversion under reverse body bias and not everywhere
 * else. The README of this library says where they differ, gives the cards
 * and bias grid over which currents and derivatives were compared with
 * ngspice and the largest difference found, and lists the behaviour the
 * model shares with ngspice's device below the threshold.
 *
 * RT-safety: RT-safe (static functions, no allocations).
 * Thread-safety: Safe (stateless, pure functions).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetCharge.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2Model.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>

namespace sim::electronics::devices::nonlinear {

/// One transistor of a model: SPICE's instance parameters and defaults.
using MosfetLevel2Instance = MosfetSpiceInstance;

/**
 * @brief One transistor ready to evaluate: what `prepare()` computes from a
 *        card and an instance and `evaluate()` reads.
 *
 * Voltages inside are of an N-channel device; `sign` carries the polarity.
 */
struct MosfetLevel2Device {
  double sign = 1.0;           ///< +1 N-channel, -1 P-channel.
  double beta = 0.0;           ///< KP at temperature times M W / Leff (A/V^2).
  double leff = 0.0;           ///< Channel length L - 2 LD (m).
  double vbi = 0.0;            ///< Threshold less the body term, at temperature (V).
  double phi = 0.0;            ///< Surface potential at temperature (V).
  double rootPhi = 0.0;        ///< sqrt(phi).
  double rootPhi3 = 0.0;       ///< phi sqrt(phi).
  double gamma = 0.0;          ///< Bulk threshold parameter (V^0.5).
  double xd = 0.0;             ///< Depletion width per root volt (m/V^0.5); 0 without NSUB.
  double xj = 0.0;             ///< Junction depth (m).
  double narrow = 0.0;         ///< Narrow-width factor: the threshold gains narrow (phi - vbs).
  double eta = 1.0;            ///< 1 + narrow.
  double vt = 0.0;             ///< Thermal voltage at the device temperature (V).
  double slope0 = 1.0;         ///< Weak-inversion slope factor before its bias terms.
  double mobilityKnee = 0.0;   ///< Gate drive above which mobility falls (V).
  double uexp = 0.0;           ///< Exponent of the mobility's fall.
  double mobility = 0.0;       ///< Surface mobility (m^2/V/s).
  double vmax = 0.0;           ///< Limiting carrier velocity (m/s); 0 = none.
  double xdv = 0.0;            ///< xd / sqrt(NEFF).
  double lambda = 0.0;         ///< Given channel-length modulation (1/V); 0 = computed.
  double punchWidth = 0.0;     ///< Length the channel is not shortened below (m).
  double punchLength = 0.0;    ///< Leff less the junction's built-in depletion width (m).
  double isDrain = 0.0;        ///< Bulk-drain saturation current (A).
  double isSource = 0.0;       ///< Bulk-source saturation current (A).
  double invEta = 1.0;         ///< 1 / eta.
  double halfOverPhi = 0.0;    ///< 0.5 / phi.
  double invRootPhi3 = 0.0;    ///< 1 / (phi sqrt(phi)).
  double widthOverXj = 0.0;    ///< 2 xd / XJ.
  double halfXjOverL = 0.0;    ///< 0.5 XJ / Leff.
  double halfOverL = 0.0;      ///< 0.5 / Leff.
  double xdOverL = 0.0;        ///< xd / Leff.
  double xdvOverL = 0.0;       ///< xdv / Leff.
  double fourOverGamma2 = 0.0; ///< 4 eta^2 / gamma^2, for a gamma the bias does not move.
  bool shortChannel = false;   ///< XJ present with depletion terms: gamma depends on the bias.
  bool weak = false;           ///< NFS present: there is a weak-inversion region.
  bool doped = false;          ///< NSUB given.
  MosfetChargeDevice charge;   ///< The charge it stores: gate, overlaps and junctions.
};

/**
 * @brief SPICE's level 2 MOSFET, static part.
 *
 * Usage:
 * @code
 * MosfetLevel2Model card;
 * card.vto = 0.8;
 * card.kp = 60e-6;
 * card.gamma = 0.5;
 * card.tox = 40e-9;
 * card.nsub = 2e16;
 *
 * MosfetLevel2Device device;
 * if (!MosfetLevel2::prepare(card, {.w = 10e-6, .l = 2e-6}, device)) {
 *   // the card or the geometry is refused
 * }
 *
 * // At a Newton iterate: terminal voltages, drain, gate, source, bulk.
 * const auto AT = MosfetLevel2::evaluate(vd, vg, vs, vb, device);
 * MosfetLevel2::stamp(mna, drainNet, gateNet, sourceNet, bulkNet, vd, vg, vs, vb, AT);
 * @endcode
 */
struct MosfetLevel2 : private MosfetSpicePhysics {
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
   *         concentration (1.45e10 per cm^3), TOX, W, M or the channel length
   *         L - 2 LD not positive, the device temperature or TNOM not a finite
   *         number of kelvins above zero, PHI or PB not positive at the device
   *         temperature, or any quantity the prepared device keeps not a
   *         finite number: KP at the device temperature and each junction's
   *         saturation current as the device takes it (IS, or JS times the
   *         junction's area where JS and both areas are given), at the device
   *         temperature and times M, among them. A card value the device does
   *         not take is not examined. `device` is then not written.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static bool prepare(const MosfetLevel2Model& model,
                                    const MosfetLevel2Instance& instance,
                                    MosfetLevel2Device& device) noexcept {
    const double TYPE = model.pChannel ? -1.0 : 1.0;
    const double LEFF = instance.l - 2.0 * model.ld;
    if (!(model.tox > 0.0) || !(instance.w > 0.0) || !(LEFF > 0.0) || !(instance.m > 0.0)) {
      return false;
    }
    if (!isTemperature(instance.temp) || !isTemperature(model.tnom)) {
      return false;
    }

    // Silicon's gap and the junction potential's temperature term at TNOM.
    const double VT_NOM = model.tnom * BOLTZMANN_OVER_CHARGE;
    const double GAP_NOM = gap(model.tnom);
    const double FACT_NOM = model.tnom / REFERENCE_KELVIN;
    const double PB_TERM_NOM = potentialTerm(model.tnom, GAP_NOM);

    double phi = model.phi.value_or(0.6);
    if (!(phi > 0.0)) {
      return false;
    }

    const double COX = EPS_OXIDE / model.tox; // F/m^2
    const double KP = model.kp.value_or(model.u0 * 1e-4 * COX);
    double gamma = model.gamma.value_or(0.0);
    double vto = model.vto.value_or(0.0);
    double xd = 0.0;
    const bool DOPED = model.nsub != 0.0;
    if (DOPED) {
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
        gamma = std::sqrt(2.0 * 11.70 * EPS_VACUUM * CHARGE * NSUB) / COX;
      }
      if (!model.vto) {
        const double FLAT_BAND = WORK_DIFFERENCE - model.nss * 1e4 * CHARGE / COX;
        vto = FLAT_BAND + TYPE * (gamma * std::sqrt(phi) + phi);
      }
      xd = std::sqrt((EPS_SILICON + EPS_SILICON) / (CHARGE * NSUB));
    }

    // From TNOM to the device temperature.
    const double VT = instance.temp * BOLTZMANN_OVER_CHARGE;
    const double RATIO = instance.temp / model.tnom;
    const double FACT = instance.temp / REFERENCE_KELVIN;
    const double GAP = gap(instance.temp);
    const double PB_TERM = potentialTerm(instance.temp, GAP);
    const double KP_T = KP / (RATIO * std::sqrt(RATIO));
    const double PHI_T = FACT * ((phi - PB_TERM_NOM) / FACT_NOM) + PB_TERM;
    const double VBI_T =
        vto - TYPE * (gamma * std::sqrt(phi)) + 0.5 * (GAP_NOM - GAP) + TYPE * 0.5 * (PHI_T - phi);
    const double SATURATION_FACTOR = std::exp(-GAP / VT + GAP_NOM / VT_NOM);
    const double IS_T = model.is * SATURATION_FACTOR;
    const double JS_T = model.js * SATURATION_FACTOR;
    const double PB_T = FACT * ((model.pb - PB_TERM_NOM) / FACT_NOM) + PB_TERM;
    // The model takes the root of both potentials; they fall as the device heats.
    if (!(PHI_T > 0.0) || !(PB_T > 0.0)) {
      return false;
    }

    // Geometry.
    const double OXIDE_CAP = COX * LEFF * instance.m * instance.w; // F
    MosfetLevel2Device d;
    d.sign = TYPE;
    d.beta = KP_T * instance.w * instance.m / LEFF;
    d.leff = LEFF;
    d.vbi = VBI_T * TYPE;
    d.phi = PHI_T;
    d.rootPhi = std::sqrt(PHI_T);
    d.rootPhi3 = PHI_T * d.rootPhi;
    d.gamma = gamma;
    d.xd = xd;
    d.xj = model.xj;
    // Against the oxide capacitance of all M devices together, as SPICE has it.
    d.narrow = 0.125 * model.delta * 2.0 * std::numbers::pi * EPS_SILICON / OXIDE_CAP * LEFF;
    d.eta = 1.0 + d.narrow;
    d.vt = VT;
    d.slope0 = 1.0 + CHARGE * model.nfs * 1e4 / OXIDE_CAP * instance.m * instance.w * LEFF;
    d.mobilityKnee = model.ucrit * 100.0 * EPS_SILICON / COX;
    d.uexp = model.uexp;
    d.mobility = model.u0 * 1e-4;
    d.vmax = model.vmax;
    d.xdv = xd / std::sqrt(model.neff);
    d.lambda = model.lambda;
    const double BUILT_IN_WIDTH = xd * std::sqrt(PB_T);
    d.punchLength = LEFF - BUILT_IN_WIDTH;
    d.punchWidth = DOPED ? BUILT_IN_WIDTH : 0.25e-6;
    if (JS_T == 0.0 || instance.ad == 0.0 || instance.as == 0.0) {
      d.isDrain = instance.m * IS_T;
      d.isSource = instance.m * IS_T;
    } else {
      d.isDrain = instance.m * JS_T * instance.ad;
      d.isSource = instance.m * JS_T * instance.as;
    }
    d.invEta = 1.0 / d.eta;
    d.halfOverPhi = 0.5 / PHI_T;
    d.invRootPhi3 = 1.0 / d.rootPhi3;
    d.shortChannel = (gamma > 0.0 || DOPED) && model.xj > 0.0;
    if (d.shortChannel) {
      d.widthOverXj = 2.0 * xd / model.xj;
      d.halfXjOverL = 0.5 * model.xj / LEFF;
    }
    if (gamma > 0.0) {
      const double GAMMA_ETA = gamma * d.invEta;
      d.fourOverGamma2 = 4.0 / (GAMMA_ETA * GAMMA_ETA);
    }
    d.halfOverL = 0.5 / LEFF;
    d.xdOverL = xd / LEFF;
    d.xdvOverL = d.xdv / LEFF;
    d.weak = model.nfs != 0.0;
    d.doped = DOPED;
    // A device is given out only with every quantity it keeps a finite
    // number: the saturation current taken above times its area or M, or a
    // potential from a card value at the edge of a double's range, can pass
    // every test above and not be one.
    if (!allFinite({d.beta,        d.leff,         d.vbi,         d.phi,
                    d.rootPhi,     d.rootPhi3,     d.gamma,       d.xd,
                    d.xj,          d.narrow,       d.eta,         d.vt,
                    d.slope0,      d.mobilityKnee, d.uexp,        d.mobility,
                    d.vmax,        d.xdv,          d.lambda,      d.punchWidth,
                    d.punchLength, d.isDrain,      d.isSource,    d.invEta,
                    d.halfOverPhi, d.invRootPhi3,  d.widthOverXj, d.halfXjOverL,
                    d.halfOverL,   d.xdOverL,      d.xdvOverL,    d.fourOverGamma2})) {
      return false;
    }
    if (!prepareMosfetCharge(model.charge, instance,
                             {.oxide = OXIDE_CAP,
                              .overlapWidth = instance.m * instance.w,
                              .overlapLength = instance.m * LEFF,
                              .potential = PB_T,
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
   * At vds of 1e-10 V or less the current, gm and gmbs are returned as zero
   * and gds as the channel's conductance at zero drain voltage.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static Channel channel(double vgs, double vds, double vbs,
                                       const MosfetLevel2Device& d) noexcept {
    Channel out;
    const double PHI_MINUS_VBS = d.phi - vbs;

    // Root of the surface potential less the body voltage, at the source end
    // and at the drain end. Forward of zero the root is continued by a curve
    // that stays positive.
    const bool SOURCE_REVERSE = vbs <= 0.0;
    const bool DRAIN_REVERSE = vbs - vds <= 0.0;
    const double DRAIN_ARG = PHI_MINUS_VBS + vds;
    const double SARG =
        SOURCE_REVERSE ? std::sqrt(PHI_MINUS_VBS) : d.rootPhi / (1.0 + d.halfOverPhi * vbs);
    double barg =
        DRAIN_REVERSE ? std::sqrt(DRAIN_ARG) : d.rootPhi / (1.0 + d.halfOverPhi * (vbs - vds));

    // Threshold: the narrow-channel term, then the body term with the gate's
    // share of the depletion charge reduced by the junctions' at each end.
    const double VBIN = d.vbi + d.narrow * PHI_MINUS_VBS;
    double gammaShort = d.gamma;
    double rootSource = 1.0;
    double rootDrain = 1.0;
    if (d.shortChannel) {
      rootSource = std::sqrt(1.0 + d.widthOverXj * SARG);
      rootDrain = std::sqrt(1.0 + d.widthOverXj * barg);
      gammaShort =
          d.gamma * (1.0 - d.halfXjOverL * (rootSource - 1.0) - d.halfXjOverL * (rootDrain - 1.0));
    }
    double von = VBIN + gammaShort * SARG;
    if (!d.weak && vgs <= VBIN) {
      out.von = von;
      return out; // cut off
    }

    // First derivatives of the two roots in the body voltage, and of gamma.
    const double SARG_OVER_PHI3 = SARG * d.invRootPhi3;
    const double DSARG_DB = SOURCE_REVERSE ? -0.5 / SARG : -0.5 * SARG * SARG_OVER_PHI3;
    double dbargDb = DRAIN_REVERSE ? -0.5 / barg : -0.5 * barg * (barg * d.invRootPhi3);
    double dgammaDvbs = 0.0;
    double dgammaDvds = 0.0;
    double invRootSource = 1.0;
    double invRootDrain = 1.0;
    if (d.shortChannel) {
      invRootSource = 1.0 / rootSource;
      invRootDrain = 1.0 / rootDrain;
      const double DSHARE_SOURCE = d.halfOverL * d.xd * DSARG_DB * invRootSource;
      const double DSHARE_DRAIN = d.halfOverL * d.xd * dbargDb * invRootDrain;
      dgammaDvbs = -d.gamma * (DSHARE_SOURCE + DSHARE_DRAIN);
      dgammaDvds = d.gamma * DSHARE_DRAIN;
    }

    // With weak inversion the turn-on voltage is the threshold plus a slope
    // factor's thermal voltages, and the factor moves with the depletion
    // capacitance under the gate.
    double slope = 1.0;
    if (d.weak) {
      slope = d.slope0 - (gammaShort * DSARG_DB + dgammaDvbs * SARG) + d.narrow;
      von += d.vt * slope;
    }
    out.von = von;
    const double VGST = vgs - von;
    const bool BELOW_TURN_ON = d.weak && vgs <= von;
    const bool MOBILITY_FALLS = d.uexp != 0.0 && VGST > d.mobilityKnee;

    // The turn-on voltage's derivatives. Those of the slope factor take the
    // roots' second derivatives; they are read below turn-on and by the
    // mobility's derivative.
    double dvonDvbs = -d.narrow + dgammaDvbs * SARG + gammaShort * DSARG_DB;
    double dvonDvds = 0.0;
    double dslopeDvbs = 0.0;
    double dslopeDvds = 0.0;
    if (d.weak && (BELOW_TURN_ON || MOBILITY_FALLS)) {
      const double D2SARG_DB2 =
          SOURCE_REVERSE ? 0.5 * DSARG_DB / PHI_MINUS_VBS : -DSARG_DB * SARG_OVER_PHI3;
      double d2gammaDvbs2 = 0.0;
      if (d.shortChannel) {
        const double D2BARG_DB2 =
            DRAIN_REVERSE ? 0.5 * dbargDb / DRAIN_ARG : -dbargDb * (barg * d.invRootPhi3);
        const double XD_OVER_XJ = 0.5 * d.widthOverXj;
        const double D2_SOURCE =
            -d.xdOverL *
            (D2SARG_DB2 + DSARG_DB * DSARG_DB * XD_OVER_XJ * invRootSource * invRootSource) *
            invRootSource;
        const double D2_DRAIN =
            -d.xdOverL *
            (D2BARG_DB2 + dbargDb * dbargDb * XD_OVER_XJ * invRootDrain * invRootDrain) *
            invRootDrain;
        d2gammaDvbs2 = -0.5 * d.gamma * (D2_SOURCE + D2_DRAIN);
      }
      dslopeDvbs = 2.0 * dgammaDvbs * DSARG_DB + gammaShort * D2SARG_DB2 + d2gammaDvbs2 * SARG;
      dvonDvbs += d.vt * dslopeDvbs;
      dslopeDvds = dgammaDvds * DSARG_DB;
      dvonDvds = dgammaDvds * SARG + d.vt * dslopeDvds;
    }

    const double SARG2 = SARG * SARG;
    const double SARG3 = SARG2 * SARG;
    double body = barg * barg * barg - SARG3;
    double dbodyTerm = 2.0 * gammaShort * (barg * barg * dbargDb - SARG2 * DSARG_DB);

    // Mobility falls as a power of the gate's drive above the knee. Its
    // derivatives are kept as fractions of the mobility.
    double mobilityFactor = 1.0;
    double mobilityDvgs = 0.0;
    double mobilityDvbs = 0.0;
    if (MOBILITY_FALLS) {
      const double INV_VGST = 1.0 / VGST;
      mobilityFactor = std::pow(d.mobilityKnee * INV_VGST, d.uexp);
      mobilityDvgs = -d.uexp * INV_VGST;
      mobilityDvbs = -mobilityDvgs * dvonDvbs;
    }

    // Saturation voltage: where the channel charge at the drain end is zero.
    const double VGSX = d.weak ? std::max(vgs, von) : vgs;
    const double GAMMA_ETA = gammaShort * d.invEta;
    const double DRIVE = (VGSX - VBIN) * d.invEta;
    double vdsat = 0.0;
    double dvdsatDvgs = 0.0;
    double dvdsatDvbs = 0.0;
    if (GAMMA_ETA > 0.0) {
      const double GAMMA2 = GAMMA_ETA * GAMMA_ETA;
      const double ARGV = DRIVE + PHI_MINUS_VBS;
      if (ARGV > 0.0) {
        const double INV_GAMMA_ETA = d.shortChannel ? 1.0 / GAMMA_ETA : 0.0;
        const double ROOT =
            std::sqrt(1.0 + (d.shortChannel ? 4.0 * ARGV * (INV_GAMMA_ETA * INV_GAMMA_ETA)
                                            : d.fourOverGamma2 * ARGV));
        const double INV_ROOT = 1.0 / ROOT;
        vdsat = std::max(DRIVE + GAMMA2 * (1.0 - ROOT) * 0.5, 0.0);
        dvdsatDvgs = (1.0 - INV_ROOT) * d.invEta;
        dvdsatDvbs = INV_ROOT + d.narrow * dvdsatDvgs;
        if (d.shortChannel) {
          dvdsatDvbs += (GAMMA_ETA * (1.0 - ROOT) + 2.0 * ARGV * INV_ROOT * INV_GAMMA_ETA) *
                        d.invEta * dgammaDvbs;
        }
      }
    } else {
      vdsat = std::max(DRIVE, 0.0);
      dvdsatDvgs = 1.0;
    }
    const double MOBILITY = d.mobility * mobilityFactor;
    double invMobility = 0.0;
    if (d.vmax > 0.0) {
      invMobility = 1.0 / MOBILITY;
      // With a limiting velocity the saturation voltage is where the carriers
      // reach it: the smallest positive root of a quartic in the root of the
      // surface potential at the drain end.
      double root = 0.0;
      if (velocityLimitedRoot(DRIVE + PHI_MINUS_VBS, PHI_MINUS_VBS, d.vmax * d.leff * invMobility,
                              GAMMA_ETA, SARG3, root)) {
        vdsat = root * root - PHI_MINUS_VBS;
      }
    }
    out.vdsat = vdsat;

    // The root and the bulk charge at the saturation point, where a region
    // reads them: saturation, and the limiting velocity's derivatives.
    const bool SATURATED = vds > vdsat;
    double bsarg = 0.0;
    double dbsargDb = 0.0;
    double bodySat = 0.0;
    double dbodySatTerm = 0.0;
    if (vds != 0.0 && (SATURATED || d.vmax > 0.0)) {
      if (vbs - vdsat <= 0.0) {
        bsarg = std::sqrt(vdsat + PHI_MINUS_VBS);
        dbsargDb = -0.5 / bsarg;
      } else {
        bsarg = d.rootPhi / (1.0 + d.halfOverPhi * (vbs - vdsat));
        dbsargDb = -0.5 * bsarg * bsarg * d.invRootPhi3;
      }
      bodySat = bsarg * bsarg * bsarg - SARG3;
      dbodySatTerm = 2.0 * gammaShort * (bsarg * bsarg * dbsargDb - SARG2 * DSARG_DB);
    }

    // Channel-length modulation. The length is computed from the drain's
    // depletion width only when none is given and the doping is.
    double lambda = d.lambda;
    double dlDvgs = 0.0;
    double dlDvds = 0.0;
    double dlDvbs = 0.0;
    if (vds != 0.0) {
      const bool COMPUTED = d.doped && !(lambda > 0.0);
      double dlDvdsat = 0.0;
      if (d.vmax <= 0.0) {
        if (COMPUTED) {
          const double ARGV = (vds - vdsat) * 0.25;
          const double ROOT = std::sqrt(1.0 + ARGV * ARGV);
          lambda = d.xdOverL / vds * std::sqrt(ARGV + ROOT);
          dlDvdsat = vds * lambda / (8.0 * ROOT);
        }
      } else {
        const double ARGV = DRIVE - vdsat;
        const double XLV = 0.5 * d.vmax * d.xdv * invMobility;
        const double CHANNEL_CHARGE = ARGV - gammaShort * bsarg;
        const double DCHARGE_DVDSAT = -1.0 + gammaShort * dbsargDb;
        const double VL = d.vmax * d.leff;
        const double DF_DVDSAT = VL * DCHARGE_DVDSAT - MOBILITY * CHANNEL_CHARGE;
        const double DF_DVGS = (VL - MOBILITY * vdsat) * d.invEta;
        const double DF_DVBS =
            -VL * (1.0 + DCHARGE_DVDSAT - d.narrow * d.invEta) +
            MOBILITY * (dbodySatTerm - dgammaDvbs * bodySat * TWO_THIRDS) * d.invEta;
        const double NEG_INV_DF_DVDSAT = -1.0 / DF_DVDSAT;
        dvdsatDvgs = DF_DVGS * NEG_INV_DF_DVDSAT;
        dvdsatDvbs = DF_DVBS * NEG_INV_DF_DVDSAT;
        if (COMPUTED) {
          const double XLS = std::sqrt(XLV * XLV + std::max(vds - vdsat, 0.0));
          lambda = d.xdvOverL / vds * (XLS - XLV);
          dlDvdsat = d.xdvOverL / (2.0 * XLS);
        }
      }
      if (COMPUTED) {
        dlDvgs = dlDvdsat * dvdsatDvgs;
        dlDvds = -lambda + dlDvdsat;
        dlDvbs = dlDvdsat * dvdsatDvbs;
      }
    }

    // The shortened channel is not let below the punch-through width.
    double lengthFactor = 1.0 - lambda * vds;
    dlDvds = -lambda - dlDvds;
    if (d.leff * lengthFactor < d.punchWidth) {
      const double SHORTENED = lambda * vds * d.leff;
      const double HELD = d.punchWidth / (1.0 + (SHORTENED - d.punchLength) / d.punchWidth);
      lengthFactor = HELD / d.leff;
      const double RATIO = HELD / d.punchWidth;
      const double DFACT = RATIO * RATIO;
      dlDvgs *= DFACT;
      dlDvds *= DFACT;
      dlDvbs *= DFACT;
    }
    const double INV_LENGTH = 1.0 / lengthFactor;
    const double BETA = d.beta * mobilityFactor * INV_LENGTH;

    if (vds <= 1e-10) {
      // No drain voltage: no current, and the conductance of the channel.
      if (vgs <= von) {
        if (d.weak) {
          out.gds =
              BETA * (von - VBIN - gammaShort * SARG) * std::exp((vgs - von) / (d.vt * slope));
        }
      } else {
        out.gds = BETA * (vgs - VBIN - gammaShort * SARG);
      }
      return out;
    }

    if (BELOW_TURN_ON) {
      // Weak inversion: the current at turn-on, falling exponentially with
      // the gate below it. Without a saturation voltage there is none.
      if (vdsat <= 0.0) {
        return out;
      }
      const double VDSON = std::min(vdsat, vds);
      if (SATURATED) {
        barg = bsarg;
        dbargDb = dbsargDb;
        body = bodySat;
        dbodyTerm = dbodySatTerm;
      }
      const double ID_ON =
          BETA * ((von - VBIN - d.eta * VDSON * 0.5) * VDSON - gammaShort * body * TWO_THIRDS);
      const double DID_DVDS = BETA * (von - VBIN - d.eta * VDSON - gammaShort * barg);
      double gdsOn = -ID_ON * dlDvds * INV_LENGTH - BETA * dgammaDvds * body * TWO_THIRDS;
      if (vds < vdsat) {
        gdsOn += DID_DVDS;
      }
      double gbsOn =
          -ID_ON * dlDvbs * INV_LENGTH +
          BETA * (dvonDvbs * VDSON + d.narrow * VDSON - dgammaDvbs * body * TWO_THIRDS - dbodyTerm);
      if (SATURATED) {
        gbsOn += DID_DVDS * dvdsatDvbs;
      }
      const double INV_SLOPE_VT = 1.0 / (d.vt * slope);
      const double EXPG = std::exp(INV_SLOPE_VT * (vgs - von));
      out.id = ID_ON * EXPG;
      const double GM_WEAK = out.id * INV_SLOPE_VT;
      out.gm = GM_WEAK;
      if (SATURATED) {
        out.gm = GM_WEAK + DID_DVDS * dvdsatDvgs * EXPG;
      }
      const double T = GM_WEAK * (vgs - von) / slope;
      out.gds = gdsOn * EXPG - out.gm * dvonDvds - T * dslopeDvds;
      out.gmbs = gbsOn * EXPG - out.gm * dvonDvbs - T * dslopeDvbs;
      return out;
    }

    if (!SATURATED) {
      // Linear region.
      out.id = BETA * ((vgs - VBIN - d.eta * vds * 0.5) * vds - gammaShort * body * TWO_THIRDS);
      out.gm = out.id * (mobilityDvgs - dlDvgs * INV_LENGTH) + BETA * vds;
      out.gds =
          out.id * (-dlDvds * INV_LENGTH) +
          BETA * (vgs - VBIN - d.eta * vds - gammaShort * barg - dgammaDvds * body * TWO_THIRDS);
      out.gmbs = out.id * (mobilityDvbs - dlDvbs * INV_LENGTH) -
                 BETA * (dbodyTerm + dgammaDvbs * body * TWO_THIRDS - d.narrow * vds);
    } else {
      // Saturation: the linear-region current at the saturation voltage.
      const double AT_VDSAT = vgs - VBIN - d.eta * vdsat - gammaShort * bsarg;
      out.id =
          BETA * ((vgs - VBIN - d.eta * vdsat * 0.5) * vdsat - gammaShort * bodySat * TWO_THIRDS);
      out.gm = out.id * (mobilityDvgs - dlDvgs * INV_LENGTH) + BETA * vdsat +
               BETA * AT_VDSAT * dvdsatDvgs;
      out.gds = -out.id * dlDvds * INV_LENGTH - BETA * dgammaDvds * bodySat * TWO_THIRDS;
      out.gmbs = out.id * (mobilityDvbs - dlDvbs * INV_LENGTH) -
                 BETA * (dbodySatTerm + dgammaDvbs * bodySat * TWO_THIRDS - d.narrow * vdsat) +
                 BETA * AT_VDSAT * dvdsatDvbs;
    }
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
                                          const MosfetLevel2Device& d,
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
  static constexpr double INTRINSIC = 1.45e16; ///< Intrinsic carriers (1/m^3).
  static constexpr double THIRD = 1.0 / 3.0;
  static constexpr double TWO_THIRDS = 2.0 / 3.0;
  static constexpr double FOUR_THIRDS = 4.0 / 3.0;
  static constexpr double TWENTY_SEVENTH = 1.0 / 27.0;

  /// A bulk junction: an ideal diode with gmin across it. Below three thermal
  /// voltages of reverse bias the diode's current is taken as its saturation
  /// current.
  static void junction(double v, double saturation, double vt, double gmin, double& current,
                       double& conductance) noexcept {
    if (v == 0.0) {
      // No voltage, no current: the exponential is one.
      conductance = saturation / vt + gmin;
      current = 0.0;
    } else if (v <= -3.0 * vt) {
      conductance = gmin;
      current = gmin * v - saturation;
    } else {
      const double E = std::exp(std::min(MAX_EXPONENT, v / vt));
      conductance = saturation * E / vt + gmin;
      current = saturation * (E - 1.0) + gmin * v;
    }
  }

  /**
   * @brief Root of the surface potential at the drain end where the carriers
   *        reach their limiting velocity.
   *
   * Solves x^4 + a1 x^3 + b1 x^2 + c1 x + d1 = 0 through its resolvent cubic
   * and two quadratics, and takes the smallest positive root that satisfies
   * the quartic to 1e-6.
   *
   * @param v1 Gate drive over eta plus the surface potential less the body voltage (V).
   * @param v2 Surface potential less the body voltage (V).
   * @param xv Limiting velocity times channel length over mobility (V).
   * @param gamma Body parameter over eta (V^0.5).
   * @param sarg3 Cube of the root at the source end.
   * @param root Receives the root.
   * @return Whether a root was found.
   */
  [[nodiscard]] static bool velocityLimitedRoot(double v1, double v2, double xv, double gamma,
                                                double sarg3, double& root) noexcept {
    const double A1 = gamma * FOUR_THIRDS;
    const double B1 = -2.0 * (v1 + xv);
    const double C1 = -2.0 * gamma * xv;
    const double D1 = 2.0 * v1 * (v2 + xv) - v2 * v2 - FOUR_THIRDS * gamma * sarg3;
    const double A = -B1;
    const double B = A1 * C1 - 4.0 * D1;
    const double C = -D1 * (A1 * A1 - 4.0 * B1) - C1 * C1;
    const double THIRD_A = A * THIRD;
    const double R = -A * THIRD_A + B;
    const double S = 2.0 * A * A * A * TWENTY_SEVENTH - THIRD_A * B + C;
    const double S2 = S * S;
    const double P = S2 / 4.0 + R * R * R * TWENTY_SEVENTH;
    const double P0 = std::fabs(P);
    const double P2 = std::sqrt(P0);
    // The resolvent's root keeps its divisions by 3. On the threshold the
    // quartic is ill-conditioned, and a difference in the last place of this
    // root shows in the current there.
    double y3 = 0.0;
    if (P < 0.0) {
      const double RO = std::cbrt(std::sqrt(S2 / 4.0 + P0));
      const double FI = std::atan(-2.0 * P2 / S);
      y3 = 2.0 * RO * std::cos(FI / 3.0) - A / 3.0;
    } else {
      const double P3 = std::cbrt(std::fabs(-S / 2.0 + P2));
      const double P4 = std::cbrt(std::fabs(-S / 2.0 - P2));
      y3 = P3 + P4 - A / 3.0;
    }
    const double A3 = std::sqrt(A1 * A1 / 4.0 - B1 + y3);
    const double B3 = std::sqrt(y3 * y3 / 4.0 - D1);
    static constexpr std::array<double, 4> SIGN_A = {1.0, -1.0, 1.0, -1.0};
    static constexpr std::array<double, 4> SIGN_B = {1.0, 1.0, -1.0, -1.0};
    bool found = false;
    for (std::size_t i = 0; i < SIGN_A.size(); ++i) {
      const double A4 = A1 / 2.0 + SIGN_A[i] * A3;
      const double B4 = y3 / 2.0 + SIGN_B[i] * B3;
      const double DELTA = A4 * A4 / 4.0 - B4;
      if (DELTA < 0.0) {
        continue;
      }
      const double ROOT_DELTA = std::sqrt(DELTA);
      for (const double X : {-A4 / 2.0 + ROOT_DELTA, -A4 / 2.0 - ROOT_DELTA}) {
        if (X <= 0.0) {
          continue;
        }
        const double POLY = X * X * X * X + A1 * X * X * X + B1 * X * X + C1 * X + D1;
        if (std::fabs(POLY) > 1.0e-6) {
          continue;
        }
        if (!found || X < root) {
          root = X;
        }
        found = true;
      }
    }
    return found;
  }
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETLEVEL2_HPP
