#ifndef APEX_MOSFETBSIM3_HPP
#define APEX_MOSFETBSIM3_HPP
/**
 * @file MosfetBsim3.hpp
 * @brief BSIM3v3.3 MOSFET: the static currents of the channel, of impact
 *        ionization and of the two bulk junctions, and the charge the device
 *        stores, with their derivatives.
 *
 * The model takes a BSIM3 `.model` card (SPICE LEVEL=8, VERSION=3.3.0) by its
 * own parameter names and units and gives the currents an ngspice device of
 * that card carries at the same terminal voltages, and the charges it
 * stores there. Where levels 1 to 3 join
 * regions of operation at corners, BSIM3 is one expression from weak
 * inversion to strong and from the linear region to saturation, smooth in
 * every terminal voltage. It has:
 *
 * - a threshold that moves with the body bias through two coefficients (K1,
 *   K2), rises along a laterally non-uniform channel (NLX) and in a narrow
 *   one (K3, W0), falls in a short one (DVT0, DVT1, DVT2 and the narrow
 *   channel's DVT0W, DVT1W, DVT2W) and falls with the drain voltage (ETA0,
 *   ETAB, DSUB);
 * - a gate drive that passes smoothly from the subthreshold exponential to
 *   vgs - vth, with the subthreshold slope set by the depletion and coupling
 *   capacitances (NFACTOR, CDSC, CDSCB, CDSCD, CIT, VOFF);
 * - the gate voltage lost across a depleted polysilicon gate (NGATE);
 * - mobility that falls with the vertical field in one of three forms
 *   (MOBMOD, UA, UB, UC);
 * - carrier velocity saturation (VSAT), the bulk charge along the channel
 *   (A0, AGS, B0, B1, KETA) and a saturation voltage that includes the source
 *   and drain resistance (RDSW, PRWG, PRWB, WR);
 * - a channel that narrows with bias (DWG, DWB);
 * - output resistance in saturation from channel-length modulation (PCLM),
 *   the drain's hold on the barrier (PDIBLC1, PDIBLC2, PDIBLCB, DROUT) and the
 *   body current's effect on the threshold (PSCBE1, PSCBE2);
 * - the substrate current of impact ionization (ALPHA0, ALPHA1, BETA0);
 * - every parameter's change with temperature, and with the channel's size
 *   through the three binning coefficients each binnable parameter carries;
 * - the charge of the channel by the charge-thickness form (CAPMOD 3): the
 *   inversion charge at a finite depth below the oxide (ACDE, MOIN), a
 *   turn-on of its own (NOFF, VOFFCV), a length and width of its own (DLC,
 *   DWC and their size terms), a bulk charge factor that rises in a short
 *   channel (CLC, CLE), and its division between drain and source (XPART);
 * - the gate's overlaps of source, drain and bulk (CGSO, CGDO, CGBO, CF)
 *   with a lightly doped region at each end that a negative voltage
 *   depletes (CGSL, CGDL, CKAPPA);
 * - the two bulk junctions' depletion charge: bottom, sidewall and the
 *   sidewall along the gate, each with a built-in potential and grading of
 *   its own and a change with temperature (CJ, MJ, PB, CJSW, MJSW, PBSW,
 *   CJSWG, MJSWG, PBSWG, TCJ, TCJSW, TCJSWG, TPB, TPBSW, TPBSWG).
 *
 * Use is in two steps. `prepare()` turns a card and one transistor's
 * geometry and temperature into a `MosfetBsim3Device`: everything that does
 * not depend on the terminal voltages, computed once. `evaluate()` then
 * gives the currents and derivatives at a set of voltages from that device
 * alone, which is what a Newton iteration repeats, and `stored()` the
 * charges of the gate, bulk and drain terminals there with their
 * capacitances.
 *
 * Not in the model: the capacitance forms CAPMOD 0, 1 and 2, the
 * non-quasi-static model, noise, the sheet resistance RSH with its two
 * internal nodes, the area calculation methods other than ACM=0, the
 * parameter clamps of PARAMCHK=1, and the choice of a card among several by
 * LMIN, LMAX, WMIN and WMAX. A circuit that needs series resistances adds
 * them around the device.
 *
 * The derivatives are the model's own expressions. The README of this
 * library gives the cards and bias grid over which currents, charges and
 * derivatives were compared with ngspice and the largest difference found,
 * and where a derivative is not the slope of its current or charge.
 *
 * RT-safety: RT-safe (static functions, no allocations).
 * Thread-safety: Safe (stateless, pure functions).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3Model.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"
#include "src/utilities/compatibility/inc/compat_attributes.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace sim::electronics::devices::nonlinear {

/// One transistor of a card: BSIM3's instance parameters and defaults.
struct MosfetBsim3Instance {
  double w = 5.0e-6;    ///< W: drawn channel width (m).
  double l = 5.0e-6;    ///< L: drawn channel length (m).
  double m = 1.0;       ///< M: number of devices in parallel.
  double ad = 0.0;      ///< AD: drain diffusion area (m^2).
  double as = 0.0;      ///< AS: source diffusion area (m^2).
  double pd = 0.0;      ///< PD: drain diffusion perimeter (m).
  double ps = 0.0;      ///< PS: source diffusion perimeter (m).
  double delvto = 0.0;  ///< DELVTO: threshold shift of this transistor (V).
  double mulu0 = 1.0;   ///< MULU0: mobility multiplier of this transistor.
  double temp = 300.15; ///< Device temperature (K).
};

/**
 * @brief What of a channel's evaluation depends on the body bias alone:
 *        `MosfetBsim3::body()` computes it and `channel()` reads it.
 *
 * "Body bias" below is the effective one, vbs kept above the card's bound.
 */
struct MosfetBsim3Body {
  double vbseff = 0.0;          ///< Effective body bias (V).
  double dvbseffDvbs = 0.0;     ///< Its derivative with vbs.
  double theta0 = 0.0;          ///< Short-channel roll-off of the threshold.
  double dtheta0Db = 0.0;       ///< Its derivative with the body bias.
  double vth = 0.0;             ///< Threshold with no drain voltage (V).
  double dvthDb = 0.0;          ///< Its derivative with the body bias.
  double dibl = 0.0;            ///< Threshold's fall per volt of drain voltage.
  double ddiblDb = 0.0;         ///< Its derivative with the body bias (1/V).
  double depletionCap = 0.0;    ///< NFACTOR times the depletion capacitance (F/m^2).
  double ddepletionCapDb = 0.0; ///< Its derivative with the body bias.
  double couplingCap = 0.0;     ///< CDSC + CDSCB vbseff (F/m^2).
  double cdscbTheta = 0.0;      ///< CDSCB times the roll-off.
  double dnDd = 0.0;            ///< Swing factor's rise per volt of drain voltage (1/V).
  double dwbRise = 0.0;         ///< DWB times the rise of sqrt(phi - vbseff) over sqrt(phi) (m).
  double dweffDb = 0.0;         ///< Derivative of the channel width with the body bias (m/V).
  double prwbRise = 0.0;        ///< PRWB times the same rise.
  double drdsDb = 0.0;          ///< Derivative of the series resistance with the body bias.
  double abulk0 = 0.0;          ///< Bulk charge factor at no gate drive, before KETA.
  double dabulk0Db = 0.0;       ///< Its derivative with the body bias.
  double dabulkDg = 0.0;        ///< Bulk charge factor's change per volt of gate drive (1/V).
  double dabulkDgDb = 0.0;      ///< That change's derivative with the body bias.
  double ketaFactor = 1.0;      ///< KETA's factor on the bulk charge factor.
  double dketaFactorDb = 0.0;   ///< Its derivative with the body bias.
  double mobility = 0.0;        ///< UA + UC vbseff (MOBMOD 1 and 2), 1 + UC vbseff (MOBMOD 3).
  double routFactor = 1.0;      ///< PDIBLCB's factor on the Early voltage of the drain's hold.
  double droutFactorDb = 0.0;   ///< Minus its derivative with the body bias.
};

/// A bulk junction's capacitance at no bias, in its three parts (F).
struct MosfetBsim3JunctionCaps {
  double bottom = 0.0;       ///< Of the diffusion's area.
  double sidewall = 0.0;     ///< Of its perimeter away from the gate.
  double gateSidewall = 0.0; ///< Of its perimeter along the gate.
};

/**
 * @brief The charge-storage part of a prepared transistor, for one of the M
 *        devices: what `prepare()` computes from the card's capacitance
 *        parameters and `stored()` reads.
 */
struct MosfetBsim3ChargeDevice {
  bool channel = true; ///< The channel stores charge: XPART is not negative.
  int partition = 0;   ///< How its charge divides in saturation: 0 is 40/60, 1 is 50/50, 2 is
                       ///< 0/100 between drain and source.
  double coxWL = 0.0;  ///< cox times the charge's own width and length (F).
  double tox = 0.0;    ///< Gate oxide thickness (m).
  double vfbzb = 0.0;  ///< Flat-band voltage at no bias, of this transistor (V).
  double noff = 0.0;   ///< Width of the charge's turn-on, in swing factors.
  double voffcv = 0.0; ///< Shift of the charge's turn-on (V).
  double acde = 0.0;   ///< Growth of the charge's depth below inversion, at this doping (m/V).
  double ldeb = 0.0;   ///< A third of the Debye length (m).
  double surfaceScale = 0.0; ///< MOIN vtm K1ox^2, the gate drive scale of the surface
                             ///< potential's rise (V^2); 0.25 MOIN vtm when K1ox is not positive.
  double surfaceRoot = 0.0;  ///< K1ox sqrt(phi) (V); 0.5 sqrt(phi) when K1ox is not positive.
  double abulkFactor = 1.0;  ///< 1 + (CLC / L)^CLE: the charge's bulk charge factor over the
                             ///< current's.

  double cgso = 0.0;   ///< Gate-source overlap and fringe (F).
  double cgdo = 0.0;   ///< Gate-drain overlap and fringe (F).
  double cgbo = 0.0;   ///< Gate-bulk overlap (F).
  double cgsl = 0.0;   ///< Gate-source overlap over the lightly doped region (F).
  double cgdl = 0.0;   ///< The same at the drain (F).
  double ckappa = 0.0; ///< Voltage scale of that region's depletion (V).

  MosfetBsim3JunctionCaps drain;  ///< Bulk-drain junction.
  MosfetBsim3JunctionCaps source; ///< Bulk-source junction.
  double pb = 1.0;                ///< Built-in potential of a junction's bottom at temperature (V).
  double pbsw = 1.0;              ///< Of its sidewall (V).
  double pbswg = 1.0;             ///< Of its sidewall along the gate (V).
  double mj = 0.5;                ///< Grading coefficient of a junction's bottom.
  double mjsw = 0.33;             ///< Of its sidewall.
  double mjswg = 0.33;            ///< Of its sidewall along the gate.
};

/**
 * @brief The charge of a channel at one bias, for one of the M devices, in
 *        the frame of the acting drain and source.
 *
 * Three charges, the source's being minus their sum, and each one's
 * derivative with the gate, acting drain and acting source voltages; the
 * derivative with the bulk voltage is minus the three's sum.
 */
struct MosfetBsim3ChannelCharge {
  double gate = 0.0;  ///< Charge on the gate (C).
  double bulk = 0.0;  ///< Charge in the bulk under it (C).
  double drain = 0.0; ///< The acting drain's share of the channel's charge (C).
  double cgg = 0.0;   ///< d gate / d vg (F).
  double cgd = 0.0;   ///< d gate / d vd (F).
  double cgs = 0.0;   ///< d gate / d vs (F).
  double cbg = 0.0;   ///< d bulk / d vg (F).
  double cbd = 0.0;   ///< d bulk / d vd (F).
  double cbs = 0.0;   ///< d bulk / d vs (F).
  double cdg = 0.0;   ///< d drain / d vg (F).
  double cdd = 0.0;   ///< d drain / d vd (F).
  double cds = 0.0;   ///< d drain / d vs (F).
};

/**
 * @brief What a device stores at its four terminal voltages, of the M
 *        devices together and in the frame of an N-channel device.
 *
 * The charges are those of the gate, bulk and drain terminals: the channel's,
 * the overlaps' and the two junctions' together. The source terminal holds
 * minus their sum. Each has the model's expression for its derivative with
 * the gate, drain and source terminal voltages; with the bulk voltage it is
 * minus the three's sum.
 */
struct MosfetBsim3Stored {
  double gate = 0.0;  ///< Charge on the gate terminal (C).
  double bulk = 0.0;  ///< On the bulk terminal (C).
  double drain = 0.0; ///< On the drain terminal (C).
  double cgg = 0.0;   ///< d gate / d vg (F).
  double cgd = 0.0;   ///< d gate / d vd (F).
  double cgs = 0.0;   ///< d gate / d vs (F).
  double cbg = 0.0;   ///< d bulk / d vg (F).
  double cbd = 0.0;   ///< d bulk / d vd (F).
  double cbs = 0.0;   ///< d bulk / d vs (F).
  double cdg = 0.0;   ///< d drain / d vg (F).
  double cdd = 0.0;   ///< d drain / d vd (F).
  double cds = 0.0;   ///< d drain / d vs (F).

  MosfetBsim3ChannelCharge channel; ///< The channel's part, between its acting ends.
  bool reversed = false;            ///< The source terminal acts as the drain.
  double capbd = 0.0;               ///< Bulk-drain junction capacitance (F).
  double capbs = 0.0;               ///< Bulk-source junction capacitance (F).
};

/**
 * @brief One transistor ready to evaluate: what `prepare()` computes from a
 *        card and an instance and `evaluate()` reads.
 *
 * Voltages inside are of an N-channel device; `sign` carries the polarity.
 * Parameters are at the device's size and temperature.
 */
struct MosfetBsim3Device {
  double sign = 1.0; ///< +1 N-channel, -1 P-channel.
  double m = 1.0;    ///< Devices in parallel.
  int mobMod = 1;    ///< Form of the mobility's fall with the field.

  double leff = 0.0;     ///< Channel length (m).
  double weff = 0.0;     ///< Channel width at no bias (m).
  double cox = 0.0;      ///< Oxide capacitance per area (F/m^2).
  double invCox = 0.0;   ///< 1 / cox.
  double coxOverL = 0.0; ///< cox / Leff.
  double invTox = 0.0;   ///< 1 / TOX (1/m).
  double factor1 = 0.0;  ///< sqrt(eps_si / eps_ox TOX) (m^0.5).
  double vtm = 0.0;      ///< Thermal voltage (V).
  double twoVtm = 0.0;   ///< 2 vtm.

  double vbsc = 0.0;         ///< Lower bound of the body bias (V).
  double phi = 0.0;          ///< Surface potential (V).
  double sqrtPhi = 0.0;      ///< sqrt(phi).
  double phis3 = 0.0;        ///< phi sqrt(phi).
  double invPhis3 = 0.0;     ///< Its reciprocal.
  double xdepSlope = 0.0;    ///< Depletion width at no body bias over sqrt(phi) (m/V^0.5).
  double invXdepSlope = 0.0; ///< Its reciprocal.

  double vbiLessPhi = 0.0;   ///< Built-in potential of the junctions less phi (V).
  double dvt0 = 0.0;         ///< Short-channel coefficient.
  double dvt2 = 0.0;         ///< Its body bias coefficient (1/V).
  double shortArg = 0.0;     ///< -DVT1 Leff / 2.
  double dvt0w = 0.0;        ///< Narrow-channel coefficient at short length.
  double dvt2w = 0.0;        ///< Its body bias coefficient (1/V).
  double narrowArg = 0.0;    ///< -DVT1W Weff Leff / 2.
  double vthBase = 0.0;      ///< VTH0 less K1 sqrt(phi) (V).
  double k1ox = 0.0;         ///< K1 TOX / TOXM.
  double k2ox = 0.0;         ///< K2 TOX / TOXM.
  double k3 = 0.0;           ///< Narrow-width coefficient.
  double k3b = 0.0;          ///< Its body bias coefficient.
  double narrow = 0.0;       ///< TOX phi / (Weff + W0).
  double k3bNarrow = 0.0;    ///< K3B times it.
  double lateralShift = 0.0; ///< Threshold rise of the non-uniform lateral doping (V).
  double kt1Size = 0.0;      ///< KT1 + KT1L / Leff.
  double kt2 = 0.0;          ///< Body bias coefficient of the threshold's temperature shift.
  double kt2Temp = 0.0;      ///< KT2 times the temperature ratio less one.
  double tempRatio = 0.0;    ///< Device temperature over TNOM, less one.
  double eta0 = 0.0;         ///< The drain's lowering of the threshold.
  double etab = 0.0;         ///< Its body bias coefficient (1/V).
  double theta0vb0 = 0.0;    ///< Its fall with the channel length.

