#ifndef APEX_BJTSPICEMODEL_HPP
#define APEX_BJTSPICEMODEL_HPP
/**
 * @file BjtSpiceModel.hpp
 * @brief The card of a SPICE bipolar transistor model.
 *
 * The parameters as data, apart from the model that evaluates them
 * (BjtSpice.hpp), for code that holds or passes cards without evaluating
 * devices.
 *
 * RT-safety: RT-safe (plain data).
 * Thread-safety: Safe (plain data).
 */

#include <optional>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief A bipolar transistor `.model` card: SPICE's parameter names, units
 *        and defaults.
 *
 * The transistor of SPICE's NPN and PNP models: the transport current with
 * its base-charge factor (the Early voltages and the knee currents), the
 * ideal and the leakage parts of the two base currents, the three ohmic
 * resistances with the base's fall under current, the depletion and
 * diffusion charge of the two junctions with the transit time's rise at high
 * current, and the temperature laws of the saturation and leakage currents,
 * the gains, the junction potentials and the junction capacitances.
 *
 * Not in the card, and so not modelled: the substrate junction and its
 * terminal (CJS, VJS, MJS, ISS, NS, SUBS), separate saturation currents for
 * the two junctions (IBE, IBC), the excess phase (PTF), the collector's
 * quasi-saturation (RCO, VO, GAMMA, QCO), the polynomial temperature
 * coefficients and the second sets of temperature laws (TLEV, TLEVC), the
 * areas of the base and the collector apart from the emitter's (AREAB,
 * AREAC), and noise.
 */
struct BjtSpiceModel {
  bool pnp = false; ///< PNP: every voltage and current of the NPN reversed.

  double is = 1e-16;         ///< IS: transport saturation current (A) of AREA = 1.
  double bf = 100.0;         ///< BF: ideal forward current gain.
  double nf = 1.0;           ///< NF: forward emission coefficient.
  std::optional<double> vaf; ///< VAF: forward Early voltage (V); empty or 0 = infinite.
  std::optional<double> ikf; ///< IKF: forward knee current (A) of AREA = 1; empty or 0 = none.
  std::optional<double> nkf; ///< NKF: exponent of the knee; 0.5 when empty, at most 1.
  double ise = 0.0;          ///< ISE: base-emitter leakage saturation current (A) of AREA = 1.
                             ///< Above 1e-4 it is a multiple of IS.
  double ne = 1.5;           ///< NE: base-emitter leakage emission coefficient.
  double br = 1.0;           ///< BR: ideal reverse current gain.
  double nr = 1.0;           ///< NR: reverse emission coefficient.
  std::optional<double> var; ///< VAR: reverse Early voltage (V); empty or 0 = infinite.
  std::optional<double> ikr; ///< IKR: reverse knee current (A) of AREA = 1; empty or 0 = none.
  double isc = 0.0;          ///< ISC: base-collector leakage saturation current (A) of
                             ///< AREA = 1. Above 1e-4 it is a multiple of IS.
  double nc = 2.0;           ///< NC: base-collector leakage emission coefficient.

  double rb = 0.0;           ///< RB: base resistance at no current (ohm) of AREA = 1; 0 = none.
  double irb = 0.0;          ///< IRB: base current at which the base resistance is halfway
                             ///< to RBM (A) of AREA = 1; 0 = the fall follows the base charge.
  std::optional<double> rbm; ///< RBM: least base resistance (ohm) of AREA = 1; RB when empty.
  double re = 0.0;           ///< RE: emitter resistance (ohm) of AREA = 1; 0 = none.
  double rc = 0.0;           ///< RC: collector resistance (ohm) of AREA = 1; 0 = none.

  double cje = 0.0;          ///< CJE: zero-bias base-emitter capacitance (F) of AREA = 1.
  double vje = 0.75;         ///< VJE: base-emitter junction potential (V).
  double mje = 0.33;         ///< MJE: base-emitter grading coefficient; above 0.999 it is
                             ///< taken as 0.999.
  double tf = 0.0;           ///< TF: ideal forward transit time (s).
  double xtf = 0.0;          ///< XTF: how far the transit time rises with bias.
  std::optional<double> vtf; ///< VTF: base-collector voltage scale of that rise (V); empty
                             ///< or 0 = no dependence.
  double itf = 0.0;          ///< ITF: current scale of that rise (A) of AREA = 1; 0 = none.
  double cjc = 0.0;          ///< CJC: zero-bias base-collector capacitance (F) of AREA = 1.
  double vjc = 0.75;         ///< VJC: base-collector junction potential (V).
  double mjc = 0.33;         ///< MJC: base-collector grading coefficient; above 0.999 it is
                             ///< taken as 0.999.
  double xcjc = 1.0;         ///< XCJC: fraction of CJC that is on the inner base; the rest
                             ///< is between the base terminal and the inner collector.
  double tr = 0.0;           ///< TR: ideal reverse transit time (s).
  double fc = 0.5;           ///< FC: fraction of a junction potential above which its
                             ///< depletion capacitance continues along a straight line;
                             ///< above 0.9999 it is taken as 0.9999.

  double xtb = 0.0;     ///< XTB: temperature exponent of the two gains.
  double eg = 1.11;     ///< EG: activation energy (eV).
  double xti = 3.0;     ///< XTI: temperature exponent of the saturation current.
  double tnom = 300.15; ///< TNOM: temperature the parameters were measured at (K).

  [[nodiscard]] bool operator==(const BjtSpiceModel&) const = default;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_BJTSPICEMODEL_HPP
