#ifndef APEX_JFETSPICEMODEL_HPP
#define APEX_JFETSPICEMODEL_HPP
/**
 * @file JfetSpiceModel.hpp
 * @brief The card of a SPICE junction field-effect transistor model.
 *
 * The parameters as data, apart from the model that evaluates them
 * (JfetSpice.hpp), for code that holds or passes cards without evaluating
 * devices.
 *
 * RT-safety: RT-safe (plain data).
 * Thread-safety: Safe (plain data).
 */

#include <optional>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief A `.model NJF` or `PJF` card: SPICE's parameter names, units and
 *        defaults.
 *
 * SPICE's junction field-effect transistor: the channel's square law with
 * its channel-length modulation and its doping-tail parameter, the two gate
 * junctions' currents and depletion charges, the drain and source
 * resistances, and the temperature laws of the threshold, the
 * transconductance, the gate junctions' saturation current, their potential
 * and their capacitances.
 *
 * Not in the card, and so not modelled: noise (KF, AF, NLEV, GDSNOI).
 */
struct JfetSpiceModel {
  bool pChannel = false;       ///< PJF when true, NJF otherwise.
  double vto = -2.0;           ///< VTO: threshold (pinch-off) voltage (V), negative for a device
                               ///< that conducts at zero gate voltage, of either polarity.
  double beta = 1e-4;          ///< BETA: transconductance parameter (A/V^2) of AREA = 1.
  double lambda = 0.0;         ///< LAMBDA: channel-length modulation (1/V).
  double b = 1.0;              ///< B: doping-tail parameter; 1 is the plain square law.
  double rd = 0.0;             ///< RD: drain resistance (ohm) of AREA = 1; 0 = none.
  double rs = 0.0;             ///< RS: source resistance (ohm) of AREA = 1; 0 = none.
  double is = 1e-14;           ///< IS: saturation current of each gate junction (A) of AREA = 1.
  double cgs = 0.0;            ///< CGS: zero-bias gate-source capacitance (F) of AREA = 1.
  double cgd = 0.0;            ///< CGD: zero-bias gate-drain capacitance (F) of AREA = 1.
  double pb = 1.0;             ///< PB: gate junction potential (V).
  double fc = 0.5;             ///< FC: fraction of PB above which a depletion capacitance
                               ///< continues along a straight line; above 0.95 it is taken as 0.95.
  double tcv = 0.0;            ///< TCV: fall of the threshold per kelvin (V/K).
  std::optional<double> vtotc; ///< VTOTC: rise of the threshold per kelvin (V/K); given,
                               ///< it stands in place of TCV.
  double bex = 0.0;            ///< BEX: temperature exponent of BETA.
  std::optional<double> betatce; ///< BETATCE: rise of BETA per kelvin, in percent
                                 ///< compounded; given, it stands in place of BEX.
  double eg = 1.11;              ///< EG: activation energy of the gate junctions (eV).
  std::optional<double> xti;     ///< XTI: temperature exponent of IS; empty = the
                                 ///< exponential in EG alone.
  double tnom = 300.15;          ///< TNOM: temperature the parameters were measured at (K).

  [[nodiscard]] bool operator==(const JfetSpiceModel&) const = default;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_JFETSPICEMODEL_HPP