  double nfactorEps = 0.0;  ///< NFACTOR eps_si (F/m).
  double cdsc = 0.0;        ///< Coupling capacitance (F/m^2).
  double cdscb = 0.0;       ///< Its body bias sensitivity.
  double cdscd = 0.0;       ///< Its drain bias sensitivity.
  double cit = 0.0;         ///< Interface state capacitance (F/m^2).
  double voff = 0.0;        ///< Subthreshold offset voltage (V).
  double twoVoff = 0.0;     ///< 2 VOFF.
  double weakScale = 0.0;   ///< vtm cdep0 / cox (V): the gate drive deep in weak inversion.
  double weakInverse = 0.0; ///< -cox / (vtm cdep0).

  bool polyDepletion = false; ///< NGATE in the range that depletes the gate.
  double polyOnset = 0.0;     ///< Gate voltage above which the gate depletes (V).
  double polyScale = 0.0;     ///< q eps_si NGATE / cox^2 (V).
  double invPolyScale = 0.0;  ///< Its reciprocal.

  double dwg = 0.0;         ///< Narrowing per volt of gate drive (m/V).
  double dwb = 0.0;         ///< Narrowing with the body bias (m/V^0.5).
  double minusTwoDwg = 0.0; ///< -2 DWG.
  double minusTwoDwb = 0.0; ///< -2 DWB.
  double prwg = 0.0;        ///< Gate bias coefficient of the series resistance (1/V).
  double prwb = 0.0;        ///< Its body bias coefficient (1/V^0.5).
  double rds0 = 0.0;        ///< Series resistance at no bias (ohm).
  double rds0Prwg = 0.0;    ///< rds0 PRWG.
  double rds0Prwb = 0.0;    ///< rds0 PRWB.

  double halfK1ox = 0.0; ///< k1ox / 2.
  double xj = 0.0;       ///< Junction depth (m).
  double a0 = 0.0;       ///< Bulk charge coefficient of the length.
  double b0Width = 0.0;  ///< B0 / (Weff + B1).
  double agsA0 = 0.0;    ///< AGS A0.
  double keta = 0.0;     ///< Body bias coefficient of the bulk charge (1/V).

  double ua = 0.0;     ///< First-order field coefficient of the mobility.
  double ub = 0.0;     ///< Second-order field coefficient.
  double uc = 0.0;     ///< Body bias coefficient.
  double u0temp = 0.0; ///< Low-field mobility (m^2/V/s).

  double vsatCox = 0.0;       ///< Saturation velocity times cox (F/m/s).
  double esatLScale = 0.0;    ///< 2 vsat Leff / u0temp (V): Esat L per unit of the mobility's
                              ///< denominator.
  double invEsatLScale = 0.0; ///< Its reciprocal.
  double a1 = 0.0;            ///< First non-saturation coefficient (1/V).
  double a2 = 0.0;            ///< Second non-saturation coefficient.
  double invA2 = 0.0;         ///< 1 / A2.
  double delta = 0.0;         ///< Width of the join of the effective drain voltage (V).
  double twoDelta = 0.0;      ///< 2 DELTA.
  double fourDelta = 0.0;     ///< 4 DELTA.

  double pclmLitl = 0.0;       ///< PCLM times the characteristic length of the drain's field,
                               ///< sqrt(3 XJ TOX) (m).
  double thetaRout = 0.0;      ///< The drain's effect on the output resistance at this length.
  double invThetaRout = 0.0;   ///< Its reciprocal.
  double pdiblcb = 0.0;        ///< Its body bias coefficient (1/V).
  double pvag = 0.0;           ///< Gate bias coefficient of the Early voltage.
  double pscbe2 = 0.0;         ///< Coefficient of the substrate current body effect (m/V).
  double scbeLength = 0.0;     ///< PSCBE1 sqrt(3 XJ TOX) (V).
  double scbeOnset = 0.0;      ///< Drain voltage past saturation below which the effect is
                               ///< absent (V).
  double invScbeFloor = 0.0;   ///< One over the Early voltage it has there (1/V).
  double pscbe2OverLeff = 0.0; ///< PSCBE2 / Leff (1/V).
  double pastOnset = 0.0;      ///< Smallest drain voltage past saturation at which the substrate
                               ///< current or its body effect leaves its floor (V). Positive
                               ///< infinity on a card with neither.

  bool substrate = false;   ///< There is a substrate current.
  double impactRatio = 0.0; ///< (ALPHA0 + ALPHA1 Leff) / Leff (1/V).
  double beta0 = 0.0;       ///< Impact ionization exponent (V).
  double impactOnset = 0.0; ///< Drain voltage past saturation below which the exponential is
                            ///< held at its floor (V).

  double nvtm = 0.0;     ///< NJ vtm (V).
  double isSource = 0.0; ///< Bulk-source saturation current (A).
  double isDrain = 0.0;  ///< Bulk-drain saturation current (A).
  double vjsm = 0.0;     ///< Bulk-source voltage at which the junction carries IJTH (V).
                         ///< Positive infinity without IJTH or without a saturation current.
  double vjdm = 0.0;     ///< Bulk-drain voltage at which the junction carries IJTH (V). Positive
                         ///< infinity the same way.
  double isEvjsm = 0.0;  ///< Bulk-source saturation current times exp(vjsm / nvtm) (A).
  double isEvjdm = 0.0;  ///< Bulk-drain saturation current times exp(vjdm / nvtm) (A).

  MosfetBsim3ChargeDevice cv; ///< What the device stores.

  MosfetBsim3Body atZeroBody; ///< The body state with bulk and source at one voltage.
};

/**
 * @brief BSIM3v3.3 MOSFET: static currents and stored charge.
 *
 * Usage:
 * @code
 * MosfetBsim3Model card;
 * card.tox = 4.1e-9;
 * card.vth0.value = 0.37;
 * card.k1.value = 0.59;
 * card.k2.value = 0.0032;
 * card.u0.value = 262.0;
 * card.rdsw.value = 150.0;
 *
 * MosfetBsim3Device device;
 * if (!MosfetBsim3::prepare(card, {.w = 1e-6, .l = 0.18e-6}, device)) {
 *   // the card or the geometry is refused
 * }
 *
 * // At a Newton iterate: terminal voltages, drain, gate, source, bulk.
 * const auto AT = MosfetBsim3::evaluate(vd, vg, vs, vb, device);
 * MosfetBsim3::stamp(mna, drainNet, gateNet, sourceNet, bulkNet, vd, vg, vs, vb, AT);
 *
 * // The charge on the gate, bulk and drain terminals at those voltages.
 * const auto STORED = MosfetBsim3::stored(vd, vg, vs, vb, device);
 * @endcode
 */
struct MosfetBsim3 {
  using Channel = MosfetChannelPoint;
  using Operating = MosfetOperatingPoint;

  /* ----------------------------- Preparation ----------------------------- */

