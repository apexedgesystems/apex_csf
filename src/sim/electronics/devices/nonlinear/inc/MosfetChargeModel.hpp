#ifndef APEX_MOSFETCHARGEMODEL_HPP
#define APEX_MOSFETCHARGEMODEL_HPP
/**
 * @file MosfetChargeModel.hpp
 * @brief The charge-storage parameters of a SPICE LEVEL=2 or LEVEL=3 MOSFET card.
 *
 * The parameters as data, apart from the code that evaluates them
 * (MosfetCharge.hpp), for code that holds or passes cards without
 * evaluating devices.
 *
 * RT-safety: RT-safe (plain data).
 * Thread-safety: Safe (plain data).
 */

#include <optional>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief What a LEVEL=2 or LEVEL=3 `.model` card says of the charge a device stores:
 *        SPICE's parameter names, units and defaults.
 *
 * Three kinds of capacitance come of it. The gate's capacitance over the
 * channel is the oxide's (from the card's TOX and the channel's area) and
 * needs no parameter here. The gate's overlap of the source, the drain and
 * the bulk is a fixed capacitance each. Each bulk junction has a depletion
 * capacitance that falls as the junction is reversed: a bottom part of an
 * area and a sidewall part of a perimeter.
 */
struct MosfetChargeModel {
  double cgso = 0.0; ///< CGSO: gate-source overlap capacitance per metre of width (F/m).
  double cgdo = 0.0; ///< CGDO: gate-drain overlap capacitance per metre of width (F/m).
  double cgbo = 0.0; ///< CGBO: gate-bulk overlap capacitance per metre of length (F/m).

  std::optional<double> cbd; ///< CBD: bulk-drain bottom capacitance at zero bias (F); empty
                             ///< takes CJ times the drain's area.
  std::optional<double> cbs; ///< CBS: the same for the bulk-source junction (F).
  double cj = 0.0;           ///< CJ: bottom capacitance at zero bias per area (F/m^2).
  double cjsw = 0.0;         ///< CJSW: sidewall capacitance at zero bias per metre of
                             ///< perimeter (F/m).
  double mj = 0.5;           ///< MJ: grading coefficient of the bottom.
  double mjsw = 0.33;        ///< MJSW: grading coefficient of the sidewall.
  double fc = 0.5;           ///< FC: the fraction of the junction potential a forward
                             ///< junction's capacitance follows its depletion law up to.

  [[nodiscard]] bool operator==(const MosfetChargeModel&) const = default;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETCHARGEMODEL_HPP
