#ifndef APEX_DIODESPICEMODEL_HPP
#define APEX_DIODESPICEMODEL_HPP
/**
 * @file DiodeSpiceModel.hpp
 * @brief The card of a SPICE diode model.
 *
 * The parameters as data, apart from the model that evaluates them
 * (DiodeSpice.hpp), for code that holds or passes cards without evaluating
 * devices.
 *
 * RT-safety: RT-safe (plain data).
 * Thread-safety: Safe (plain data).
 */

#include <optional>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief A diode `.model` card: SPICE's parameter names, units and defaults.
 *
 * The junction of SPICE's diode: its forward, reverse and breakdown
 * currents, the knee currents of high injection, the series resistance, the
 * depletion and diffusion charge, and the temperature laws of the saturation
 * current, the junction potential and the junction capacitance.
 *
 * Not in the card, and so not modelled: the sidewall junction (JSW, CJSW and
 * their kin), the tunnel and recombination currents (JTUN, ISR), the
 * temperature coefficients of BV, RS, M and TT, the second set of
 * temperature laws (TLEV, TLEVC), self-heating, and the metal and
 * polysilicon capacitors of LEVEL=3.
 */
struct DiodeSpiceModel {
  double is = 1e-14;         ///< IS: saturation current (A) of a device of AREA = 1; below
                             ///< 1e-28 it is taken as 1e-28.
  double n = 1.0;            ///< N: emission coefficient.
  double rs = 0.0;           ///< RS: series resistance (ohm) of a device of AREA = 1; 0 = none.
  std::optional<double> bv;  ///< BV: reverse breakdown voltage (V), a magnitude; empty = none.
  double ibv = 1e-3;         ///< IBV: reverse current at the breakdown voltage (A).
  std::optional<double> nbv; ///< NBV: breakdown emission coefficient; N when empty.
  std::optional<double> ikf; ///< IKF: forward knee current (A) of AREA = 1; empty = no knee.
  std::optional<double> ikr; ///< IKR: reverse knee current (A) of AREA = 1; empty = no knee.
  double cjo = 0.0;          ///< CJO: zero-bias junction capacitance (F) of AREA = 1.
  double vj = 1.0;           ///< VJ: junction potential (V).
  double m = 0.5;            ///< M: grading coefficient; above 0.9 it is taken as 0.9.
  double fc = 0.5;           ///< FC: fraction of VJ above which the depletion capacitance
                             ///< continues along a straight line.
  double tt = 0.0;           ///< TT: transit time (s).
  double eg = 1.11;          ///< EG: activation energy (eV).
  double xti = 3.0;          ///< XTI: temperature exponent of the saturation current.
  double tnom = 300.15;      ///< TNOM: temperature the parameters were measured at (K).

  [[nodiscard]] bool operator==(const DiodeSpiceModel&) const = default;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_DIODESPICEMODEL_HPP