  /**
   * @brief Compute a transistor's bias-independent quantities.
   *
   * Applies the size offsets, scales every binnable parameter to the
   * channel's size, moves the parameters from TNOM to the device temperature
   * and derives what the card leaves out.
   *
   * @param model The `.model` card.
   * @param instance Geometry and temperature of one transistor.
   * @param device Receives the prepared device.
   * @return False when the card or the geometry cannot be a device. Refused
   *         as the model itself refuses them: TOX or TOXM not positive; a
   *         channel length or width not positive after the offsets; NLX below
   *         -Leff; NCH, NSUB, XJ, PCLM, the mobility or the saturation
   *         velocity at temperature not positive; NGATE negative or above
   *         1e25; DVT1, DVT1W, DSUB, DROUT, DELTA or IJTH negative; W0 or B1
   *         equal to -Weff. Refused besides: MOBMOD outside 1 to 3, M, NJ or
   *         MULU0 not positive, PSCBE1 negative with PSCBE2 positive, a
   *         channel doping at or below the intrinsic concentration, which
   *         leaves no surface potential, and a device temperature or TNOM
   *         that is not a finite number of kelvins above zero. Of the charge:
   *         CLC negative and a length or width of the charge not positive
   *         after its offsets, as the model refuses them, and a CAPMOD other
   *         than 3. An IJTH that is not a number is refused with the negative
   *         ones. Refused where it is not a finite number, a card value that
   *         a selection or a clamp would turn into a finite setting: XPART,
   *         CLC, CLE, VBM, the junction capacitances and potentials with
   *         their temperature coefficients (CJ, CJSW, CJSWG, TCJ, TCJSW,
   *         TCJSWG, PB, PBSW, PBSWG, TPB, TPBSW, TPBSWG), and JS and JSW
   *         where a junction has an area or a perimeter. Refused last, a
   *         device that keeps a quantity that is not a finite number: a
   *         temperature at which the laws leave the range of a double (TNOM
   *         and the device at 15 K), or a value of the card that does so
   *         times a width, a length or an area. Three kept quantities are
   *         voltages at which something sets in, and are positive infinity
   *         where it never does (`vjsm`, `vjdm`, `pastOnset`): those are
   *         tested for being a number. A card value the device does not take
   *         is not examined. `device` is then not written.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static bool prepare(const MosfetBsim3Model& model,
                                    const MosfetBsim3Instance& instance,
                                    MosfetBsim3Device& device) noexcept {
    const double TYPE = model.pChannel ? -1.0 : 1.0;
    const double TOXM = model.toxm.value_or(model.tox);
    if (!(model.tox > 0.0) || !(TOXM > 0.0) || !(instance.m > 0.0) || !(instance.mulu0 > 0.0) ||
        !(model.nj > 0.0) || !(model.ijth >= 0.0) || model.mobMod < 1 || model.mobMod > 3) {
      return false;
    }
    if (!MosfetSpicePhysics::isTemperature(instance.temp) ||
        !MosfetSpicePhysics::isTemperature(model.tnom)) {
      return false;
    }
    const double COX = EPS_OXIDE / model.tox;

    // The channel's length and width: the drawn ones less an offset on each
    // side that may itself depend on the drawn size.
    const double LENGTH_L = std::pow(instance.l, model.lln);
    const double LENGTH_W = std::pow(instance.w, model.lwn);
    const double DL = model.lint + (model.ll / LENGTH_L + model.lw / LENGTH_W +
                                    model.lwl / (LENGTH_L * LENGTH_W));
    const double WIDTH_L = std::pow(instance.l, model.wln);
    const double WIDTH_W = std::pow(instance.w, model.wwn);
    const double DW =
        model.wint + (model.wl / WIDTH_L + model.ww / WIDTH_W + model.wwl / (WIDTH_L * WIDTH_W));
    const double LEFF = instance.l + model.xl - 2.0 * DL;
    const double WEFF = instance.w + model.xw - 2.0 * DW;
    if (!(LEFF > 0.0) || !(WEFF > 0.0)) {
      return false;
    }

    // The same for the charge, with offsets of its own.
    const double DLC =
        model.dlc.value_or(model.lint) +
        (model.llc.value_or(model.ll) / LENGTH_L + model.lwc.value_or(model.lw) / LENGTH_W +
         model.lwlc.value_or(model.lwl) / (LENGTH_L * LENGTH_W));
    const double DWC =
        model.dwc.value_or(model.wint) +
        (model.wlc.value_or(model.wl) / WIDTH_L + model.wwc.value_or(model.ww) / WIDTH_W +
         model.wwlc.value_or(model.wwl) / (WIDTH_L * WIDTH_W));
    const double LEFF_CV = instance.l + model.xl - 2.0 * DLC;
    const double WEFF_CV = instance.w + model.xw - 2.0 * DWC;
    if (!(LEFF_CV > 0.0) || !(WEFF_CV > 0.0) || model.capMod != 3) {
      return false;
    }

    // Every binnable parameter at this size.
    const bool MICRONS = model.binUnit == 1;
    const double INV_L = (MICRONS ? 1.0e-6 : 1.0) / LEFF;
    const double INV_W = (MICRONS ? 1.0e-6 : 1.0) / WEFF;
    const double INV_LW = (MICRONS ? 1.0e-12 : 1.0) / (LEFF * WEFF);
    const auto AT_SIZE = [INV_L, INV_W, INV_LW](double value, double l, double w, double p) {
      return value + l * INV_L + w * INV_W + p * INV_LW;
    };
    const auto SIZED = [&AT_SIZE](const MosfetBsim3Binned& b) {
      return AT_SIZE(b.value, b.l, b.w, b.p);
    };
    const auto SIZED_OR = [&AT_SIZE](const MosfetBsim3BinnedOptional& b, double otherwise) {
      return AT_SIZE(b.value.value_or(otherwise), b.l, b.w, b.p);
    };

    const double CDSC = SIZED(model.cdsc);
    const double CDSCB = SIZED(model.cdscb);
    const double CDSCD = SIZED(model.cdscd);
    const double CIT = SIZED(model.cit);
    const double NFACTOR = SIZED(model.nfactor);
    const double XJ = SIZED(model.xj);
    const double VSAT = SIZED(model.vsat);
    const double AT = SIZED(model.at);
    const double A0 = SIZED(model.a0);
    const double AGS = SIZED(model.ags);
    const double A1 = SIZED(model.a1);
    const double A2 = SIZED(model.a2);
    const double KETA = SIZED(model.keta);
    const double NSUB = SIZED(model.nsub);
    double npeak =
        AT_SIZE(perCubicCentimetre(model.nch.value.value_or(1.7e17), 1.0e20),
                perCubicCentimetre(model.nch.l, 1.0e20), perCubicCentimetre(model.nch.w, 1.0e20),
                perCubicCentimetre(model.nch.p, 1.0e20));
    const double NGATE = AT_SIZE(perCubicCentimetre(model.ngate.value, 1.000001e24),
                                 perCubicCentimetre(model.ngate.l, 1.0e23),
                                 perCubicCentimetre(model.ngate.w, 1.0e23),
                                 perCubicCentimetre(model.ngate.p, 1.0e23));
    double gamma1 = SIZED_OR(model.gamma1, 0.0);
    double gamma2 = SIZED_OR(model.gamma2, 0.0);
    double vbx = SIZED_OR(model.vbx, 0.0);
    double vbm = SIZED(model.vbm);
    const double XT = SIZED(model.xt);
    double vfb = SIZED_OR(model.vfb, 0.0);
    double k1 = SIZED_OR(model.k1, 0.0);
    const double KT1 = SIZED(model.kt1);
    const double KT1L = SIZED(model.kt1l);
    double k2 = SIZED_OR(model.k2, 0.0);
    const double KT2 = SIZED(model.kt2);
    const double K3 = SIZED(model.k3);
    const double K3B = SIZED(model.k3b);
    const double W0 = SIZED(model.w0);
    const double NLX = SIZED(model.nlx);
    const double DVT0 = SIZED(model.dvt0);
    const double DVT1 = SIZED(model.dvt1);
    const double DVT2 = SIZED(model.dvt2);
    const double DVT0W = SIZED(model.dvt0w);
    const double DVT1W = SIZED(model.dvt1w);
    const double DVT2W = SIZED(model.dvt2w);
    const double DROUT = SIZED(model.drout);
    const double DSUB = SIZED_OR(model.dsub, model.drout.value);
    double vth0 = SIZED_OR(model.vth0, 0.0);
    double ua = SIZED(model.ua);
    const double UA1 = SIZED(model.ua1);
    double ub = SIZED(model.ub);
    const double UB1 = SIZED(model.ub1);
    double uc = SIZED_OR(model.uc, model.mobMod == 3 ? -0.0465 : -0.0465e-9);
    const double UC1 = SIZED_OR(model.uc1, model.mobMod == 3 ? -0.056 : -0.056e-9);
    double u0 = SIZED_OR(model.u0, model.pChannel ? 0.025 : 0.067);
    const double UTE = SIZED(model.ute);
    const double VOFF = SIZED(model.voff);
    const double DELTA = SIZED(model.delta);
    const double RDSW = SIZED(model.rdsw);
    const double PRWG = SIZED(model.prwg);
    const double PRWB = SIZED(model.prwb);
    const double PRT = SIZED(model.prt);
    const double ETA0 = SIZED(model.eta0);
    const double ETAB = SIZED(model.etab);
    const double PCLM = SIZED(model.pclm);
    const double PDIBL1 = SIZED(model.pdiblc1);
    const double PDIBL2 = SIZED(model.pdiblc2);
    const double PDIBLB = SIZED(model.pdiblcb);
    const double PSCBE1 = SIZED(model.pscbe1);
    const double PSCBE2 = SIZED(model.pscbe2);
    const double PVAG = SIZED(model.pvag);
    const double WR = SIZED(model.wr);
    const double DWG = SIZED(model.dwg);
    const double DWB = SIZED(model.dwb);
    const double B0 = SIZED(model.b0);
    const double B1 = SIZED(model.b1);
    const double ALPHA0 = SIZED(model.alpha0);
    const double ALPHA1 = SIZED(model.alpha1);
    const double BETA0 = SIZED(model.beta0);

    // From TNOM to the device temperature.
    const double TNOM = model.tnom;
    const double TEMP = instance.temp;
    const double T_RATIO = TEMP / TNOM;
    const double RISE = T_RATIO - 1.0;
    const double VTM0 = BOLTZMANN_OVER_CHARGE * TNOM;
    const double GAP_NOM = MosfetSpicePhysics::gap(TNOM);
    const double INTRINSIC = 1.45e10 * (TNOM / 300.15) * std::sqrt(TNOM / 300.15) *
                             std::exp(21.5565981 - GAP_NOM / (2.0 * VTM0)); // 1/cm^3
    const double VTM = BOLTZMANN_OVER_CHARGE * TEMP;
    const double GAP = MosfetSpicePhysics::gap(TEMP);
    double js = model.js;
    double jsw = model.jsw;
    if (TEMP != TNOM) {
      const double EXPONENT = GAP_NOM / VTM0 - GAP / VTM + model.xti * std::log(TEMP / TNOM);
      const double FACTOR = std::exp(EXPONENT / model.nj);
      js = model.js * FACTOR;
      jsw = model.jsw * FACTOR;
    }
    if (js < 0.0) {
      js = 0.0;
    }
    if (jsw < 0.0) {
      jsw = 0.0;
    }
    ua = ua + UA1 * RISE;
    ub = ub + UB1 * RISE;
    uc = uc + UC1 * RISE;
    if (u0 > 1.0) {
      u0 = u0 / 1.0e4;
    }
    const double U0TEMP = u0 * std::pow(T_RATIO, UTE);
    const double VSATTEMP = VSAT - AT * RISE;
    const double RDS0 = (RDSW + PRT * RISE) / std::pow(WEFF * 1e6, WR);

    // What the model refuses.
    if (NLX < -LEFF || npeak <= 0.0 || NSUB <= 0.0 || NGATE < 0.0 || NGATE > 1.0e25 || XJ <= 0.0 ||
        DVT1 < 0.0 || DVT1W < 0.0 || W0 == -WEFF || DSUB < 0.0 || B1 == -WEFF || U0TEMP <= 0.0 ||
        DELTA < 0.0 || VSATTEMP <= 0.0 || PCLM <= 0.0 || DROUT < 0.0) {
      return false;
    }
    if (PSCBE2 > 0.0 && PSCBE1 < 0.0) {
      return false;
    }
    // A comparison takes a value that is not a number for one of its sides,
    // and a clamp takes an infinite one for its bound: a value that is
    // selected on or clamped below is refused first, while it still shows
    // what it is. VBM bounds the body bias of the threshold's fit.
    if (!std::isfinite(vbm)) {
      return false;
    }

    // The surface potential and the depletion region from the channel doping.
    if (!model.nch.value && model.gamma1.value) {
      const double CHARGE_ROOT = gamma1 * COX;
      npeak = 3.021E22 * CHARGE_ROOT * CHARGE_ROOT;
    }
    const double PHI = 2.0 * VTM0 * std::log(npeak / INTRINSIC);
    if (!(PHI > 0.0)) {
      return false;
    }
    const double SQRT_PHI = std::sqrt(PHI);
    const double PHIS3 = SQRT_PHI * PHI;
    const double XDEP0 = std::sqrt(2.0 * EPS_SILICON / (CHARGE * npeak * 1.0e6)) * SQRT_PHI;
    const double LITL = std::sqrt(3.0 * XJ * model.tox);
    const double VBI = VTM0 * std::log(1.0e20 * npeak / (INTRINSIC * INTRINSIC));
    const double CDEP0 = std::sqrt(CHARGE * EPS_SILICON * npeak * 1.0e6 / 2.0 / PHI);

    // The threshold's two body coefficients: the card's, or those of a
    // doping profile with one concentration to the depth XT and another
    // below, fitted between no body bias and VBM.
    if (model.k1.value || model.k2.value) {
      if (!model.k1.value) {
        k1 = 0.53;
      }
      if (!model.k2.value) {
        k2 = -0.0186;
      }
    } else {
      if (!model.vbx.value) {
        vbx = PHI - 7.7348e-4 * npeak * XT * XT;
      }
      if (vbx > 0.0) {
        vbx = -vbx;
      }
      if (vbm > 0.0) {
        vbm = -vbm;
      }
      if (!model.gamma1.value) {
        gamma1 = 5.753e-12 * std::sqrt(npeak) / COX;
      }
      if (!model.gamma2.value) {
        gamma2 = 5.753e-12 * std::sqrt(NSUB) / COX;
      }
      const double STEP = gamma1 - gamma2;
      const double AT_VBX = std::sqrt(PHI - vbx) - SQRT_PHI;
      const double AT_VBM = std::sqrt(PHI * (PHI - vbm)) - PHI;
      k2 = STEP * AT_VBX / (2.0 * AT_VBM + vbm);
      k1 = gamma2 - 2.0 * k2 * std::sqrt(PHI - vbm);
    }

    // The body bias below which the threshold's fit would turn back.
    double vbsc = -30.0;
    if (k2 < 0.0) {
      const double RATIO = 0.5 * k1 / k2;
      vbsc = 0.9 * (PHI - RATIO * RATIO);
      if (vbsc > -3.0) {
        vbsc = -3.0;
      } else if (vbsc < -30.0) {
        vbsc = -30.0;
      }
    }
    if (vbsc > vbm) {
      vbsc = vbm;
    }

    // The threshold and the flat-band voltage, one from the other.
    if (!model.vfb.value) {
      vfb = model.vth0.value ? TYPE * vth0 - PHI - k1 * SQRT_PHI : -1.0;
    }
    if (!model.vth0.value) {
      vth0 = TYPE * (vfb + PHI + k1 * SQRT_PHI);
    }
    const double K1OX = k1 * model.tox / TOXM;
    const double K2OX = k2 * model.tox / TOXM;

    // The drain's lowering of the threshold and of the output resistance
    // falls with the channel length over the depletion region's length.
    const double DRAIN_LENGTH = std::sqrt(EPS_SILICON / EPS_OXIDE * model.tox * XDEP0);
    const double FALL_SUB = std::exp(-0.5 * DSUB * LEFF / DRAIN_LENGTH);
    const double THETA0VB0 = (FALL_SUB + 2.0 * FALL_SUB * FALL_SUB);
    const double FALL_ROUT = std::exp(-0.5 * DROUT * LEFF / DRAIN_LENGTH);
    const double THETA_ROUT = PDIBL1 * (FALL_ROUT + 2.0 * FALL_ROUT * FALL_ROUT) + PDIBL2;

    // This transistor's own threshold shift and mobility multiplier.
    const double VTH0 = vth0 + instance.delvto;
    const double VFB = vfb + TYPE * instance.delvto;

    MosfetBsim3Device d;
    d.sign = TYPE;
    d.m = instance.m;
    d.mobMod = model.mobMod;
    d.leff = LEFF;
    d.weff = WEFF;
    d.cox = COX;
    d.invCox = 1.0 / COX;
    d.coxOverL = COX / LEFF;
    d.invTox = 1.0 / model.tox;
    d.factor1 = std::sqrt(EPS_SILICON / EPS_OXIDE * model.tox);
    d.vtm = VTM;
    d.twoVtm = 2.0 * VTM;

    d.vbsc = vbsc;
    d.phi = PHI;
    d.sqrtPhi = SQRT_PHI;
    d.phis3 = PHIS3;
    d.invPhis3 = 1.0 / PHIS3;
    d.xdepSlope = XDEP0 / SQRT_PHI;
    d.invXdepSlope = SQRT_PHI / XDEP0;

    d.vbiLessPhi = VBI - PHI;
    d.dvt0 = DVT0;
    d.dvt2 = DVT2;
    d.shortArg = -0.5 * DVT1 * LEFF;
    d.dvt0w = DVT0W;
    d.dvt2w = DVT2W;
    d.narrowArg = -0.5 * DVT1W * WEFF * LEFF;
    d.vthBase = TYPE * VTH0 - k1 * SQRT_PHI;
    d.k1ox = K1OX;
    d.k2ox = K2OX;
    d.k3 = K3;
    d.k3b = K3B;
    d.narrow = model.tox * PHI / (WEFF + W0);
    d.k3bNarrow = K3B * d.narrow;
    d.lateralShift = K1OX * (std::sqrt(1.0 + NLX / LEFF) - 1.0) * SQRT_PHI;
    d.kt1Size = KT1 + KT1L / LEFF;
    d.kt2 = KT2;
    d.tempRatio = RISE;
    d.kt2Temp = KT2 * d.tempRatio;
    d.eta0 = ETA0;
    d.etab = ETAB;
    d.theta0vb0 = THETA0VB0;

    d.nfactorEps = NFACTOR * EPS_SILICON;
    d.cdsc = CDSC;
    d.cdscb = CDSCB;
    d.cdscd = CDSCD;
    d.cit = CIT;
    d.voff = VOFF;
    d.twoVoff = 2.0 * VOFF;
    d.weakScale = VTM * CDEP0 / COX;
    d.weakInverse = -COX / (VTM * CDEP0);

    d.polyDepletion = (NGATE > 1.e18) && (NGATE < 1.e25);
    d.polyOnset = VFB + PHI;
    d.polyScale = 1.0e6 * CHARGE * EPS_SILICON * NGATE / (COX * COX);
    d.invPolyScale = d.polyDepletion ? 1.0 / d.polyScale : 0.0;

    d.dwg = DWG;
    d.dwb = DWB;
    d.minusTwoDwg = -2.0 * DWG;
    d.minusTwoDwb = -2.0 * DWB;
    d.prwg = PRWG;
    d.prwb = PRWB;
    d.rds0 = RDS0;
    d.rds0Prwg = RDS0 * PRWG;
    d.rds0Prwb = RDS0 * PRWB;

    d.halfK1ox = 0.5 * K1OX;
    d.xj = XJ;
    d.a0 = A0;
    d.b0Width = B0 / (WEFF + B1);
    d.agsA0 = AGS * A0;
    d.keta = KETA;

    d.ua = ua;
    d.ub = ub;
    d.uc = uc;
    d.u0temp = U0TEMP * instance.mulu0;

    d.vsatCox = VSATTEMP * COX;
    d.esatLScale = 2.0 * VSATTEMP * LEFF / d.u0temp;
    d.invEsatLScale = 1.0 / d.esatLScale;
    d.a1 = A1;
    d.a2 = A2;
    d.invA2 = 1.0 / A2;
    d.delta = DELTA;
    d.twoDelta = 2.0 * DELTA;
    d.fourDelta = 4.0 * DELTA;

    d.pclmLitl = PCLM * LITL;
    d.thetaRout = THETA_ROUT;
    d.invThetaRout = THETA_ROUT > 0.0 ? 1.0 / THETA_ROUT : 0.0;
    d.pdiblcb = PDIBLB;
    d.pvag = PVAG;
    d.pscbe2 = PSCBE2;
    d.pastOnset = std::numeric_limits<double>::infinity();
    if (PSCBE2 > 0.0) {
      d.scbeLength = PSCBE1 * LITL;
      d.scbeOnset = PSCBE1 * LITL / EXP_THRESHOLD;
      d.invScbeFloor = PSCBE2 / (MAX_EXP * LEFF);
      d.pscbe2OverLeff = PSCBE2 / LEFF;
      d.pastOnset = d.scbeOnset;
    }

    const double IMPACT = ALPHA0 + ALPHA1 * LEFF;
    d.substrate = !((IMPACT <= 0.0) || (BETA0 <= 0.0));
    d.impactRatio = IMPACT / LEFF;
    d.beta0 = BETA0;
    d.impactOnset = BETA0 / EXP_THRESHOLD;
    if (d.substrate) {
      d.pastOnset = std::min(d.pastOnset, d.impactOnset);
    }

    // The junctions: a saturation current from the diffusion's area and
    // perimeter, and the voltage at which each carries IJTH.
    d.nvtm = VTM * model.nj;
    const bool SOURCE_SIZED = !((instance.as <= 0.0) && (instance.ps <= 0.0));
    const bool DRAIN_SIZED = !((instance.ad <= 0.0) && (instance.pd <= 0.0));
    // A negative current density is taken as none. One that is not finite is
    // refused where a junction takes it: a junction without an area or a
    // perimeter carries the model's own current and takes neither.
    if ((SOURCE_SIZED || DRAIN_SIZED) && !(std::isfinite(model.js) && std::isfinite(model.jsw))) {
      return false;
    }
    d.isSource = SOURCE_SIZED ? instance.as * js + instance.ps * jsw : 1.0e-14;
    d.isDrain = DRAIN_SIZED ? instance.ad * js + instance.pd * jsw : 1.0e-14;
    d.vjsm = std::numeric_limits<double>::infinity();
    d.vjdm = std::numeric_limits<double>::infinity();
    if ((d.isSource > 0.0) && (model.ijth > 0.0)) {
      d.vjsm = d.nvtm * std::log(model.ijth / d.isSource + 1.0);
      d.isEvjsm = d.isSource * std::exp(d.vjsm / d.nvtm);
    }
    if ((d.isDrain > 0.0) && (model.ijth > 0.0)) {
      d.vjdm = d.nvtm * std::log(model.ijth / d.isDrain + 1.0);
      d.isEvjdm = d.isDrain * std::exp(d.vjdm / d.nvtm);
    }

    // What the device stores. The channel's charge has a flat-band voltage
    // of its own: the threshold at no bias with a long channel's body terms
    // taken out of it.
    // XPART selects how the channel's charge divides, and the power of CLC
    // is one at an exponent of zero whatever CLC is: neither shows a value
    // that is not finite in what is kept.
    const double CLC = SIZED(model.clc);
    const double CLE = SIZED(model.cle);
    if (CLC < 0.0 || !std::isfinite(CLC) || !std::isfinite(CLE) || !std::isfinite(model.xpart)) {
      return false;
    }
    MosfetBsim3ChargeDevice& c = d.cv;
    c.channel = !(model.xpart < 0.0);
    c.partition = model.xpart > 0.5 ? 2 : (model.xpart < 0.5 ? 0 : 1);
    c.coxWL = COX * WEFF_CV * LEFF_CV;
    c.tox = model.tox;
    const double LENGTH_AT_REST = d.factor1 * std::sqrt(XDEP0);
    double narrowFall = 0.0;
    double shortFall = 0.0;
    double unused = 0.0;
    rollOff(d.narrowArg, LENGTH_AT_REST, 0.0, narrowFall, unused);
    rollOff(d.shortArg, LENGTH_AT_REST, 0.0, shortFall, unused);
    c.vfbzb = d.vthBase - (DVT0W * narrowFall + DVT0 * shortFall) * d.vbiLessPhi + K3 * d.narrow +
              d.lateralShift + d.kt1Size * RISE - PHI;
    c.noff = SIZED(model.noff);
    c.voffcv = SIZED(model.voffcv);
    c.acde = SIZED(model.acde) * std::pow(npeak / 2.0e16, -0.25);
    c.ldeb = std::sqrt(EPS_SILICON * VTM0 / (CHARGE * npeak * 1.0e6)) / 3.0;
    const double MOIN = SIZED(model.moin);
    if (K1OX <= 0.0) {
      c.surfaceScale = 0.25 * MOIN * VTM;
      c.surfaceRoot = 0.5 * SQRT_PHI;
    } else {
      c.surfaceScale = MOIN * VTM * K1OX * K1OX;
      c.surfaceRoot = K1OX * SQRT_PHI;
    }
    c.abulkFactor = 1.0 + std::pow(CLC / LEFF_CV, CLE);

    // Overlaps: the card's per width, or the charge's length offset (or a
    // share of the junction depth) under the oxide; the fringe is added.
    const double MODEL_DLC = model.dlc.value_or(model.lint);
    const bool FROM_DLC = model.dlc.has_value() && (MODEL_DLC > 0.0);
    const double CGDO = model.cgdo.value_or(FROM_DLC ? MODEL_DLC * COX - model.cgdl.value
                                                     : 0.6 * model.xj.value * COX);
    const double CGSO = model.cgso.value_or(FROM_DLC ? MODEL_DLC * COX - model.cgsl.value
                                                     : 0.6 * model.xj.value * COX);
    const double CGBO = model.cgbo.value_or(2.0 * model.dwc.value_or(model.wint) * COX);
    const double FRINGE =
        SIZED_OR(model.cf, 2.0 * EPS_OXIDE / PI * std::log(1.0 + 0.4e-6 / model.tox));
    c.cgdo = (CGDO + FRINGE) * WEFF_CV;
    c.cgso = (CGSO + FRINGE) * WEFF_CV;
    c.cgbo = CGBO * LEFF_CV;
    c.cgsl = SIZED(model.cgsl) * WEFF_CV;
    c.cgdl = SIZED(model.cgdl) * WEFF_CV;
    c.ckappa = SIZED(model.ckappa);

    // Junction capacitances at temperature. Of a diffusion's perimeter the
    // channel's width lies along the gate; a perimeter shorter than the
    // width is all along the gate.
    // A capacitance that has fallen past nothing is none, and a potential is
    // held at 0.01 V from below: the values that go into either are refused
    // where they are not finite, before the fall or the hold can take them.
    const double CJSWG_CARD = model.cjswg.value_or(model.cjsw);
    const double PBSWG_CARD = model.pbswg.value_or(model.pbsw);
    if (!MosfetSpicePhysics::allFinite({model.cj, model.cjsw, CJSWG_CARD, model.tcj, model.tcjsw,
                                        model.tcjswg, model.pb, model.pbsw, PBSWG_CARD, model.tpb,
                                        model.tpbsw, model.tpbswg})) {
      return false;
    }
    const double WARMER = TEMP - TNOM;
    const auto AT_TEMP = [WARMER](double capacitance, double coefficient) {
      const double RISE_OF = coefficient * WARMER;
      return RISE_OF >= -1.0 ? capacitance * (1.0 + RISE_OF) : 0.0;
    };
    const double CJ = AT_TEMP(model.cj, model.tcj);
    const double CJSW = AT_TEMP(model.cjsw, model.tcjsw);
    const double CJSWG = AT_TEMP(CJSWG_CARD, model.tcjswg);
    const auto JUNCTION_CAPS = [CJ, CJSW, CJSWG, WEFF](double area, double perimeter) {
      MosfetBsim3JunctionCaps caps;
      caps.bottom = CJ * area;
      if (perimeter < WEFF) {
        caps.gateSidewall = CJSWG * perimeter;
      } else {
        caps.sidewall = CJSW * (perimeter - WEFF);
        caps.gateSidewall = CJSWG * WEFF;
      }
      return caps;
    };
    c.drain = JUNCTION_CAPS(instance.ad, instance.pd);
    c.source = JUNCTION_CAPS(instance.as, instance.ps);
    c.pb = std::max(model.pb - model.tpb * WARMER, 0.01);
    c.pbsw = std::max(model.pbsw - model.tpbsw * WARMER, 0.01);
    c.pbswg = std::max(PBSWG_CARD - model.tpbswg * WARMER, 0.01);
    c.mj = model.mj;
    c.mjsw = model.mjsw;
    c.mjswg = model.mjswg.value_or(model.mjsw);

    d.atZeroBody = body(0.0, d);
    // A device is given out only with every quantity it keeps a finite
    // number, but for the three voltages that are infinite where nothing
    // sets in. The temperature laws leave the range of a double far from
    // where they were fitted (at 15 K the square of the intrinsic
    // concentration is zero, and the built-in potential taken from it is not
    // finite), and a card's value times a width, a length or an area can do
    // the same.
    if (!everyQuantityFinite(d)) {
      return false;
    }
    device = d;
    return true;
  }

  /* ----------------------------- Evaluation ----------------------------- */

  /**
   * @brief What of a channel's evaluation depends on the body bias alone.
   *
   * A device whose bulk is tied to its source has one body state for the
   * whole of a solve; `prepare()` computes that one, and `channel()` by vbs
   * uses it when vbs is zero. A caller that evaluates one device at several
   * gate and drain voltages for the same body bias computes the state once
   * and passes it to `channel()`.
   *
   * @param vbs Bulk-source voltage (V) of an N-channel device.
   * @param d The prepared device; its own `atZeroBody` is not read.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static MosfetBsim3Body body(double vbs, const MosfetBsim3Device& d) noexcept {
    MosfetBsim3Body b;

    // Effective body bias: vbs above the bound VBSC, joined to the bound by a
    // hyperbola so that it and its slope are continuous.
    const double OVER_BOUND = vbs - d.vbsc - 0.001;
    const double JOIN = std::sqrt(OVER_BOUND * OVER_BOUND - 0.004 * d.vbsc);
    double vbseff = d.vbsc + 0.5 * (OVER_BOUND + JOIN);
    b.dvbseffDvbs = 0.5 * (1.0 + OVER_BOUND / JOIN);
    if (vbseff < vbs) {
      vbseff = vbs;
    }
    b.vbseff = vbseff;

    // The root of the surface potential less the body bias. Under forward
    // body bias it is continued by a rational form that stays positive.
    double rootPhis = 0.0;
    double invRootPhis = 0.0;
    double drootPhisDb = 0.0;
    if (vbseff > 0.0) {
      const double SUM = d.phi + 0.5 * vbseff;
      rootPhis = d.phis3 / SUM;
      invRootPhis = SUM * d.invPhis3;
      drootPhisDb = -0.5 * rootPhis * rootPhis * d.invPhis3;
    } else {
      rootPhis = std::sqrt(d.phi - vbseff);
      invRootPhis = 1.0 / rootPhis;
      drootPhisDb = -0.5 * invRootPhis;
    }

    // Depletion width under the gate.
    const double XDEP = d.xdepSlope * rootPhis;
    const double INV_XDEP = d.invXdepSlope * invRootPhis;
    const double DXDEP_DB = d.xdepSlope * drootPhisDb;
    const double ROOT_XDEP = std::sqrt(XDEP);
    const double DROOT_XDEP_DB = 0.5 * ROOT_XDEP * INV_XDEP * DXDEP_DB;

    // Short channel: the threshold falls by the junctions' potential times
    // exp(-L / 2 lt) + 2 exp(-L / lt), lt the length over which the drain
    // and source reach under the gate.
    double bodyFactor = 0.0;
    double dbodyFactor = 0.0;
    softBodyFactor(d.dvt2, vbseff, bodyFactor, dbodyFactor);
    const double LT1 = d.factor1 * ROOT_XDEP * bodyFactor;
    const double DLT1_DB = d.factor1 * (DROOT_XDEP_DB * bodyFactor + ROOT_XDEP * dbodyFactor);
    rollOff(d.shortArg, LT1, DLT1_DB, b.theta0, b.dtheta0Db);
    const double SHORT_SHIFT = d.dvt0 * b.theta0 * d.vbiLessPhi;
    const double DSHORT_SHIFT_DB = d.dvt0 * b.dtheta0Db * d.vbiLessPhi;

    // The same in a channel that is narrow as well, with its own length.
    double narrowShift = 0.0;
    double dnarrowShiftDb = 0.0;
    if (d.dvt0w != 0.0) {
      softBodyFactor(d.dvt2w, vbseff, bodyFactor, dbodyFactor);
      const double LTW = d.factor1 * ROOT_XDEP * bodyFactor;
      const double DLTW_DB = d.factor1 * (DROOT_XDEP_DB * bodyFactor + ROOT_XDEP * dbodyFactor);
      double thetaW = 0.0;
      double dthetaWDb = 0.0;
      rollOff(d.narrowArg, LTW, DLTW_DB, thetaW, dthetaWDb);
      narrowShift = d.dvt0w * thetaW * d.vbiLessPhi;
      dnarrowShiftDb = d.dvt0w * dthetaWDb * d.vbiLessPhi;
    }

    // The lateral doping's rise and the temperature's shift.
    const double LATERAL_AND_TEMPERATURE =
        d.lateralShift + (d.kt1Size + d.kt2 * vbseff) * d.tempRatio;

    // The drain's lowering of the barrier, per volt of drain voltage. Its
    // coefficient is kept positive by a rational form below 1e-4.
    double dibl = d.eta0 + d.etab * vbseff;
    double ddiblScale = 1.0;
    if (dibl < 1.0e-4) {
      const double INV = 1.0 / (3.0 - 2.0e4 * dibl);
      dibl = (2.0e-4 - dibl) * INV;
      ddiblScale = INV * INV;
    }
    b.dibl = dibl * d.theta0vb0;
    b.ddiblDb = d.etab * d.theta0vb0 * ddiblScale;

    // Threshold with no drain voltage.
    b.vth = d.vthBase + d.k1ox * rootPhis - d.k2ox * vbseff - SHORT_SHIFT - narrowShift +
            (d.k3 + d.k3b * vbseff) * d.narrow + LATERAL_AND_TEMPERATURE;
    b.dvthDb =
        d.k1ox * drootPhisDb - d.k2ox - DSHORT_SHIFT_DB - dnarrowShiftDb + d.k3bNarrow + d.kt2Temp;

    // The body's part of the subthreshold swing factor.
    b.depletionCap = d.nfactorEps * INV_XDEP;
    b.ddepletionCapDb = -b.depletionCap * INV_XDEP * DXDEP_DB;
    b.couplingCap = d.cdsc + d.cdscb * vbseff;
    b.cdscbTheta = d.cdscb * b.theta0;
    b.dnDd = d.cdscd * b.theta0 * d.invCox;

    // Its part of the channel's narrowing and of the series resistance.
    const double ROOT_RISE = rootPhis - d.sqrtPhi;
    b.dwbRise = d.dwb * ROOT_RISE;
    b.dweffDb = d.minusTwoDwb * drootPhisDb;
    b.prwbRise = d.prwb * ROOT_RISE;
    b.drdsDb = d.rds0Prwb * drootPhisDb;

    // Bulk charge factor at no gate drive: how much faster than the gate's
    // charge the depletion charge grows along the channel.
    const double BODY_SLOPE = d.halfK1ox * invRootPhis;
    const double DBODY_SLOPE_DB = -BODY_SLOPE * invRootPhis * drootPhisDb;
    const double JUNCTION_REACH = std::sqrt(d.xj * XDEP);
    const double INV_LENGTH_PLUS = 1.0 / (d.leff + 2.0 * JUNCTION_REACH);
    const double LENGTH_SHARE = d.leff * INV_LENGTH_PLUS;
    const double A0_SHARE = d.a0 * LENGTH_SHARE;
    const double SIZE_TERM = A0_SHARE + d.b0Width;
    const double DSIZE_TERM_DB = -JUNCTION_REACH * INV_LENGTH_PLUS * INV_XDEP * DXDEP_DB;
    const double GATE_TERM = d.agsA0 * (LENGTH_SHARE * LENGTH_SHARE * LENGTH_SHARE);
    b.abulk0 = 1.0 + BODY_SLOPE * SIZE_TERM;
    b.dabulk0Db = BODY_SLOPE * A0_SHARE * DSIZE_TERM_DB + SIZE_TERM * DBODY_SLOPE_DB;
    b.dabulkDg = -BODY_SLOPE * GATE_TERM;
    b.dabulkDgDb = -GATE_TERM * (DBODY_SLOPE_DB + 3.0 * BODY_SLOPE * DSIZE_TERM_DB);
    if (d.keta != 0.0) {
      const double KETA_TERM = d.keta * vbseff;
      if (KETA_TERM >= -0.9) {
        b.ketaFactor = 1.0 / (1.0 + KETA_TERM);
        b.dketaFactorDb = -d.keta * b.ketaFactor * b.ketaFactor;
      } else {
        const double INV = 1.0 / (0.8 + KETA_TERM);
        b.ketaFactor = (17.0 + 20.0 * KETA_TERM) * INV;
        b.dketaFactorDb = -d.keta * INV * INV;
      }
    }

    // Its part of the mobility's fall.
    b.mobility = (d.mobMod == 3 ? 1.0 : d.ua) + d.uc * vbseff;

    // Its factor on the Early voltage of the drain's hold on the barrier.
    if (d.pdiblcb != 0.0) {
      const double BODY_TERM = d.pdiblcb * vbseff;
      if (BODY_TERM >= -0.9) {
        b.routFactor = 1.0 / (1.0 + BODY_TERM);
        b.droutFactorDb = d.pdiblcb * b.routFactor * b.routFactor;
      } else {
        const double INV = 1.0 / (0.8 + BODY_TERM);
        b.routFactor = (17.0 + 20.0 * BODY_TERM) * INV;
        b.droutFactorDb = d.pdiblcb * INV * INV;
      }
    }
    return b;
  }

  /**
   * @brief The channel current, the substrate current and their derivatives
   *        at one bias, for a single device of the M in parallel.
   *
   * @param vgs Gate-source voltage (V) of an N-channel device.
   * @param vds Drain-source voltage (V), not negative: for a channel biased
   *            the other way the caller exchanges the ends, as `evaluate()`
   *            does.
   * @param b The body state at the bulk-source voltage, from `body()`.
   * @param d The prepared device.
   *
   * Inside, a derivative named `...Dg` is with respect to the effective gate
   * drive, `...Dd` to the drain voltage and `...Db` to the effective body
   * bias; the last lines turn the three into derivatives with respect to
   * vgs, vds and vbs.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static Channel channel(double vgs, double vds, const MosfetBsim3Body& b,
                                       const MosfetBsim3Device& d) noexcept {
    Channel out;

    const Drive G = drive(vgs, vds, b, d);
    const double VTH = G.vth;
    const double DVTH_DB = G.dvthDb;
    const double DVTH_DD = G.dvthDd;
    const double n = G.n;
    const double dnDb = G.dnDb;
    const double dnDd = G.dnDd;
    const double vgsEff = G.vgsEff;
    const double dvgsEffDvgs = G.dvgsEffDvgs;
    out.von = VTH;

    // Effective gate drive: vgs - vth in strong inversion, the subthreshold
    // exponential in weak, and between them
    // 2 n vt ln(1 + exp(vgst / 2 n vt)) over a denominator that gives the
    // exponential its offset VOFF.
    const double VGST = vgsEff - VTH;
    const double N_VT = n * d.vtm;
    const double INV_N_VT = 1.0 / N_VT;
    const double VGST_OVER = 0.5 * VGST * INV_N_VT;
    const double EXP_ARG = 0.5 * (d.twoVoff - VGST) * INV_N_VT;
    double vgsteff = 0.0;
    double dvgsteffDvg = 0.0;
    double dvgsteffDvd = 0.0;
    double dvgsteffDvb = 0.0;
    if (VGST_OVER > EXP_THRESHOLD) {
      vgsteff = VGST;
      dvgsteffDvg = dvgsEffDvgs;
      dvgsteffDvd = -DVTH_DD;
      dvgsteffDvb = -DVTH_DB;
    } else if (EXP_ARG > EXP_THRESHOLD) {
      const double ARG = (VGST - d.voff) * INV_N_VT;
      const double E = std::exp(ARG);
      vgsteff = d.weakScale * E;
      dvgsteffDvg = vgsteff * INV_N_VT;
      dvgsteffDvd = -dvgsteffDvg * (DVTH_DD + ARG * d.vtm * dnDd);
      dvgsteffDvb = -dvgsteffDvg * (DVTH_DB + ARG * d.vtm * dnDb);
      dvgsteffDvg *= dvgsEffDvgs;
    } else {
      const double TWO_N_VT = N_VT + N_VT;
      const double INV_N = INV_N_VT * d.vtm;
      const double E = std::exp(VGST_OVER);
      const double NUM = TWO_N_VT * std::log(1.0 + E);
      const double DNUM_DG = E / (1.0 + E);
      const double VGST_OVER_N = VGST * INV_N;
      const double NUM_OVER_N = NUM * INV_N;
      const double DNUM_DB = -DNUM_DG * (DVTH_DB + VGST_OVER_N * dnDb) + NUM_OVER_N * dnDb;
      const double DNUM_DD = -DNUM_DG * (DVTH_DD + VGST_OVER_N * dnDd) + NUM_OVER_N * dnDd;
      const double DDEN_DG = d.weakInverse * std::exp(EXP_ARG);
      const double DEN = 1.0 - TWO_N_VT * DDEN_DG;
      const double DEN_LESS_OVER_N = (DEN - 1.0) * INV_N;
      const double DDEN_DD =
          -DDEN_DG * (DVTH_DD - d.twoVtm * EXP_ARG * dnDd) + DEN_LESS_OVER_N * dnDd;
      const double DDEN_DB =
          -DDEN_DG * (DVTH_DB - d.twoVtm * EXP_ARG * dnDb) + DEN_LESS_OVER_N * dnDb;
      const double INV_DEN = 1.0 / DEN;
      const double INV_DEN_2 = INV_DEN * INV_DEN;
      vgsteff = NUM * INV_DEN;
      dvgsteffDvg = (DEN * DNUM_DG - NUM * DDEN_DG) * INV_DEN_2 * dvgsEffDvgs;
      dvgsteffDvd = (DEN * DNUM_DD - NUM * DDEN_DD) * INV_DEN_2;
      dvgsteffDvb = (DEN * DNUM_DB - NUM * DDEN_DB) * INV_DEN_2;
    }

    // The channel's width, narrowed by the gate drive and the body bias and
    // kept above 20 nm by a rational form.
    double weff = d.weff - 2.0 * (d.dwg * vgsteff + b.dwbRise);
    double dweffDg = d.minusTwoDwg;
    double dweffDb = b.dweffDb;
    if (weff < 2.0e-8) {
      double inv = 1.0 / (6.0e-8 - 2.0 * weff);
      weff = 2.0e-8 * (4.0e-8 - weff) * inv;
      inv *= inv * 4.0e-16;
      dweffDg *= inv;
      dweffDb *= inv;
    }
    const double INV_WEFF = 1.0 / weff;
    const double WIDTH_DG = dweffDg * INV_WEFF;
    const double WIDTH_DB = dweffDb * INV_WEFF;

    // Source and drain resistance, moving with the same two; `sizeDg` and
    // `sizeDb` are the relative change of the resistance times the width.
    double rds = 0.0;
    double drdsDg = 0.0;
    double drdsDb = 0.0;
    double sizeDg = WIDTH_DG;
    double sizeDb = WIDTH_DB;
    if (d.rds0 != 0.0) {
      const double RDS_TERM = d.prwg * vgsteff + b.prwbRise;
      if (RDS_TERM >= -0.9) {
        rds = d.rds0 * (1.0 + RDS_TERM);
        drdsDg = d.rds0Prwg;
        drdsDb = b.drdsDb;
      } else {
        double inv = 1.0 / (17.0 + 20.0 * RDS_TERM);
        rds = d.rds0 * (0.8 + RDS_TERM) * inv;
        inv *= inv;
        drdsDg = d.rds0Prwg * inv;
        drdsDb = b.drdsDb * inv;
      }
      if (rds > 0.0) {
        const double INV_RDS = 1.0 / rds;
        sizeDg += drdsDg * INV_RDS;
        sizeDb += drdsDb * INV_RDS;
      }
    }

    // Bulk charge factor: the body's, falling with the gate drive (AGS),
    // kept above 0.1 by a rational form, times the body bias factor (KETA).
    double dabulkDg = b.dabulkDg;
    double abulk = b.abulk0 + dabulkDg * vgsteff;
    double dabulkDb = b.dabulk0Db + b.dabulkDgDb * vgsteff;
    if (abulk < 0.1) {
      const double INV = 1.0 / (3.0 - 20.0 * abulk);
      abulk = (0.2 - abulk) * INV;
      const double INV_2 = INV * INV;
      dabulkDb *= INV_2;
      dabulkDg *= INV_2;
    }
    dabulkDg *= b.ketaFactor;
    dabulkDb = dabulkDb * b.ketaFactor + abulk * b.dketaFactorDb;
    abulk *= b.ketaFactor;

    // Mobility: the low-field value over one plus a polynomial in the
    // vertical field.
    double fieldTerm = 0.0;
    double ddenomDg = 0.0;
    double ddenomDd = 0.0;
    double ddenomDb = 0.0;
    if (d.mobMod == 1) {
      const double FIELD = (vgsteff + VTH + VTH) * d.invTox;
      fieldTerm = FIELD * (b.mobility + d.ub * FIELD);
      ddenomDg = (b.mobility + 2.0 * d.ub * FIELD) * d.invTox;
      ddenomDd = ddenomDg * 2.0 * DVTH_DD;
      ddenomDb = ddenomDg * 2.0 * DVTH_DB + d.uc * FIELD;
    } else if (d.mobMod == 2) {
      const double FIELD = vgsteff * d.invTox;
      fieldTerm = FIELD * (b.mobility + d.ub * FIELD);
      ddenomDg = (b.mobility + 2.0 * d.ub * FIELD) * d.invTox;
      ddenomDd = 0.0;
      ddenomDb = FIELD * d.uc;
    } else {
      const double FIELD = (vgsteff + VTH + VTH) * d.invTox;
      const double POLYNOMIAL = FIELD * (d.ua + d.ub * FIELD);
      fieldTerm = POLYNOMIAL * b.mobility;
      ddenomDg = (d.ua + 2.0 * d.ub * FIELD) * b.mobility * d.invTox;
      ddenomDd = ddenomDg * 2.0 * DVTH_DD;
      ddenomDb = ddenomDg * 2.0 * DVTH_DB + d.uc * POLYNOMIAL;
    }
    double denom = 0.0;
    if (fieldTerm >= -0.8) {
      denom = 1.0 + fieldTerm;
    } else {
      double inv = 1.0 / (7.0 + 10.0 * fieldTerm);
      denom = (0.6 + fieldTerm) * inv;
      inv *= inv;
      ddenomDg *= inv;
      ddenomDd *= inv;
      ddenomDb *= inv;
    }
    const double INV_DENOM = 1.0 / denom;
    const double UEFF = d.u0temp * INV_DENOM;
    const double DUEFF = -UEFF * INV_DENOM;
    const double DUEFF_DG = DUEFF * ddenomDg;
    const double DUEFF_DD = DUEFF * ddenomDd;
    const double DUEFF_DB = DUEFF * ddenomDb;

    // Saturation voltage: where the carriers at the drain end reach their
    // limiting velocity. Esat = 2 vsat / ueff is the field at which they do,
    // so Esat L is in proportion to the mobility's denominator.
    const double WVCOX_RDS = weff * d.vsatCox * rds;
    const double ESAT_L = d.esatLScale * denom;
    const double INV_ESAT_L = d.invEsatLScale * INV_DENOM;
    const double DESAT_L_DG = d.esatLScale * ddenomDg;
    const double DESAT_L_DD = d.esatLScale * ddenomDd;
    const double DESAT_L_DB = d.esatLScale * ddenomDb;

    // A1 and A2 let the carriers stay below the limit: lambda is one when
    // they reach it, and falls with the gate drive otherwise.
    double lambda = d.a2;
    double invLambda = d.invA2;
    double dlambdaDg = 0.0;
    if (d.a1 != 0.0) {
      if (d.a1 > 0.0) {
        const double REST = 1.0 - d.a2;
        const double TERM = REST - d.a1 * vgsteff - 0.0001;
        const double TERM_JOIN = std::sqrt(TERM * TERM + 0.0004 * REST);
        lambda = d.a2 + REST - 0.5 * (TERM + TERM_JOIN);
        dlambdaDg = 0.5 * d.a1 * (1.0 + TERM / TERM_JOIN);
      } else {
        const double TERM = d.a2 + d.a1 * vgsteff - 0.0001;
        const double TERM_JOIN = std::sqrt(TERM * TERM + 0.0004 * d.a2);
        lambda = 0.5 * (TERM + TERM_JOIN);
        dlambdaDg = 0.5 * d.a1 * (1.0 + TERM / TERM_JOIN);
      }
      invLambda = 1.0 / lambda;
    }
    const double LAMBDA_REST = invLambda - 1.0;          // 1 / lambda - 1
    const double LAMBDA_TWICE = invLambda + LAMBDA_REST; // 2 / lambda - 1

    const double VGST2VTM = vgsteff + d.twoVtm;
    const double INV_VGST2VTM = 1.0 / VGST2VTM;
    double vdsat = 0.0;
    double dvdsatDg = 0.0;
    double dvdsatDd = 0.0;
    double dvdsatDb = 0.0;
    double lambdaDg = 0.0; // d lambda / d vg over lambda squared
    if ((rds == 0.0) && (lambda == 1.0)) {
      // No series resistance and carriers at the limit: the harmonic mean of
      // Esat L and the pinch-off voltage.
      const double INV = 1.0 / (abulk * ESAT_L + VGST2VTM);
      const double INV_2 = INV * INV;
      const double SHARE = VGST2VTM * INV;
      const double PRODUCT = ESAT_L * VGST2VTM;
      vdsat = PRODUCT * INV;
      const double DINV_DG = -(abulk * DESAT_L_DG + ESAT_L * dabulkDg + 1.0) * INV_2;
      const double DINV_DD = -(abulk * DESAT_L_DD) * INV_2;
      const double DINV_DB = -(abulk * DESAT_L_DB + dabulkDb * ESAT_L) * INV_2;
      dvdsatDg = PRODUCT * DINV_DG + SHARE * DESAT_L_DG + ESAT_L * INV;
      dvdsatDd = PRODUCT * DINV_DD + SHARE * DESAT_L_DD;
      dvdsatDb = PRODUCT * DINV_DB + SHARE * DESAT_L_DB;
    } else {
      // Otherwise the smaller root of a quadratic a v^2 - 2 b v + 2 c.
      lambdaDg = dlambdaDg * invLambda * invLambda;
      const double ABULK_RDS = abulk * WVCOX_RDS;
      const double ABULK_2_RDS = abulk * ABULK_RDS;
      const double DRIVE_ABULK_RDS = VGST2VTM * ABULK_RDS;
      const double DRIVE_RDS = VGST2VTM * WVCOX_RDS;
      const double QA = 2.0 * abulk * (ABULK_RDS + LAMBDA_REST);
      const double DQA_DG = 2.0 * (ABULK_2_RDS * sizeDg - abulk * lambdaDg +
                                   (2.0 * ABULK_RDS + LAMBDA_REST) * dabulkDg);
      const double DQA_DB =
          2.0 * (2.0 * ABULK_RDS * dabulkDb + ABULK_2_RDS * sizeDb + LAMBDA_REST * dabulkDb);
      const double QB = VGST2VTM * LAMBDA_TWICE + abulk * ESAT_L + 3.0 * DRIVE_ABULK_RDS;
      const double DQB_DG = LAMBDA_TWICE - 2.0 * VGST2VTM * lambdaDg + abulk * DESAT_L_DG +
                            ESAT_L * dabulkDg +
                            3.0 * (ABULK_RDS + DRIVE_ABULK_RDS * sizeDg + DRIVE_RDS * dabulkDg);
      const double DQB_DB = abulk * DESAT_L_DB + ESAT_L * dabulkDb +
                            3.0 * (DRIVE_RDS * dabulkDb + DRIVE_ABULK_RDS * sizeDb);
      const double DQB_DD = abulk * DESAT_L_DD;
      const double QC = VGST2VTM * (ESAT_L + 2.0 * DRIVE_RDS);
      const double DQC_DG =
          ESAT_L + VGST2VTM * DESAT_L_DG + DRIVE_RDS * (4.0 + 2.0 * VGST2VTM * sizeDg);
      const double DQC_DB = VGST2VTM * (DESAT_L_DB + 2.0 * DRIVE_RDS * sizeDb);
      const double DQC_DD = VGST2VTM * DESAT_L_DD;
      const double ROOT = std::sqrt(QB * QB - 2.0 * QA * QC);
      const double INV_ROOT = 1.0 / ROOT;
      const double INV_QA = 1.0 / QA;
      vdsat = (QB - ROOT) * INV_QA;
      dvdsatDg =
          (DQB_DG - (QB * DQB_DG - DQA_DG * QC - QA * DQC_DG) * INV_ROOT - vdsat * DQA_DG) * INV_QA;
      dvdsatDb =
          (DQB_DB - (QB * DQB_DB - DQA_DB * QC - QA * DQC_DB) * INV_ROOT - vdsat * DQA_DB) * INV_QA;
      dvdsatDd = (DQB_DD - (QB * DQB_DD - QA * DQC_DD) * INV_ROOT) * INV_QA;
    }
    out.vdsat = vdsat;

    // Effective drain voltage: vds in the linear region and vdsat in
    // saturation, joined by a hyperbola DELTA wide.
    const double GAP = vdsat - vds - d.delta;
    const double DGAP_DD = dvdsatDd - 1.0;
    const double GAP_JOIN = std::sqrt(GAP * GAP + d.fourDelta * vdsat);
    const double INV_GAP_JOIN = 1.0 / GAP_JOIN;
    const double GAP_SHARE = GAP * INV_GAP_JOIN;
    const double DELTA_SHARE = d.twoDelta * INV_GAP_JOIN;
    const double DGAP_JOIN_DG = GAP_SHARE * dvdsatDg + DELTA_SHARE * dvdsatDg;
    const double DGAP_JOIN_DD = GAP_SHARE * DGAP_DD + DELTA_SHARE * dvdsatDd;
    const double DGAP_JOIN_DB = GAP_SHARE * dvdsatDb + DELTA_SHARE * dvdsatDb;
    double vdseff = vdsat - 0.5 * (GAP + GAP_JOIN);
    double dvdseffDg = dvdsatDg - 0.5 * (dvdsatDg + DGAP_JOIN_DG);
    const double DVDSEFF_DD = dvdsatDd - 0.5 * (DGAP_DD + DGAP_JOIN_DD);
    double dvdseffDb = dvdsatDb - 0.5 * (dvdsatDb + DGAP_JOIN_DB);
    if (vds == 0.0) {
      vdseff = 0.0;
      dvdseffDg = 0.0;
      dvdseffDb = 0.0;
    }

    // Early voltage at the saturation point.
    const double ABULK_VDSAT_SHARE = abulk * vdsat * INV_VGST2VTM;
    const double PINCH = 1.0 - 0.5 * ABULK_VDSAT_SHARE;
    const double RDS_DRIVE = WVCOX_RDS * vgsteff;
    const double RDS_SHARE = RDS_DRIVE * INV_VGST2VTM;
    const double VASAT_NUM = ESAT_L + vdsat + 2.0 * RDS_DRIVE * PINCH;
    const double TWO_RDS_PINCH = 2.0 * WVCOX_RDS * PINCH;
    const double DVASAT_NUM_DG =
        DESAT_L_DG + dvdsatDg + TWO_RDS_PINCH * (1.0 + sizeDg * vgsteff) -
        RDS_SHARE * (abulk * dvdsatDg - ABULK_VDSAT_SHARE + vdsat * dabulkDg);
    const double DVASAT_NUM_DB = DESAT_L_DB + dvdsatDb + TWO_RDS_PINCH * sizeDb * vgsteff -
                                 RDS_SHARE * (dabulkDb * vdsat + abulk * dvdsatDb);
    const double DVASAT_NUM_DD = DESAT_L_DD + dvdsatDd - RDS_SHARE * abulk * dvdsatDd;
    const double RDS_ABULK = WVCOX_RDS * abulk;
    const double INV_VASAT_DEN = 1.0 / (LAMBDA_TWICE + RDS_ABULK);
    const double DVASAT_DEN_DG = -2.0 * lambdaDg + WVCOX_RDS * (abulk * sizeDg + dabulkDg);
    const double DVASAT_DEN_DB = dabulkDb * WVCOX_RDS + RDS_ABULK * sizeDb;
    const double VASAT = VASAT_NUM * INV_VASAT_DEN;
    const double DVASAT_DG = (DVASAT_NUM_DG - VASAT * DVASAT_DEN_DG) * INV_VASAT_DEN;
    const double DVASAT_DB = (DVASAT_NUM_DB - VASAT * DVASAT_DEN_DB) * INV_VASAT_DEN;
    const double DVASAT_DD = DVASAT_NUM_DD * INV_VASAT_DEN;

    if (vdseff > vds) {
      vdseff = vds;
    }
    const double PAST = vds - vdseff; // drain voltage past the effective one
    double invPast = 0.0;
    if (PAST > d.pastOnset) {
      invPast = 1.0 / PAST;
    }

    // Early voltage of channel-length modulation.
    double vaclm = MAX_EXP;
    double dvaclmDg = 0.0;
    double dvaclmDd = 0.0;
    double dvaclmDb = 0.0;
    if (PAST > 1.0e-10) {
      const double INV = 1.0 / (d.pclmLitl * abulk);
      const double DINV = -INV * INV * d.pclmLitl;
      const double DINV_DB = DINV * dabulkDb;
      const double DINV_DG = DINV * dabulkDg;
      const double DRIVE_SHARE = vgsteff * INV_ESAT_L;
      const double LENGTH = d.leff * (abulk + DRIVE_SHARE);
      const double DLENGTH_DG = d.leff * ((1.0 - DRIVE_SHARE * DESAT_L_DG) * INV_ESAT_L + dabulkDg);
      const double DLENGTH_DB = d.leff * (dabulkDb - DRIVE_SHARE * DESAT_L_DB * INV_ESAT_L);
      const double DLENGTH_DD = -DRIVE_SHARE * DESAT_L_DD * INV_ESAT_L * d.leff;
      const double SLOPE = INV * LENGTH;
      vaclm = SLOPE * PAST;
      dvaclmDg = INV * DLENGTH_DG * PAST - SLOPE * dvdseffDg + LENGTH * PAST * DINV_DG;
      dvaclmDb = (DINV_DB * LENGTH + INV * DLENGTH_DB) * PAST - SLOPE * dvdseffDb;
      dvaclmDd = INV * DLENGTH_DD * PAST + SLOPE * (1.0 - DVDSEFF_DD);
    }

    // Early voltage of the drain's hold on the barrier.
    double vadibl = MAX_EXP;
    double dvadiblDg = 0.0;
    double dvadiblDd = 0.0;
    double dvadiblDb = 0.0;
    if (d.thetaRout > 0.0) {
      const double ABULK_VDSAT = abulk * vdsat;
      const double NUM = VGST2VTM * ABULK_VDSAT;
      const double DNUM_DG =
          VGST2VTM * abulk * dvdsatDg + ABULK_VDSAT + VGST2VTM * vdsat * dabulkDg;
      const double DNUM_DB = VGST2VTM * (dabulkDb * vdsat + abulk * dvdsatDb);
      const double DNUM_DD = VGST2VTM * abulk * dvdsatDd;
      const double INV_SUM = 1.0 / (VGST2VTM + ABULK_VDSAT);
      const double DSUM_DG = 1.0 + abulk * dvdsatDg + vdsat * dabulkDg;
      const double DSUM_DB = abulk * dvdsatDb + dabulkDb * vdsat;
      const double DSUM_DD = abulk * dvdsatDd;
      const double RATIO = NUM * INV_SUM;
      const double RATIO_OVER_SUM = RATIO * INV_SUM;
      vadibl = (VGST2VTM - RATIO) * d.invThetaRout;
      dvadiblDg = (1.0 - DNUM_DG * INV_SUM + RATIO_OVER_SUM * DSUM_DG) * d.invThetaRout;
      dvadiblDb = (-DNUM_DB * INV_SUM + RATIO_OVER_SUM * DSUM_DB) * d.invThetaRout;
      dvadiblDd = (-DNUM_DD * INV_SUM + RATIO_OVER_SUM * DSUM_DD) * d.invThetaRout;
      dvadiblDb = dvadiblDb * b.routFactor - vadibl * b.droutFactorDb;
      vadibl *= b.routFactor;
      dvadiblDg *= b.routFactor;
      dvadiblDd *= b.routFactor;
    }

    // The two in parallel, raised by the gate drive (PVAG), on top of the
    // Early voltage at saturation.
    double gateRise = 1.0;
    double dgateRiseDg = 0.0;
    double dgateRiseDb = 0.0;
    double dgateRiseDd = 0.0;
    if (d.pvag != 0.0) {
      const double PVAG_FIELD = d.pvag * INV_ESAT_L;
      double pvagTerm = PVAG_FIELD * vgsteff;
      if (pvagTerm > -0.9) {
        gateRise = 1.0 + pvagTerm;
        dgateRiseDg = PVAG_FIELD * (1.0 - vgsteff * DESAT_L_DG * INV_ESAT_L);
        dgateRiseDb = -pvagTerm * DESAT_L_DB * INV_ESAT_L;
        dgateRiseDd = -pvagTerm * DESAT_L_DD * INV_ESAT_L;
      } else {
        double inv = 1.0 / (17.0 + 20.0 * pvagTerm);
        gateRise = (0.8 + pvagTerm) * inv;
        inv *= inv;
        dgateRiseDg = PVAG_FIELD * (1.0 - vgsteff * DESAT_L_DG * INV_ESAT_L) * inv;
        pvagTerm *= inv * INV_ESAT_L;
        dgateRiseDb = -pvagTerm * DESAT_L_DB;
        dgateRiseDd = -pvagTerm * DESAT_L_DD;
      }
    }
    const double INV_VA_SUM = 1.0 / (vaclm + vadibl);
    const double PARALLEL = vaclm * vadibl * INV_VA_SUM;
    const double CLM_SHARE = vaclm * INV_VA_SUM;
    const double DIBL_SHARE = vadibl * INV_VA_SUM;
    const double CLM_SHARE_2 = CLM_SHARE * CLM_SHARE;
    const double DIBL_SHARE_2 = DIBL_SHARE * DIBL_SHARE;
    const double DPARALLEL_DG = CLM_SHARE_2 * dvadiblDg + DIBL_SHARE_2 * dvaclmDg;
    const double DPARALLEL_DD = CLM_SHARE_2 * dvadiblDd + DIBL_SHARE_2 * dvaclmDd;
    const double DPARALLEL_DB = CLM_SHARE_2 * dvadiblDb + DIBL_SHARE_2 * dvaclmDb;
    const double VA = VASAT + gateRise * PARALLEL;
    const double DVA_DG = DVASAT_DG + PARALLEL * dgateRiseDg + gateRise * DPARALLEL_DG;
    const double DVA_DD = DVASAT_DD + PARALLEL * dgateRiseDd + gateRise * DPARALLEL_DD;
    const double DVA_DB = DVASAT_DB + PARALLEL * dgateRiseDb + gateRise * DPARALLEL_DB;

    // Early voltage of the substrate current's effect on the body.
    // It is Leff exp(PSCBE1 litl / past) / PSCBE2, so its logarithm falls by
    // `scbeArg` per relative rise of the drain voltage past saturation.
    double invVascbe = INV_MAX_EXP;
    double scbeArg = 0.0;
    if (d.pscbe2 > 0.0) {
      if (PAST > d.scbeOnset) {
        scbeArg = d.scbeLength * invPast;
        invVascbe = d.pscbe2OverLeff * std::exp(-scbeArg);
      } else {
        invVascbe = d.invScbeFloor;
      }
    }

    // The current of the linear region at the effective drain voltage,
    // through the series resistance.
    const double COX_W_OVER_L = d.coxOverL * weff;
    const double BETA = UEFF * COX_W_OVER_L;
    const double DBETA_DG = COX_W_OVER_L * DUEFF_DG + BETA * WIDTH_DG;
    const double DBETA_DD = COX_W_OVER_L * DUEFF_DD;
    const double DBETA_DB = COX_W_OVER_L * DUEFF_DB + BETA * WIDTH_DB;
    const double ABULK_VDSEFF_SHARE = abulk * vdseff * INV_VGST2VTM;
    const double CHARGE_SHARE = 1.0 - 0.5 * ABULK_VDSEFF_SHARE;
    const double DCHARGE_SHARE_DG =
        -0.5 * (abulk * dvdseffDg - ABULK_VDSEFF_SHARE + vdseff * dabulkDg) * INV_VGST2VTM;
    const double DCHARGE_SHARE_DD = -0.5 * abulk * DVDSEFF_DD * INV_VGST2VTM;
    const double DCHARGE_SHARE_DB = -0.5 * (abulk * dvdseffDb + dabulkDb * vdseff) * INV_VGST2VTM;
    const double FGCHE1 = vgsteff * CHARGE_SHARE;
    const double DFGCHE1_DG = vgsteff * DCHARGE_SHARE_DG + CHARGE_SHARE;
    const double DFGCHE1_DD = vgsteff * DCHARGE_SHARE_DD;
    const double DFGCHE1_DB = vgsteff * DCHARGE_SHARE_DB;
    const double FIELD_SHARE = vdseff * INV_ESAT_L;
    const double INV_FGCHE2 = 1.0 / (1.0 + FIELD_SHARE);
    const double DFGCHE2_DG = (dvdseffDg - FIELD_SHARE * DESAT_L_DG) * INV_ESAT_L;
    const double DFGCHE2_DD = (DVDSEFF_DD - FIELD_SHARE * DESAT_L_DD) * INV_ESAT_L;
    const double DFGCHE2_DB = (dvdseffDb - FIELD_SHARE * DESAT_L_DB) * INV_ESAT_L;
    const double GCHE = BETA * FGCHE1 * INV_FGCHE2;
    const double DGCHE_DG =
        (BETA * DFGCHE1_DG + FGCHE1 * DBETA_DG - GCHE * DFGCHE2_DG) * INV_FGCHE2;
    const double DGCHE_DD =
        (BETA * DFGCHE1_DD + FGCHE1 * DBETA_DD - GCHE * DFGCHE2_DD) * INV_FGCHE2;
    const double DGCHE_DB =
        (BETA * DFGCHE1_DB + FGCHE1 * DBETA_DB - GCHE * DFGCHE2_DB) * INV_FGCHE2;
    const double INV_SERIES = 1.0 / (1.0 + GCHE * rds);
    const double VDSEFF_SHARE = vdseff * INV_SERIES;
    const double IDL = GCHE * VDSEFF_SHARE;
    const double IDL_GCHE = IDL * GCHE;
    const double DIDL_DG =
        (GCHE * dvdseffDg + VDSEFF_SHARE * DGCHE_DG - IDL_GCHE * drdsDg) * INV_SERIES;
    const double DIDL_DD = (GCHE * DVDSEFF_DD + VDSEFF_SHARE * DGCHE_DD) * INV_SERIES;
    const double DIDL_DB =
        (GCHE * dvdseffDb + VDSEFF_SHARE * DGCHE_DB - IDL_GCHE * drdsDb) * INV_SERIES;

    // Past the effective drain voltage the current rises over the Early
    // voltage, and again over the substrate current's.
    const double INV_VA = 1.0 / VA;
    const double PAST_OVER_VA = PAST * INV_VA;
    const double RISE = 1.0 + PAST_OVER_VA;
    const double IDSA = IDL * RISE;
    const double IDL_OVER_VA = IDL * INV_VA;
    const double DIDSA_DG = RISE * DIDL_DG - IDL_OVER_VA * (dvdseffDg + PAST_OVER_VA * DVA_DG);
    const double DIDSA_DD =
        RISE * DIDL_DD + IDL_OVER_VA * (1.0 - DVDSEFF_DD - PAST_OVER_VA * DVA_DD);
    const double DIDSA_DB = RISE * DIDL_DB - IDL_OVER_VA * (dvdseffDb + PAST_OVER_VA * DVA_DB);

    const double PAST_OVER_VASCBE = PAST * invVascbe;
    const double RISE_SCBE = 1.0 + PAST_OVER_VASCBE;
    const double IDSA_OVER_VASCBE = IDSA * invVascbe;
    const double SCBE_SLOPE = IDSA_OVER_VASCBE * (1.0 + scbeArg);
    double gm = RISE_SCBE * DIDSA_DG - SCBE_SLOPE * dvdseffDg;
    double gds = RISE_SCBE * DIDSA_DD + SCBE_SLOPE * (1.0 - DVDSEFF_DD);
    double gmb = RISE_SCBE * DIDSA_DB - SCBE_SLOPE * dvdseffDb;

    // From the effective gate drive and body bias to vgs, vds and vbs.
    gds += gm * dvgsteffDvd;
    gmb += gm * dvgsteffDvb;
    gm *= dvgsteffDvg;
    gmb *= b.dvbseffDvbs;

    out.id = IDSA * RISE_SCBE;
    out.gm = gm;
    out.gds = gds;
    out.gmbs = gmb;

    // Substrate current: a share of the channel current that rises as
    // exp(-BETA0 / (vds - vdseff)), the field at the drain end.
    if (d.substrate) {
      double share = 0.0;
      double dshareDg = 0.0;
      double dshareDd = 0.0;
      double dshareDb = 0.0;
      if (PAST > d.impactOnset) {
        const double ARG = -d.beta0 * invPast;
        share = d.impactRatio * PAST * std::exp(ARG);
        const double SLOPE = share * invPast * (ARG - 1.0);
        dshareDg = SLOPE * dvdseffDg;
        dshareDd = SLOPE * (DVDSEFF_DD - 1.0);
        dshareDb = SLOPE * dvdseffDb;
      } else {
        const double SLOPE = d.impactRatio * MIN_EXP;
        share = SLOPE * PAST;
        dshareDg = -SLOPE * dvdseffDg;
        dshareDd = SLOPE * (1.0 - DVDSEFF_DD);
        dshareDb = -SLOPE * dvdseffDb;
      }
      double gbg = share * DIDSA_DG + IDSA * dshareDg;
      double gbd = share * DIDSA_DD + IDSA * dshareDd;
      double gbb = share * DIDSA_DB + IDSA * dshareDb;
      gbd += gbg * dvgsteffDvd;
      gbb += gbg * dvgsteffDvb;
      gbg *= dvgsteffDvg;
      gbb *= b.dvbseffDvbs;
      out.isub = share * IDSA;
      out.gsubGate = gbg;
      out.gsubDrain = gbd;
      out.gsubBulk = gbb;
    }
    return out;
  }

  /**
   * @brief The same at a bulk-source voltage: with the body state of the
   *        device when vbs is zero, computed here otherwise.
   *
   * @param vgs Gate-source voltage (V) of an N-channel device.
   * @param vds Drain-source voltage (V), not negative.
   * @param vbs Bulk-source voltage (V).
   * @param d The prepared device.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static Channel channel(double vgs, double vds, double vbs,
                                       const MosfetBsim3Device& d) noexcept {
    if (vbs == 0.0) {
      return channel(vgs, vds, d.atZeroBody, d);
    }
    return channel(vgs, vds, body(vbs, d), d);
  }

  /**
   * @brief A device at its four terminal voltages.
   *
   * Takes the voltages as they are in the circuit. A P-channel device is
   * evaluated on the negated voltages; a channel whose drain is below its
   * source is evaluated with the ends exchanged and `reversed` set. Every
   * current and conductance is of the M devices together.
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
                                          const MosfetBsim3Device& d,
                                          double gmin = 1e-12) noexcept {
    const double VGS = d.sign * (vg - vs);
    const double VDS = d.sign * (vd - vs);
    const double VBS = d.sign * (vb - vs);
    const double VBD = VBS - VDS;

    Operating at;
    at.sign = d.sign;
    junction(VBS, d.isSource, d.nvtm, d.vjsm, d.isEvjsm, gmin, at.ibs, at.gbs);
    junction(VBD, d.isDrain, d.nvtm, d.vjdm, d.isEvjdm, gmin, at.ibd, at.gbd);
    at.reversed = VDS < 0.0;
    at.channel = at.reversed ? channel(VGS - VDS, -VDS, VBD, d) : channel(VGS, VDS, VBS, d);

    at.ibs *= d.m;
    at.gbs *= d.m;
    at.ibd *= d.m;
    at.gbd *= d.m;
    at.channel.id *= d.m;
    at.channel.gm *= d.m;
    at.channel.gds *= d.m;
    at.channel.gmbs *= d.m;
    at.channel.isub *= d.m;
    at.channel.gsubGate *= d.m;
    at.channel.gsubDrain *= d.m;
    at.channel.gsubBulk *= d.m;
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

  /* -------------------------------- Charge -------------------------------- */

  /**
   * @brief The channel's charge at one bias, by the charge-thickness form
   *        (CAPMOD 3), for a single device of the M in parallel.
   *
   * The inversion charge sits a finite depth below the oxide, which lowers
   * the gate's capacitance to it; the depth falls as the gate drive rises.
   * The surface potential rises with the gate drive as well, which takes
   * some of the drive from the charge. Accumulation, depletion and inversion
   * are one expression each, joined smoothly at the flat-band voltage and at
   * the saturation voltage.
   *
   * @param vgs Gate-source voltage (V) of an N-channel device.
   * @param vds Drain-source voltage (V), not negative.
   * @param b The body state at the bulk-source voltage, from `body()`.
   * @param d The prepared device.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static MosfetBsim3ChannelCharge channelCharge(double vgs, double vds,
                                                              const MosfetBsim3Body& b,
                                                              const MosfetBsim3Device& d) noexcept {
    MosfetBsim3ChannelCharge q;
    const MosfetBsim3ChargeDevice& c = d.cv;
    if (!c.channel) {
      return q;
    }
    const Drive G = drive(vgs, vds, b, d);
    const double VGST = G.vgsEff - G.vth;

    // The body bias the charge sees: under forward bias it saturates at phi.
    double vbseffCv = b.vbseff;
    double dvbseffCvDb = 1.0;
    if (!(b.vbseff < 0.0)) {
      const double SHARE = d.phi / (d.phi + b.vbseff);
      vbseffCv = d.phi - d.phi * SHARE;
      dvbseffCvDb = SHARE * SHARE;
    }

    // The bulk charge factor at no gate drive, floored and scaled as the
    // current's is.
    double abulk0 = b.abulk0;
    double dabulk0Db = b.dabulk0Db;
    if (abulk0 < 0.1) {
      const double INV = 1.0 / (3.0 - 20.0 * abulk0);
      abulk0 = (0.2 - abulk0) * INV;
      dabulk0Db *= INV * INV;
    }
    dabulk0Db = dabulk0Db * b.ketaFactor + abulk0 * b.dketaFactorDb;
    abulk0 *= b.ketaFactor;

    // The gate drive of the charge: its own turn-on width and shift.
    const double NOFF = G.n * c.noff;
    const double DNOFF_DD = c.noff * G.dnDd;
    const double DNOFF_DB = c.noff * G.dnDb;
    const double NOFF_VT = d.vtm * NOFF;
    const double OVER = (VGST - c.voffcv) / NOFF_VT;
    double vgsteff = 0.0;
    double dvgsteffDg = 0.0;
    double dvgsteffDd = 0.0;
    double dvgsteffDb = 0.0;
    if (OVER > EXP_THRESHOLD) {
      vgsteff = VGST - c.voffcv;
      dvgsteffDg = G.dvgsEffDvgs;
      dvgsteffDd = -G.dvthDd;
      dvgsteffDb = -G.dvthDb;
    } else if (OVER < -EXP_THRESHOLD) {
      vgsteff = NOFF_VT * std::log(1.0 + MIN_EXP);
      dvgsteffDd = vgsteff / NOFF;
      dvgsteffDb = dvgsteffDd * DNOFF_DB;
      dvgsteffDd *= DNOFF_DD;
    } else {
      const double E = std::exp(OVER);
      vgsteff = NOFF_VT * std::log(1.0 + E);
      dvgsteffDg = E / (1.0 + E);
      dvgsteffDd = -dvgsteffDg * (G.dvthDd + (VGST - c.voffcv) / NOFF * DNOFF_DD) +
                   vgsteff / NOFF * DNOFF_DD;
      dvgsteffDb = -dvgsteffDg * (G.dvthDb + (VGST - c.voffcv) / NOFF * DNOFF_DB) +
                   vgsteff / NOFF * DNOFF_DB;
      dvgsteffDg *= G.dvgsEffDvgs;
    }

    // The flat-band voltage, approached smoothly from the accumulation side.
    const double BELOW = c.vfbzb - G.vgsEff + vbseffCv - JOIN_3;
    const double BELOW_JOIN =
        std::sqrt(BELOW * BELOW + (c.vfbzb <= 0.0 ? -4.0 : 4.0) * JOIN_3 * c.vfbzb);
    const double BELOW_SHARE = 0.5 * (1.0 + BELOW / BELOW_JOIN);
    const double VFBEFF = c.vfbzb - 0.5 * (BELOW + BELOW_JOIN);
    const double DVFBEFF_DG = BELOW_SHARE * G.dvgsEffDvgs;
    const double DVFBEFF_DB = -BELOW_SHARE * dvbseffCvDb;

    // Depth of the charge in accumulation and depletion: it grows
    // exponentially with the field towards the Debye length.
    const double COX = d.cox;
    const double TOX_SCALED = 1.0e8 * c.tox;
    const double FIELD = (G.vgsEff - vbseffCv - c.vfbzb) / TOX_SCALED;
    const double DFIELD_DG = G.dvgsEffDvgs / TOX_SCALED;
    const double DFIELD_DB = -dvbseffCvDb / TOX_SCALED;
    const double DEPTH_ARG = FIELD * c.acde;
    double tcen = 0.0;
    double dtcenDg = 0.0;
    double dtcenDb = 0.0;
    if ((-EXP_THRESHOLD < DEPTH_ARG) && (DEPTH_ARG < EXP_THRESHOLD)) {
      tcen = c.ldeb * std::exp(DEPTH_ARG);
      dtcenDg = c.acde * tcen;
      dtcenDb = dtcenDg * DFIELD_DB;
      dtcenDg *= DFIELD_DG;
    } else if (DEPTH_ARG <= -EXP_THRESHOLD) {
      tcen = c.ldeb * MIN_EXP;
    } else {
      tcen = c.ldeb * MAX_EXP;
    }
    const double LINK = 1.0e-3 * c.tox;
    const double ROOM = c.ldeb - tcen - LINK;
    const double ROOM_JOIN = std::sqrt(ROOM * ROOM + 4.0 * LINK * c.ldeb);
    tcen = c.ldeb - 0.5 * (ROOM + ROOM_JOIN);
    const double ROOM_SHARE = 0.5 * (1.0 + ROOM / ROOM_JOIN);
    dtcenDg *= ROOM_SHARE;
    dtcenDb *= ROOM_SHARE;

    double ccen = EPS_SILICON / tcen;
    double series = COX / (COX + ccen);
    double coxeff = series * ccen;
    double dcoxeffDg = series * series * (-ccen / tcen);
    double dcoxeffDb = dcoxeffDg * dtcenDb;
    dcoxeffDg *= dtcenDg;
    double coxWLcen = c.coxWL * coxeff / COX;

    // Accumulation charge.
    const double QAC0 = coxWLcen * (VFBEFF - c.vfbzb);
    double qOverCox = QAC0 / coxeff;
    const double DQAC0_DG = coxWLcen * DVFBEFF_DG + qOverCox * dcoxeffDg;
    const double DQAC0_DB = coxWLcen * DVFBEFF_DB + qOverCox * dcoxeffDb;

    // Depletion charge under the gate.
    const double HALF_K1 = 0.5 * d.k1ox;
    const double DEPLETING = G.vgsEff - VFBEFF - vbseffCv - vgsteff;
    double root = 0.0;
    double slope = 0.0;
    if (d.k1ox != 0.0) {
      if (DEPLETING < 0.0) {
        root = HALF_K1 + DEPLETING / d.k1ox;
        slope = coxWLcen;
      } else {
        root = std::sqrt(HALF_K1 * HALF_K1 + DEPLETING);
        slope = coxWLcen * HALF_K1 / root;
      }
    }
    const double QSUB0 = coxWLcen * d.k1ox * (root - HALF_K1);
    qOverCox = QSUB0 / coxeff;
    const double DQSUB0_DG =
        slope * (G.dvgsEffDvgs - DVFBEFF_DG - dvgsteffDg) + qOverCox * dcoxeffDg;
    const double DQSUB0_DD = -slope * dvgsteffDd;
    const double DQSUB0_DB =
        -slope * (DVFBEFF_DB + dvbseffCvDb + dvgsteffDb) + qOverCox * dcoxeffDb;

    // The surface potential's rise with the gate drive, and the drive less it.
    const double DRIVE_SUM = 2.0 * c.surfaceRoot + vgsteff;
    const double DELTA_PHI = d.vtm * std::log(1.0 + DRIVE_SUM * vgsteff / c.surfaceScale);
    const double DDELTA_PHI_DG =
        2.0 * d.vtm * (DRIVE_SUM - c.surfaceRoot) / (c.surfaceScale + DRIVE_SUM * vgsteff);
    const double LESS = vgsteff - DELTA_PHI - 0.001;
    const double DLESS_DG = 1.0 - DDELTA_PHI_DG;
    const double LESS_JOIN = std::sqrt(LESS * LESS + vgsteff * 0.004);
    const double VGDP = 0.5 * (LESS + LESS_JOIN);
    const double DVGDP_DG = 0.5 * (DLESS_DG + (LESS * DLESS_DG + 0.002) / LESS_JOIN);

    // Depth of the inversion charge: it falls with the drive and the threshold.
    const double THRESHOLD_TERM = 4.0 * (G.vth - c.vfbzb - d.phi);
    const double TWO_TOX = TOX_SCALED + TOX_SCALED;
    double inversionField = 0.0;
    double dinversionFieldDd = 0.0;
    double dinversionFieldDb = 0.0;
    if (THRESHOLD_TERM >= 0.0) {
      inversionField = (vgsteff + THRESHOLD_TERM) / TWO_TOX;
      dinversionFieldDd = (dvgsteffDd + 4.0 * G.dvthDd) / TWO_TOX;
      dinversionFieldDb = (dvgsteffDb + 4.0 * G.dvthDb) / TWO_TOX;
    } else {
      inversionField = (vgsteff + 1.0e-20) / TWO_TOX;
      dinversionFieldDd = dvgsteffDd / TWO_TOX;
      dinversionFieldDb = dvgsteffDb / TWO_TOX;
    }
    const double POWER = std::exp(0.7 * std::log(inversionField));
    const double ONE_PLUS = 1.0 + POWER;
    const double DPOWER = 0.7 * POWER / (inversionField * TWO_TOX);
    tcen = 1.9e-9 / ONE_PLUS;
    dtcenDg = -1.9e-9 * DPOWER / ONE_PLUS / ONE_PLUS;
    double dtcenDd = TWO_TOX * dtcenDg;
    dtcenDb = dtcenDd * dinversionFieldDb;
    dtcenDd *= dinversionFieldDd;
    dtcenDg *= dvgsteffDg;

    ccen = EPS_SILICON / tcen;
    series = COX / (COX + ccen);
    coxeff = series * ccen;
    dcoxeffDg = series * series * (-ccen / tcen);
    const double DCOXEFF_DD = dcoxeffDg * dtcenDd;
    dcoxeffDb = dcoxeffDg * dtcenDb;
    dcoxeffDg *= dtcenDg;
    coxWLcen = c.coxWL * coxeff / COX;

    // The drain voltage the charge sees: vds up to the charge's saturation
    // voltage, joined smoothly.
    const double ABULK = abulk0 * c.abulkFactor;
    const double DABULK_DB = c.abulkFactor * dabulk0Db;
    const double VDSAT = VGDP / ABULK;
    const double PAST = VDSAT - vds - JOIN_4;
    double dpastDg = DVGDP_DG / ABULK;
    const double DPAST_DB = -VDSAT * DABULK_DB / ABULK;
    const double PAST_JOIN = std::sqrt(PAST * PAST + 4.0 * JOIN_4 * VDSAT);
    double dpastJoinDg = (PAST + JOIN_4 + JOIN_4) / PAST_JOIN;
    const double DPAST_JOIN_DD = -PAST / PAST_JOIN;
    const double DPAST_JOIN_DB = dpastJoinDg * DPAST_DB;
    dpastJoinDg *= dpastDg;
    double vdseff = 0.0;
    double dvdseffDg = 0.0;
    double dvdseffDd = 0.0;
    double dvdseffDb = 0.0;
    if (PAST >= 0.0) {
      vdseff = VDSAT - 0.5 * (PAST + PAST_JOIN);
      dvdseffDg = 0.5 * (dpastDg - dpastJoinDg);
      dvdseffDd = 0.5 * (1.0 - DPAST_JOIN_DD);
      dvdseffDb = 0.5 * (DPAST_DB - DPAST_JOIN_DB);
    } else {
      const double SHARE = (JOIN_4 + JOIN_4) / (PAST_JOIN - PAST);
      const double KEPT = 1.0 - SHARE;
      const double RATE = VDSAT * SHARE / (PAST_JOIN - PAST);
      vdseff = VDSAT * KEPT;
      dvdseffDg = dpastDg * KEPT + RATE * (dpastJoinDg - dpastDg);
      dvdseffDd = RATE * (DPAST_JOIN_DD + 1.0);
      dvdseffDb = DPAST_DB * (1.0 - RATE) + RATE * DPAST_JOIN_DB;
    }
    if (vds == 0.0) {
      vdseff = 0.0;
      dvdseffDg = 0.0;
      dvdseffDb = 0.0;
    }

    // The gate's charge to the inversion layer.
    const double AV = ABULK * vdseff;
    double denom = 12.0 * (VGDP - 0.5 * AV + 1.0e-20);
    const double RATIO = AV / denom;
    const double GATE_SLOPE = 1.0 - 12.0 * RATIO * RATIO;
    const double DRAIN_SLOPE = ABULK * (6.0 * AV * (4.0 * VGDP - AV) / (denom * denom) - 0.5);
    const double ABULK_SLOPE = DRAIN_SLOPE * vdseff / ABULK;

    double qgate = coxWLcen * (VGDP - AV * (0.5 - RATIO));
    qOverCox = qgate / coxeff;
    double cgg1 = coxWLcen * (GATE_SLOPE * DVGDP_DG + DRAIN_SLOPE * dvdseffDg);
    const double CGD1 =
        coxWLcen * DRAIN_SLOPE * dvdseffDd + cgg1 * dvgsteffDd + qOverCox * DCOXEFF_DD;
    const double CGB1 = coxWLcen * (DRAIN_SLOPE * dvdseffDb + ABULK_SLOPE * DABULK_DB) +
                        cgg1 * dvgsteffDb + qOverCox * dcoxeffDb;
    cgg1 = cgg1 * dvgsteffDg + qOverCox * dcoxeffDg;

    // The bulk's share of it.
    const double LESS_ABULK = 1.0 - ABULK;
    const double DENOM_2 = denom * denom;
    const double BULK_GATE = 12.0 * LESS_ABULK * AV * AV / (DENOM_2 * ABULK) * DVGDP_DG;
    const double BULK_DRAIN = -LESS_ABULK * DRAIN_SLOPE / ABULK;
    const double BULK_ABULK = -(12.0 * LESS_ABULK * AV * AV / (DENOM_2 * ABULK) * VGDP / ABULK +
                                vdseff * (0.5 - AV / denom));
    double qbulk = coxWLcen * LESS_ABULK * (0.5 * vdseff - AV * vdseff / denom);
    qOverCox = qbulk / coxeff;
    double cbg1 = coxWLcen * (BULK_GATE + BULK_DRAIN * dvdseffDg);
    const double CBD1 =
        coxWLcen * BULK_DRAIN * dvdseffDd + cbg1 * dvgsteffDd + qOverCox * DCOXEFF_DD;
    const double CBB1 = coxWLcen * (BULK_DRAIN * dvdseffDb + BULK_ABULK * DABULK_DB) +
                        cbg1 * dvgsteffDb + qOverCox * dcoxeffDb;
    cbg1 = cbg1 * dvgsteffDg + qOverCox * dcoxeffDg;

    // The source's share of the channel's charge.
    double qsrc = 0.0;
    double csg = 0.0;
    double csd = 0.0;
    double csb = 0.0;
    if (c.partition == 2) {
      qsrc = -coxWLcen * (VGDP / 2.0 + AV / 4.0 - 0.5 * AV * AV / denom);
      qOverCox = qsrc / coxeff;
      denom += denom;
      const double DENOM_SQ = denom * denom;
      const double SHARE = -(0.25 - 12.0 * AV * (4.0 * VGDP - AV) / DENOM_SQ);
      const double SOURCE_GATE = -(0.5 + 24.0 * AV * AV / DENOM_SQ) * DVGDP_DG;
      const double SOURCE_DRAIN = SHARE * ABULK;
      const double SOURCE_ABULK = SHARE * vdseff;
      csg = coxWLcen * (SOURCE_GATE + SOURCE_DRAIN * dvdseffDg);
      csd = coxWLcen * SOURCE_DRAIN * dvdseffDd + csg * dvgsteffDd + qOverCox * DCOXEFF_DD;
      csb = coxWLcen * (SOURCE_DRAIN * dvdseffDb + SOURCE_ABULK * DABULK_DB) + csg * dvgsteffDb +
            qOverCox * dcoxeffDb;
      csg = csg * dvgsteffDg + qOverCox * dcoxeffDg;
    } else if (c.partition == 0) {
      const double MID = denom / 12.0;
      const double SCALE = 0.5 * coxWLcen / (MID * MID);
      const double CUBIC =
          VGDP * (2.0 * AV * AV / 3.0 + VGDP * (VGDP - 4.0 * AV / 3.0)) - 2.0 * AV * AV * AV / 15.0;
      qsrc = -SCALE * CUBIC;
      qOverCox = qsrc / coxeff;
      const double QUAD = 4.0 / 3.0 * VGDP * (VGDP - AV) + 0.4 * AV * AV;
      const double SOURCE_GATE =
          -2.0 * qsrc / MID - SCALE * (VGDP * (3.0 * VGDP - 8.0 * AV / 3.0) + 2.0 * AV * AV / 3.0);
      const double SOURCE_DRAIN = ABULK * (qsrc / MID + SCALE * QUAD);
      const double SOURCE_ABULK = SOURCE_DRAIN * vdseff / ABULK;
      csg = SOURCE_GATE * DVGDP_DG + SOURCE_DRAIN * dvdseffDg;
      csd = csg * dvgsteffDd + SOURCE_DRAIN * dvdseffDd + qOverCox * DCOXEFF_DD;
      csb = csg * dvgsteffDb + SOURCE_DRAIN * dvdseffDb + SOURCE_ABULK * DABULK_DB +
            qOverCox * dcoxeffDb;
      csg = csg * dvgsteffDg + qOverCox * dcoxeffDg;
    } else {
      qsrc = -0.5 * qgate;
      csg = -0.5 * cgg1;
      csd = -0.5 * CGD1;
      csb = -0.5 * CGB1;
    }

    // Together: the gate holds the accumulation and depletion charges
    // besides, and the bulk their opposites.
    qgate += QAC0 + QSUB0 - qbulk;
    qbulk -= (QAC0 + QSUB0);
    const double CBG = cbg1 - DQAC0_DG - DQSUB0_DG;
    const double CBD = CBD1 - DQSUB0_DD;
    double cbb = CBB1 - DQAC0_DB - DQSUB0_DB;
    const double CGG = cgg1 - CBG;
    const double CGD = CGD1 - CBD;
    double cgb = CGB1 - cbb;
    cgb *= b.dvbseffDvbs;
    cbb *= b.dvbseffDvbs;
    csb *= b.dvbseffDvbs;

    q.gate = qgate;
    q.bulk = qbulk;
    q.drain = -(qgate + qbulk + qsrc);
    q.cgg = CGG;
    q.cgs = -(CGG + CGD + cgb);
    q.cgd = CGD;
    q.cdg = -(CGG + CBG + csg);
    q.cds = CGG + CGD + cgb + CBG + CBD + cbb + csg + csd + csb;
    q.cdd = -(CGD + CBD + csd);
    q.cbg = CBG;
    q.cbs = -(CBG + CBD + cbb);
    q.cbd = CBD;
    return q;
  }

  /**
   * @brief What a device stores at its four terminal voltages: the channel's
   *        charge, the overlaps' and the two junctions', at the terminals.
   *
   * Takes the voltages as they are in the circuit, as `evaluate()` does. An
   * overlap's capacitance over the lightly doped region falls as its
   * gate-to-diffusion voltage goes negative (CGSL, CGDL, CKAPPA). A junction
   * in reverse stores the depletion charge of its bottom and two sidewalls,
   * each with a built-in potential and grading of its own; forward, its
   * capacitance goes on as the straight line it has at no bias.
   *
   * @param vd Drain voltage (V); likewise vg, vs, vb.
   * @param d The prepared device.
   *
   * @note RT-safe (no allocations, pure math).
   */
  [[nodiscard]] static MosfetBsim3Stored stored(double vd, double vg, double vs, double vb,
                                                const MosfetBsim3Device& d) noexcept {
    const MosfetBsim3ChargeDevice& c = d.cv;
    const double VGS = d.sign * (vg - vs);
    const double VDS = d.sign * (vd - vs);
    const double VBS = d.sign * (vb - vs);
    const double VBD = VBS - VDS;
    const double VGD = VGS - VDS;
    const double VGB = VGS - VBS;

    MosfetBsim3Stored out;
    out.reversed = VDS < 0.0;
    if (out.reversed) {
      out.channel = channelCharge(VGD, -VDS, VBD == 0.0 ? d.atZeroBody : body(VBD, d), d);
    } else {
      out.channel = channelCharge(VGS, VDS, VBS == 0.0 ? d.atZeroBody : body(VBS, d), d);
    }
    const MosfetBsim3ChannelCharge& q = out.channel;

    double cgdo = 0.0;
    double qgdo = 0.0;
    double cgso = 0.0;
    double qgso = 0.0;
    overlap(VGD, c.cgdo, c.cgdl, c.ckappa, cgdo, qgdo);
    overlap(VGS, c.cgso, c.cgsl, c.ckappa, cgso, qgso);
    double qbd = 0.0;
    double qbs = 0.0;
    junctionCharge(VBD, c.drain, c, qbd, out.capbd);
    junctionCharge(VBS, c.source, c, qbs, out.capbs);

    const double QGB = c.cgbo * VGB;
    const double GATE = q.gate + qgdo + qgso + QGB;
    const double BULK = q.bulk - QGB;
    double drain = 0.0;
    if (out.reversed) {
      // The channel's acting drain is the source terminal.
      const double SOURCE = q.drain - qgso;
      drain = -(GATE + BULK + SOURCE);
      out.cgg = q.cgg + cgdo + cgso + c.cgbo;
      out.cgd = q.cgs - cgdo;
      out.cgs = q.cgd - cgso;
      out.cdg = -(q.cgg + q.cbg + q.cdg + cgdo);
      out.cdd = out.capbd + cgdo - (q.cgs + q.cbs + q.cds);
      out.cds = -(q.cgd + q.cbd + q.cdd);
      out.cbg = q.cbg - c.cgbo;
      out.cbd = q.cbs - out.capbd;
      out.cbs = q.cbd - out.capbs;
    } else {
      drain = q.drain - qgdo;
      out.cgg = q.cgg + cgdo + cgso + c.cgbo;
      out.cgd = q.cgd - cgdo;
      out.cgs = q.cgs - cgso;
      out.cdg = q.cdg - cgdo;
      out.cdd = q.cdd + out.capbd + cgdo;
      out.cds = q.cds;
      out.cbg = q.cbg - c.cgbo;
      out.cbd = q.cbd - out.capbd;
      out.cbs = q.cbs - out.capbs;
    }
    out.gate = GATE;
    out.bulk = BULK + qbd + qbs;
    out.drain = drain - qbd;

    for (double* each :
         {&out.gate, &out.bulk, &out.drain, &out.cgg, &out.cgd, &out.cgs, &out.cbg, &out.cbd,
          &out.cbs, &out.cdg, &out.cdd, &out.cds, &out.capbd, &out.capbs}) {
      *each *= d.m;
    }
    return out;
  }

private:
  /// Whether every quantity a prepared device keeps is a finite number: the
  /// device's own, what it stores and its body terms at no body bias. Three
  /// are voltages at which something sets in, and are positive infinity
  /// where it never does: `vjsm` and `vjdm`, a junction's without IJTH or
  /// without a saturation current, and `pastOnset`, the substrate current's
  /// without its terms. Those three are tested for being a number.
  [[nodiscard]] static bool everyQuantityFinite(const MosfetBsim3Device& d) noexcept {
    const MosfetBsim3ChargeDevice& c = d.cv;
    const MosfetBsim3Body& b = d.atZeroBody;
    return MosfetSpicePhysics::allFinite({d.sign,         d.m,
                                          d.leff,         d.weff,
                                          d.cox,          d.invCox,
                                          d.coxOverL,     d.invTox,
                                          d.factor1,      d.vtm,
                                          d.twoVtm,       d.vbsc,
                                          d.phi,          d.sqrtPhi,
                                          d.phis3,        d.invPhis3,
                                          d.xdepSlope,    d.invXdepSlope,
                                          d.vbiLessPhi,   d.dvt0,
                                          d.dvt2,         d.shortArg,
                                          d.dvt0w,        d.dvt2w,
                                          d.narrowArg,    d.vthBase,
                                          d.k1ox,         d.k2ox,
                                          d.k3,           d.k3b,
                                          d.narrow,       d.k3bNarrow,
                                          d.lateralShift, d.kt1Size,
                                          d.kt2,          d.kt2Temp,
                                          d.tempRatio,    d.eta0,
                                          d.etab,         d.theta0vb0,
                                          d.nfactorEps,   d.cdsc,
                                          d.cdscb,        d.cdscd,
                                          d.cit,          d.voff,
                                          d.twoVoff,      d.weakScale,
                                          d.weakInverse,  d.polyOnset,
                                          d.polyScale,    d.invPolyScale,
                                          d.dwg,          d.dwb,
                                          d.minusTwoDwg,  d.minusTwoDwb,
                                          d.prwg,         d.prwb,
                                          d.rds0,         d.rds0Prwg,
                                          d.rds0Prwb,     d.halfK1ox,
                                          d.xj,           d.a0,
                                          d.b0Width,      d.agsA0,
                                          d.keta,         d.ua,
                                          d.ub,           d.uc,
                                          d.u0temp,       d.vsatCox,
                                          d.esatLScale,   d.invEsatLScale,
                                          d.a1,           d.a2,
                                          d.invA2,        d.delta,
                                          d.twoDelta,     d.fourDelta,
                                          d.pclmLitl,     d.thetaRout,
                                          d.invThetaRout, d.pdiblcb,
                                          d.pvag,         d.pscbe2,
                                          d.scbeLength,   d.scbeOnset,
                                          d.invScbeFloor, d.pscbe2OverLeff,
                                          d.impactRatio,  d.beta0,
                                          d.impactOnset,  d.nvtm,
                                          d.isSource,     d.isDrain,
                                          d.isEvjsm,      d.isEvjdm}) &&
           !std::isnan(d.pastOnset) && !std::isnan(d.vjsm) && !std::isnan(d.vjdm) &&
           MosfetSpicePhysics::allFinite(
               {c.coxWL, c.tox,          c.vfbzb,       c.noff,        c.voffcv, c.acde,
                c.ldeb,  c.surfaceScale, c.surfaceRoot, c.abulkFactor, c.cgso,   c.cgdo,
                c.cgbo,  c.cgsl,         c.cgdl,        c.ckappa,      c.pb,     c.pbsw,
                c.pbswg, c.mj,           c.mjsw,        c.mjswg}) &&
           MosfetSpicePhysics::allFinite(
               {c.drain.bottom, c.drain.sidewall, c.drain.gateSidewall}) &&
           MosfetSpicePhysics::allFinite(
               {c.source.bottom, c.source.sidewall, c.source.gateSidewall}) &&
           MosfetSpicePhysics::allFinite(
               {b.vbseff,       b.dvbseffDvbs, b.theta0,        b.dtheta0Db,    b.vth,
                b.dvthDb,       b.dibl,        b.ddiblDb,       b.depletionCap, b.ddepletionCapDb,
                b.couplingCap,  b.cdscbTheta,  b.dnDd,          b.dwbRise,      b.dweffDb,
                b.prwbRise,     b.drdsDb,      b.abulk0,        b.dabulk0Db,    b.dabulkDg,
                b.dabulkDgDb,   b.ketaFactor,  b.dketaFactorDb, b.mobility,     b.routFactor,
                b.droutFactorDb});
  }

  /// The model's own physical constants.
  static constexpr double BOLTZMANN_OVER_CHARGE = 8.617087e-5; ///< k / q (V/K).
  static constexpr double EPS_OXIDE = 3.453133e-11;            ///< Of the gate oxide (F/m).
  static constexpr double EPS_SILICON = 1.03594e-10;           ///< Of silicon (F/m).
  static constexpr double CHARGE = 1.60219e-19;                ///< Elementary charge (C).
  static constexpr double PI = 3.141592654;                    ///< As the model has it.

  /// Exponentials are taken between -34 and 34 and held at these two values
  /// outside.
  static constexpr double EXP_THRESHOLD = 34.0;
  static constexpr double MAX_EXP = 5.834617425e14;
  static constexpr double INV_MAX_EXP = 1.0 / MAX_EXP;
  static constexpr double MIN_EXP = 1.713908431e-15;

  /// Widths of the charge's smooth joins (V).
  static constexpr double JOIN_1 = 0.02;
  static constexpr double JOIN_3 = 0.02;
  static constexpr double JOIN_4 = 0.02;

  /// A gate overlap at the voltage from the gate to its diffusion: the
  /// heavily doped part's capacitance, and the lightly doped part's, which
  /// a negative voltage depletes.
  static void overlap(double v, double heavy, double light, double kappa, double& capacitance,
                      double& charge) noexcept {
    const double SHIFTED = v + JOIN_1;
    const double JOIN = std::sqrt(SHIFTED * SHIFTED + 4.0 * JOIN_1);
    const double NEGATIVE = 0.5 * (SHIFTED - JOIN);
    const double ROOT = std::sqrt(1.0 - 4.0 * NEGATIVE / kappa);
    capacitance = heavy + light - light * (1.0 - 1.0 / ROOT) * (0.5 - 0.5 * SHIFTED / JOIN);
    charge = (heavy + light) * v - light * (NEGATIVE + 0.5 * kappa * (ROOT - 1.0));
  }

  /// A bulk junction's depletion charge and capacitance at its voltage.
  static void junctionCharge(double v, const MosfetBsim3JunctionCaps& caps,
                             const MosfetBsim3ChargeDevice& c, double& charge,
                             double& capacitance) noexcept {
    charge = 0.0;
    if (v == 0.0) {
      capacitance = caps.bottom + caps.sidewall + caps.gateSidewall;
      return;
    }
    if (v > 0.0) {
      const double AT_REST = caps.bottom + caps.sidewall + caps.gateSidewall;
      const double RISE = v * (caps.bottom * c.mj / c.pb + caps.sidewall * c.mjsw / c.pbsw +
                               caps.gateSidewall * c.mjswg / c.pbswg);
      charge = v * (AT_REST + 0.5 * RISE);
      capacitance = AT_REST + RISE;
      return;
    }
    capacitance = 0.0;
    const auto PART = [v, &charge, &capacitance](double atRest, double potential, double grading) {
      if (!(atRest > 0.0)) {
        return;
      }
      const double ARG = 1.0 - v / potential;
      const double SARG =
          grading == 0.5 ? 1.0 / std::sqrt(ARG) : std::exp(-grading * std::log(ARG));
      charge += potential * atRest * (1.0 - ARG * SARG) / (1.0 - grading);
      capacitance += atRest * SARG;
    };
    PART(caps.bottom, c.pb, c.mj);
    PART(caps.sidewall, c.pbsw, c.mjsw);
    PART(caps.gateSidewall, c.pbswg, c.mjswg);
  }

  /// What the current and the charge both start from at a bias: the
  /// threshold, the subthreshold swing factor and the gate voltage that is
  /// left of vgs after the gate's own depletion.
  struct Drive {
    double vth = 0.0;         ///< Threshold, lowered by the drain voltage (V).
    double dvthDb = 0.0;      ///< Its derivative with the effective body bias.
    double dvthDd = 0.0;      ///< With the drain voltage.
    double n = 1.0;           ///< Swing factor.
    double dnDb = 0.0;        ///< Its derivative with the effective body bias (1/V).
    double dnDd = 0.0;        ///< With the drain voltage (1/V).
    double vgsEff = 0.0;      ///< Gate voltage less the gate's depletion (V).
    double dvgsEffDvgs = 1.0; ///< Its derivative with vgs.
  };

  [[nodiscard]] COMPAT_ALWAYS_INLINE static Drive
  drive(double vgs, double vds, const MosfetBsim3Body& b, const MosfetBsim3Device& d) noexcept {
    Drive g;
    // Threshold: lowered by the drain voltage.
    g.vth = b.vth - b.dibl * vds;
    g.dvthDb = b.dvthDb - b.ddiblDb * vds;
    g.dvthDd = -b.dibl;

    // Subthreshold swing factor: one plus the depletion, coupling and
    // interface capacitances over the oxide's.
    const double COUPLING_CAP = b.couplingCap + d.cdscd * vds;
    const double CAP_RATIO = (b.depletionCap + COUPLING_CAP * b.theta0 + d.cit) * d.invCox;
    g.dnDb = (b.ddepletionCapDb + COUPLING_CAP * b.dtheta0Db + b.cdscbTheta) * d.invCox;
    g.dnDd = b.dnDd;
    if (CAP_RATIO >= -0.5) {
      g.n = 1.0 + CAP_RATIO;
    } else {
      double inv = 1.0 / (3.0 + 8.0 * CAP_RATIO);
      g.n = (1.0 + 3.0 * CAP_RATIO) * inv;
      inv *= inv;
      g.dnDb *= inv;
      g.dnDd *= inv;
    }

    // Polysilicon gate depletion: above flat band plus phi the gate loses
    // the voltage across its own depletion layer, at most 1.12 V.
    g.vgsEff = vgs;
    if (d.polyDepletion && (vgs > d.polyOnset)) {
      const double ROOT = std::sqrt(1.0 + 2.0 * (vgs - d.polyOnset) * d.invPolyScale);
      const double CHARGE_TERM = d.polyScale * (ROOT - 1.0);
      const double VPOLY = 0.5 * CHARGE_TERM * CHARGE_TERM * d.invPolyScale;
      const double ROOM = 1.12 - VPOLY - 0.05;
      const double ROOM_JOIN = std::sqrt(ROOM * ROOM + 0.224);
      const double LOST = 1.12 - 0.5 * (ROOM + ROOM_JOIN);
      g.vgsEff = vgs - LOST;
      g.dvgsEffDvgs = 1.0 - (0.5 - 0.5 / ROOT) * (1.0 + ROOM / ROOM_JOIN);
    }
    return g;
  }

  /// A doping concentration in 1/cm^3: a card value above the threshold is in
  /// 1/m^3.
  [[nodiscard]] static double perCubicCentimetre(double value, double above) noexcept {
    return value > above ? value * 1.0e-6 : value;
  }

  /// One plus a coefficient times the body bias, the factor of a
  /// characteristic length. Below one half it is continued by a rational
  /// form that stays positive.
  static void softBodyFactor(double coefficient, double vbseff, double& factor,
                             double& dfactor) noexcept {
    const double TERM = coefficient * vbseff;
    if (TERM >= -0.5) {
      factor = 1.0 + TERM;
      dfactor = coefficient;
    } else {
      const double INV = 1.0 / (3.0 + 8.0 * TERM);
      factor = (1.0 + 3.0 * TERM) * INV;
      dfactor = coefficient * INV * INV;
    }
  }

  /// The roll-off exp(arg) + 2 exp(2 arg) of a short channel, arg being
  /// `numerator` (minus half the channel length) over a characteristic
  /// length, and its derivative with the body bias through that length.
  static void rollOff(double numerator, double length, double dlength, double& theta,
                      double& dtheta) noexcept {
    const double INV = 1.0 / length;
    const double ARG = numerator * INV;
    if (ARG > -EXP_THRESHOLD) {
      const double E = std::exp(ARG);
      theta = E * (1.0 + 2.0 * E);
      const double DE = -ARG * INV * E * dlength;
      dtheta = (1.0 + 4.0 * E) * DE;
    } else {
      theta = MIN_EXP * (1.0 + 2.0 * MIN_EXP);
      dtheta = 0.0;
    }
  }

  /// A bulk junction: an ideal diode with gmin across it, continued as a
  /// straight line from the voltage `knee` at which it carries IJTH.
  static void junction(double v, double saturation, double nvtm, double knee, double atKnee,
                       double gmin, double& current, double& conductance) noexcept {
    if (saturation <= 0.0) {
      conductance = gmin;
      current = conductance * v;
    } else if (v < knee) {
      const double E = v == 0.0 ? 1.0 : std::exp(v / nvtm);
      conductance = saturation * E / nvtm + gmin;
      current = saturation * (E - 1.0) + gmin * v;
    } else {
      const double SLOPE = atKnee / nvtm;
      conductance = SLOPE + gmin;
      current = atKnee - saturation + SLOPE * (v - knee) + gmin * v;
    }
  }
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETBSIM3_HPP
