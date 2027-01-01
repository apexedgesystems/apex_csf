#ifndef APEX_MOSFETCHARGE_HPP
#define APEX_MOSFETCHARGE_HPP
/**
 * @file MosfetCharge.hpp
 * @brief The charge a SPICE LEVEL=2 or LEVEL=3 MOSFET stores: its gate's capacitances
 *        and its two bulk junctions' depletion charge.
 *
 * The two levels differ in their channel currents and share this part. What
 * a simulator does with it over a step in time is its own affair; here are
 * the capacitances and charges at one bias:
 *
 *   - gateCapacitancesAt(): the oxide capacitance divided between the source,
 *     the drain and the bulk by the device's state (Meyer's model);
 *   - depletionCharge(): the charge and the capacitance of a bulk junction;
 *   - the three overlap capacitances, fixed, in the prepared device.
 *
 * RT-safety: preparation, evaluation and the stamps are RT-safe (no allocations,
 *            pure math), with the sparse system's entries declared beforehand.
 *            declareMosfetGateEntries() may allocate.
 * Thread-safety: Safe (no shared state).
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetChargeModel.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace sim::electronics::devices::nonlinear {

/* ----------------------------- Prepared ----------------------------- */

/**
 * @brief One bulk junction's capacitance at zero bias and the terms of its forward
 *        continuation.
 *
 * Below the limit FC times the junction potential the charge follows the
 * depletion law of each part. Above it the capacitance is the straight line
 * that leaves the law at the limit with the law's value and slope, and the
 * charge is that line's integral: forwardCharge + v (forwardFarads + v
 * forwardSlope / 2).
 */
struct MosfetDepletionJunction {
  double bottom = 0.0;        ///< Bottom capacitance at zero bias (F).
  double sidewall = 0.0;      ///< Sidewall capacitance at zero bias (F).
  double forwardFarads = 0.0; ///< The line's value at zero volts (F).
  double forwardSlope = 0.0;  ///< The line's slope (F/V).
  double forwardCharge = 0.0; ///< What makes the charge continuous at the limit (C).
};

/// The charge-storage part of a prepared LEVEL=2 or LEVEL=3 device.
struct MosfetChargeDevice {
  double oxide = 0.0;             ///< Oxide capacitance of the whole channel (F).
  double gateSourceOverlap = 0.0; ///< Fixed capacitance from the gate to the source (F).
  double gateDrainOverlap = 0.0;  ///< Fixed capacitance from the gate to the drain (F).
  double gateBulkOverlap = 0.0;   ///< Fixed capacitance from the gate to the bulk (F).
  double potential = 0.8;         ///< Bulk junction potential at temperature (V).
  double limit = 0.4;             ///< FC times that: where the forward continuation starts (V).
  double mj = 0.5;                ///< Grading coefficient of the bottoms.
  double mjsw = 0.33;             ///< Grading coefficient of the sidewalls.
  MosfetDepletionJunction drain;  ///< The bulk-drain junction.
  MosfetDepletionJunction source; ///< The bulk-source junction.
  bool stores = false;            ///< Any of the capacitances above is not zero.
};

/// What a level's prepare() has worked out that the charge-storage part is prepared from.
struct MosfetChargeGeometry {
  double oxide = 0.0;              ///< Oxide capacitance of the whole channel (F).
  double overlapWidth = 0.0;       ///< Width the source and drain overlaps are of, times M (m).
  double overlapLength = 0.0;      ///< Length the bulk overlap is of, times M (m).
  double potential = 0.8;          ///< Bulk junction potential at the device temperature (V).
  double potentialAtNominal = 0.8; ///< The card's PB: the potential at TNOM (V).
  /// The junction potential with its temperature term at TNOM taken out and scaled to
  /// the reference temperature: what the potential at any temperature is found from.
  double potentialAtReference = 0.8;
  double tnom = 300.15; ///< Temperature the card's parameters were measured at (K).
};

/* ----------------------------- Results ----------------------------- */

/// A gate's capacitance over the channel at one bias, to each of the other terminals (F).
struct MosfetGateCapacitances {
  double toSource = 0.0;
  double toDrain = 0.0;
  double toBulk = 0.0;
};

/// A junction's stored charge and its capacitance, the charge's slope, at one voltage.
struct MosfetJunctionCharge {
  double coulombs = 0.0;
  double farads = 0.0;
};

/* ----------------------------- Preparation ----------------------------- */

namespace mosfet_charge_detail {

/// 27 degrees Celsius, the temperature the capacitances' drift is counted from (K).
inline constexpr double REFERENCE_KELVIN = 300.15;
/// Fraction of itself a junction capacitance gains with each kelvin.
inline constexpr double CAPACITANCE_PER_KELVIN = 4.0e-4;

/// One junction of a bottom and a sidewall capacitance at zero bias.
[[nodiscard]] inline MosfetDepletionJunction junctionOf(double bottom, double sidewall, double fc,
                                                        const MosfetChargeDevice& d) noexcept {
  // The depletion law of a part is C0 (1 - v / PB)^-M. At the limit v = FC PB its value
  // is C0 ARG^-M with ARG = 1 - FC, and its slope C0 M ARG^-M / (ARG PB). The line
  // through that point with that slope is, at zero volts,
  // C0 ARG^-M (1 - FC (1 + M)) / ARG.
  const double ARG = 1.0 - fc;
  const double BOTTOM_AT_LIMIT = bottom * std::pow(ARG, -d.mj);
  const double SIDEWALL_AT_LIMIT = sidewall * std::pow(ARG, -d.mjsw);
  MosfetDepletionJunction j;
  j.bottom = bottom;
  j.sidewall = sidewall;
  j.forwardFarads = BOTTOM_AT_LIMIT * (1.0 - fc * (1.0 + d.mj)) / ARG +
                    SIDEWALL_AT_LIMIT * (1.0 - fc * (1.0 + d.mjsw)) / ARG;
  j.forwardSlope = (BOTTOM_AT_LIMIT * d.mj + SIDEWALL_AT_LIMIT * d.mjsw) / (ARG * d.potential);
  // The depletion charge at the limit, less the line's integral up to it.
  j.forwardCharge =
      d.potential * (bottom * (1.0 - ARG * std::pow(ARG, -d.mj)) / (1.0 - d.mj) +
                     sidewall * (1.0 - ARG * std::pow(ARG, -d.mjsw)) / (1.0 - d.mjsw)) -
      0.5 * j.forwardSlope * d.limit * d.limit - d.limit * j.forwardFarads;
  return j;
}

} // namespace mosfet_charge_detail

/**
 * @brief Prepare the charge-storage part of a device from its card and instance.
 *
 * The overlaps are the card's capacitances per metre times the width or the
 * length. A junction's bottom capacitance is CBD (or CBS) when the card
 * gives it, and CJ times the junction's area when not; its sidewall is CJSW
 * times its perimeter; all times M. The capacitances are the card's at TNOM
 * and move with temperature as the junction potential does and by a fixed
 * fraction a kelvin.
 *
 * @return False when the parameters are no capacitances: one of them, an
 *         area or a perimeter negative or not a number; and, where a
 *         junction has a capacitance, MJ or MJSW outside 0 to 1 (at 1 the
 *         charge has no finite value), FC outside 0 to 1, or a junction
 *         potential that is not positive; and when a capacitance or a
 *         junction's term is not finite at the given size. @p out is then
 *         not written.
 * @note RT-safe.
 */
[[nodiscard]] inline bool prepareMosfetCharge(const MosfetChargeModel& card,
                                              const MosfetSpiceInstance& instance,
                                              const MosfetChargeGeometry& at,
                                              MosfetChargeDevice& out) noexcept {
  using mosfet_charge_detail::CAPACITANCE_PER_KELVIN;
  using mosfet_charge_detail::REFERENCE_KELVIN;
  const auto IS_AMOUNT = [](double value) { return value >= 0.0 && std::isfinite(value); };
  const auto IS_FRACTION = [](double value) { return value >= 0.0 && value < 1.0; };
  if (!IS_AMOUNT(card.cgso) || !IS_AMOUNT(card.cgdo) || !IS_AMOUNT(card.cgbo) ||
      !IS_AMOUNT(card.cbd.value_or(0.0)) || !IS_AMOUNT(card.cbs.value_or(0.0)) ||
      !IS_AMOUNT(card.cj) || !IS_AMOUNT(card.cjsw) || !IS_AMOUNT(instance.ad) ||
      !IS_AMOUNT(instance.as) || !IS_AMOUNT(instance.pd) || !IS_AMOUNT(instance.ps)) {
    return false;
  }
  MosfetChargeDevice d;
  d.oxide = at.oxide;
  d.gateSourceOverlap = card.cgso * at.overlapWidth;
  d.gateDrainOverlap = card.cgdo * at.overlapWidth;
  d.gateBulkOverlap = card.cgbo * at.overlapLength;
  d.stores = d.oxide > 0.0 || d.gateSourceOverlap > 0.0 || d.gateDrainOverlap > 0.0 ||
             d.gateBulkOverlap > 0.0;

  // The junctions' parameters count only where a junction has a capacitance.
  const double DRAIN_ZERO_BIAS = card.cbd.value_or(card.cj * instance.ad);
  const double SOURCE_ZERO_BIAS = card.cbs.value_or(card.cj * instance.as);
  if (DRAIN_ZERO_BIAS > 0.0 || SOURCE_ZERO_BIAS > 0.0 ||
      card.cjsw * (instance.pd + instance.ps) > 0.0) {
    if (!IS_FRACTION(card.mj) || !IS_FRACTION(card.mjsw) || !IS_FRACTION(card.fc) ||
        !(at.potential > 0.0) || !(at.potentialAtNominal > 0.0) ||
        !(at.potentialAtReference > 0.0)) {
      return false;
    }
    d.potential = at.potential;
    d.limit = card.fc * at.potential;
    d.mj = card.mj;
    d.mjsw = card.mjsw;

    // A capacitance moves from TNOM to the device temperature in two steps through the
    // reference temperature. Each step is 1 + M (4e-4 (T - 300.15) - (PB(T) - PB0) / PB0):
    // the fixed drift, less what the junction potential's own move takes off.
    const double PB0 = at.potentialAtReference;
    const auto DRIFT = [PB0](double grading, double kelvin, double potential) {
      return 1.0 + grading * (CAPACITANCE_PER_KELVIN * (kelvin - REFERENCE_KELVIN) -
                              (potential - PB0) / PB0);
    };
    const double BOTTOM = instance.m * DRIFT(card.mj, instance.temp, at.potential) /
                          DRIFT(card.mj, at.tnom, at.potentialAtNominal);
    const double SIDEWALL = instance.m * card.cjsw * DRIFT(card.mjsw, instance.temp, at.potential) /
                            DRIFT(card.mjsw, at.tnom, at.potentialAtNominal);
    d.drain = mosfet_charge_detail::junctionOf(DRAIN_ZERO_BIAS * BOTTOM, SIDEWALL * instance.pd,
                                               card.fc, d);
    d.source = mosfet_charge_detail::junctionOf(SOURCE_ZERO_BIAS * BOTTOM, SIDEWALL * instance.ps,
                                                card.fc, d);
    d.stores = true;
  }
  // The card's capacitances are multiplied by widths, lengths, areas,
  // perimeters and M.
  if (!MosfetSpicePhysics::allFinite(
          {d.oxide, d.gateSourceOverlap, d.gateDrainOverlap, d.gateBulkOverlap, d.potential,
           d.limit, d.drain.bottom, d.drain.sidewall, d.drain.forwardFarads, d.drain.forwardSlope,
           d.drain.forwardCharge, d.source.bottom, d.source.sidewall, d.source.forwardFarads,
           d.source.forwardSlope, d.source.forwardCharge})) {
    return false;
  }
  out = d;
  return true;
}

/* ----------------------------- Gate ----------------------------- */

/**
 * @brief The oxide capacitance divided between the source, the drain and the bulk by the
 *        device's state: Meyer's model, as SPICE has it.
 *
 * With the gate more than PHI below the turn-on voltage the gate faces the
 * bulk and all of the oxide capacitance is to it. Through that last PHI the
 * part to the bulk falls in a straight line to nothing at turn-on, and
 * through its upper half the part to the source rises in a straight line to
 * two thirds. Above turn-on a saturated channel hangs on the source: two
 * thirds to it and nothing to the drain. A channel that conducts from end
 * to end divides the two thirds between its ends by their drives, a half of
 * the whole to each when the drain is on the source.
 *
 * The voltages are those of an N-channel device with the drain end the
 * higher. The saturation voltage is taken as 25 mV at least.
 *
 * @param vgs Gate to source (V).
 * @param vgd Gate to drain (V).
 * @param von Turn-on voltage, of vgs (V).
 * @param vdsat Saturation voltage, of vds (V).
 * @param phi Surface potential (V).
 * @param oxide Oxide capacitance of the whole channel (F).
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetGateCapacitances meyerCapacitances(double vgs, double vgd, double von,
                                                              double vdsat, double phi,
                                                              double oxide) noexcept {
  static constexpr double LEAST_SATURATION_VOLTS = 0.025;
  const double DRIVE = vgs - von;
  if (DRIVE <= -phi) {
    return {0.0, 0.0, oxide};
  }
  if (DRIVE <= -0.5 * phi) {
    return {0.0, 0.0, -DRIVE * oxide / phi};
  }
  const double TO_BULK = DRIVE <= 0.0 ? -DRIVE * oxide / phi : 0.0;
  const double TO_CHANNEL =
      DRIVE <= 0.0 ? oxide * (2.0 / 3.0 + DRIVE / (0.75 * phi)) : oxide * (2.0 / 3.0);
  const double VDS = vgs - vgd;
  const double VDSAT = std::max(vdsat, LEAST_SATURATION_VOLTS);
  if (VDS >= VDSAT) {
    return {TO_CHANNEL, 0.0, TO_BULK};
  }
  const double BOTH = 2.0 * VDSAT - VDS;
  const double FAR = VDSAT - VDS;
  const double INV_BOTH2 = 1.0 / (BOTH * BOTH);
  return {TO_CHANNEL * (1.0 - FAR * FAR * INV_BOTH2),
          TO_CHANNEL * (1.0 - VDSAT * VDSAT * INV_BOTH2), TO_BULK};
}

/**
 * @brief Meyer's capacitances of a device at an operating point, to its source and drain
 *        terminals as they are written.
 *
 * @param at The device's operating point at the three voltages.
 * @param vd Drain terminal voltage (V).
 * @param vg Gate terminal voltage (V).
 * @param vs Source terminal voltage (V).
 * @param phi The prepared device's surface potential (V).
 * @param oxide Its oxide capacitance (F).
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetGateCapacitances gateCapacitancesAt(const MosfetOperatingPoint& at,
                                                               double vd, double vg, double vs,
                                                               double phi, double oxide) noexcept {
  const double VGS = at.sign * (vg - vs);
  const double VGD = at.sign * (vg - vd);
  if (!at.reversed) {
    return meyerCapacitances(VGS, VGD, at.channel.von, at.channel.vdsat, phi, oxide);
  }
  const MosfetGateCapacitances ACTING =
      meyerCapacitances(VGD, VGS, at.channel.von, at.channel.vdsat, phi, oxide);
  return {ACTING.toDrain, ACTING.toSource, ACTING.toBulk};
}

/* ----------------------------- Junctions ----------------------------- */

/**
 * @brief A bulk junction's depletion charge and capacitance at a voltage.
 *
 * Each part's capacitance is C0 (1 - v / PB)^-M and its charge that law's
 * integral from zero, PB C0 (1 - (1 - v / PB)^(1 - M)) / (1 - M). From the
 * limit FC PB upward the capacitance is the straight line the prepared
 * junction holds.
 *
 * @param v Junction voltage, bulk above the source or drain, of an N-channel device (V).
 * @param junction The prepared junction.
 * @param device The prepared charge-storage part it belongs to.
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetJunctionCharge
depletionCharge(double v, const MosfetDepletionJunction& junction,
                const MosfetChargeDevice& device) noexcept {
  if (junction.bottom == 0.0 && junction.sidewall == 0.0) {
    return {};
  }
  if (v >= device.limit) {
    return {junction.forwardCharge + v * (junction.forwardFarads + 0.5 * v * junction.forwardSlope),
            junction.forwardFarads + v * junction.forwardSlope};
  }
  const double ARG = 1.0 - v / device.potential;
  // A root is far cheaper than a power, and a half is the grading most cards have. A part
  // the junction does not have costs neither.
  const bool BOTTOM_ROOT = junction.bottom != 0.0 && device.mj == 0.5;
  const bool SIDEWALL_ROOT = junction.sidewall != 0.0 && device.mjsw == 0.5;
  const double ROOT = BOTTOM_ROOT || SIDEWALL_ROOT ? 1.0 / std::sqrt(ARG) : 0.0;
  const auto GRADED = [ARG, ROOT](double farads, bool root, double grading) {
    if (farads == 0.0) {
      return 0.0;
    }
    return root ? ROOT : std::pow(ARG, -grading);
  };
  const double BOTTOM = GRADED(junction.bottom, BOTTOM_ROOT, device.mj);
  const double SIDEWALL = GRADED(junction.sidewall, SIDEWALL_ROOT, device.mjsw);
  return {device.potential * (junction.bottom * (1.0 - ARG * BOTTOM) / (1.0 - device.mj) +
                              junction.sidewall * (1.0 - ARG * SIDEWALL) / (1.0 - device.mjsw)),
          junction.bottom * BOTTOM + junction.sidewall * SIDEWALL};
}

/* ----------------------------- A step in time ----------------------------- */

/// What a device's charge-storage part was at one solved time.
struct MosfetChargeState {
  double vd = 0.0;             ///< Drain terminal voltage (V).
  double vg = 0.0;             ///< Gate terminal voltage (V).
  double vs = 0.0;             ///< Source terminal voltage (V).
  double vb = 0.0;             ///< Bulk terminal voltage (V).
  MosfetGateCapacitances gate; ///< Meyer's capacitances there (F).
  double bulkDrain = 0.0;      ///< Depletion charge of the bulk-drain junction (C).
  double bulkSource = 0.0;     ///< Depletion charge of the bulk-source junction (C).
};

/**
 * @brief A device's charge-storage part at an operating point.
 * @param at The device's operating point at the four voltages.
 * @param phi The prepared device's surface potential (V).
 * @param device Its charge-storage part.
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetChargeState
mosfetChargeStateAt(const MosfetOperatingPoint& at, double vd, double vg, double vs, double vb,
                    double phi, const MosfetChargeDevice& device) noexcept {
  return {vd,
          vg,
          vs,
          vb,
          gateCapacitancesAt(at, vd, vg, vs, phi, device.oxide),
          depletionCharge(at.sign * (vb - vd), device.drain, device).coulombs,
          depletionCharge(at.sign * (vb - vs), device.source, device).coulombs};
}

/// The current a capacitance carries from its first terminal to its second at the end of a
/// step, linear in the voltage between them: siemens times that voltage, plus amperes.
struct MosfetChargeBranch {
  double siemens = 0.0;
  double amperes = 0.0;
};

/// The five capacitances of a device over one step.
struct MosfetChargeStep {
  MosfetChargeBranch gateSource;
  MosfetChargeBranch gateDrain;
  MosfetChargeBranch gateBulk;
  MosfetChargeBranch bulkDrain;
  MosfetChargeBranch bulkSource;
};

/**
 * @brief The currents a device's stored charge draws at the end of a step in time, by
 *        backward Euler: the charge that moved over the step, divided by the step.
 *
 * Through a gate capacitance the charge that moves is the capacitance times
 * the change of its voltage. The capacitance is the overlap and the mean of
 * Meyer's at the step's two ends, as SPICE takes it: at the end it is that
 * of the operating point in hand, with no slope of its own in the
 * linearization. A junction's charge is a function of its voltage, and its
 * branch is the linearization of that function at the voltage in hand, with
 * the junction's capacitance for the slope.
 *
 * @param last The charge-storage part at the step's start.
 * @param at The device's operating point at the four voltages, at the step's end.
 * @param phi The prepared device's surface potential (V).
 * @param device Its charge-storage part.
 * @param perSecond One over the step's length (1/s).
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetChargeStep mosfetChargeStep(const MosfetChargeState& last,
                                                       const MosfetOperatingPoint& at, double vd,
                                                       double vg, double vs, double vb, double phi,
                                                       const MosfetChargeDevice& device,
                                                       double perSecond) noexcept {
  const MosfetGateCapacitances NOW = gateCapacitancesAt(at, vd, vg, vs, phi, device.oxide);
  const auto GATE = [perSecond](double overlap, double lastFarads, double nowFarads,
                                double lastVolts) -> MosfetChargeBranch {
    const double SIEMENS = (overlap + 0.5 * (lastFarads + nowFarads)) * perSecond;
    return {SIEMENS, -SIEMENS * lastVolts};
  };
  const auto JUNCTION = [&at, &device, perSecond](const MosfetDepletionJunction& junction,
                                                  double volts,
                                                  double lastCoulombs) -> MosfetChargeBranch {
    const MosfetJunctionCharge NOW_HELD = depletionCharge(at.sign * volts, junction, device);
    const double SIEMENS = NOW_HELD.farads * perSecond;
    return {SIEMENS, at.sign * (NOW_HELD.coulombs - lastCoulombs) * perSecond - SIEMENS * volts};
  };
  return {GATE(device.gateSourceOverlap, last.gate.toSource, NOW.toSource, last.vg - last.vs),
          GATE(device.gateDrainOverlap, last.gate.toDrain, NOW.toDrain, last.vg - last.vd),
          GATE(device.gateBulkOverlap, last.gate.toBulk, NOW.toBulk, last.vg - last.vb),
          JUNCTION(device.drain, vb - vd, last.bulkDrain),
          JUNCTION(device.source, vb - vs, last.bulkSource)};
}

/* ----------------------------- A step by a rule ----------------------------- */

/// One value for each of a device's five capacitances.
struct MosfetChargeHeld {
  double gateSource = 0.0;
  double gateDrain = 0.0;
  double gateBulk = 0.0;
  double bulkDrain = 0.0;
  double bulkSource = 0.0;
};

/// What the step that arrived at a solved time leaves for an integration that reads
/// more of it than where it ended. At rest, nothing.
struct MosfetChargeCarried {
  MosfetChargeHeld moved;   ///< Charge the step moved through each, first terminal to second (C).
  MosfetChargeHeld amperes; ///< Current through each at the step's end, the same way (A).
};

/**
 * @brief How a step turns charges into currents.
 *
 * The current through a capacitance at a step's end is
 *
 *   now * dq - before * dq1 - current * i1
 *
 * with dq the charge the step moves through it, dq1 the charge the step
 * before moved and i1 the current at the step's start. For a step of h
 * seconds:
 *
 * | Integration                         | now  | before | current |
 * | ----------------------------------- | ---- | ------ | ------- |
 * | Backward Euler                      | 1/h  | 0      | 0       |
 * | Trapezoidal                         | 2/h  | 0      | 1       |
 * | Gear's second-order, weights a0, a2 | a0/h | a2/h   | 0       |
 *
 * Gear's weight of the charge at the step's start is a0 + a2, so in charges
 * moved it does not appear.
 */
struct MosfetChargeRule {
  double now = 0.0;     ///< Weight of the charge this step moves (1/s).
  double before = 0.0;  ///< Weight of the charge the step before moved (1/s).
  double current = 0.0; ///< Weight of the current at the step's start.
};

/**
 * @brief What a device's history puts into each capacitance's current at the end of a
 *        step by a rule: minus the rule's weights of the charge the step before moved and
 *        of the current at the step's start.
 *
 * It depends on the step's start and its rule alone, so one value serves every Newton
 * iterate of an attempt.
 * @param carried What the step that arrived at this step's start left.
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetChargeHeld mosfetChargeHistory(const MosfetChargeCarried& carried,
                                                          const MosfetChargeRule& rule) noexcept {
  const auto OF = [&rule](double moved, double amperes) {
    return -(rule.before * moved + rule.current * amperes);
  };
  return {OF(carried.moved.gateSource, carried.amperes.gateSource),
          OF(carried.moved.gateDrain, carried.amperes.gateDrain),
          OF(carried.moved.gateBulk, carried.amperes.gateBulk),
          OF(carried.moved.bulkDrain, carried.amperes.bulkDrain),
          OF(carried.moved.bulkSource, carried.amperes.bulkSource)};
}

/**
 * @brief The currents a device's stored charge draws at the end of a step by a rule:
 *        backward Euler's branches at the rule's weight of the charge the step moves,
 *        and the device's history added to each.
 *
 * @param now The rule's weight of the charge the step moves (1/s).
 * @param history mosfetChargeHistory() of the step's start by the rule.
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetChargeStep mosfetChargeStep(const MosfetChargeState& last,
                                                       const MosfetOperatingPoint& at, double vd,
                                                       double vg, double vs, double vb, double phi,
                                                       const MosfetChargeDevice& device, double now,
                                                       const MosfetChargeHeld& history) noexcept {
  MosfetChargeStep step = mosfetChargeStep(last, at, vd, vg, vs, vb, phi, device, now);
  step.gateSource.amperes += history.gateSource;
  step.gateDrain.amperes += history.gateDrain;
  step.gateBulk.amperes += history.gateBulk;
  step.bulkDrain.amperes += history.bulkDrain;
  step.bulkSource.amperes += history.bulkSource;
  return step;
}

/**
 * @brief Carry a device's charge-storage part on to the end of a step that was solved by
 *        a rule: where it ended, what it moved through each capacitance, and the current
 *        through each there.
 *
 * @param state The charge-storage part at the step's start; at its end on return.
 * @param carried What the step leaves for the next, on return.
 * @param at The device's operating point at the four voltages the step arrived at.
 * @param phi The prepared device's surface potential (V).
 * @param device Its charge-storage part.
 * @param now The weight the step was solved with (1/s).
 * @param history The history the step was solved with.
 * @note RT-safe.
 */
inline void mosfetChargeCarryOn(MosfetChargeState& state, MosfetChargeCarried& carried,
                                const MosfetOperatingPoint& at, double vd, double vg, double vs,
                                double vb, double phi, const MosfetChargeDevice& device, double now,
                                const MosfetChargeHeld& history) noexcept {
  const MosfetChargeState END = mosfetChargeStateAt(at, vd, vg, vs, vb, phi, device);
  const auto GATE = [](double overlap, double lastFarads, double endFarads, double volts) {
    return (overlap + 0.5 * (lastFarads + endFarads)) * volts;
  };
  carried.moved = {GATE(device.gateSourceOverlap, state.gate.toSource, END.gate.toSource,
                        (vg - vs) - (state.vg - state.vs)),
                   GATE(device.gateDrainOverlap, state.gate.toDrain, END.gate.toDrain,
                        (vg - vd) - (state.vg - state.vd)),
                   GATE(device.gateBulkOverlap, state.gate.toBulk, END.gate.toBulk,
                        (vg - vb) - (state.vg - state.vb)),
                   at.sign * (END.bulkDrain - state.bulkDrain),
                   at.sign * (END.bulkSource - state.bulkSource)};
  carried.amperes = {now * carried.moved.gateSource + history.gateSource,
                     now * carried.moved.gateDrain + history.gateDrain,
                     now * carried.moved.gateBulk + history.gateBulk,
                     now * carried.moved.bulkDrain + history.bulkDrain,
                     now * carried.moved.bulkSource + history.bulkSource};
  state = END;
}

/* ----------------------------- Stamping ----------------------------- */

/// The gate row of a device's matrix entries, by MosfetEntries::Column: what its stored
/// charge writes to beside the rows of MosfetEntries.
struct MosfetGateEntries {
  std::array<MnaSystemSparse::EntryId, 4> entry{};
};

/**
 * @brief Declare a device's gate row between four nets.
 * @note NOT RT-safe: may allocate. Changes the system's pattern.
 */
[[nodiscard]] inline MosfetGateEntries declareMosfetGateEntries(MnaSystemSparse& mna,
                                                                NetID drainNet, NetID gateNet,
                                                                NetID sourceNet, NetID bulkNet) {
  const std::array<NetID, 4> COLUMNS = {drainNet, gateNet, sourceNet, bulkNet};
  MosfetGateEntries entries;
  for (std::size_t column = 0; column < COLUMNS.size(); ++column) {
    entries.entry[column] = mna.declareEntry(gateNet, COLUMNS[column]);
  }
  return entries;
}

/// A folded stamp's gate row: where MosfetGateEntries points in a MosfetFoldedStamp.
[[nodiscard]] constexpr MosfetGateEntries foldedMosfetGateEntries() noexcept {
  MosfetGateEntries gate;
  for (std::size_t column = 0; column < 4; ++column) {
    gate.entry[column] =
        static_cast<MnaSystemSparse::EntryId>(MosfetFoldedStamp::GATE_ROW + column);
  }
  return gate;
}

/**
 * @brief Add a folded stamp to a sparse system through the device's declared entries.
 *
 * With terminals on one net, the sums of those terminals' rows and columns go to one
 * matrix entry, one after another. The stamps that write a folded stamp leave out
 * what such terminals make nothing of, so no two of its sums only cancel there.
 *
 * @param mna System the entries were declared in.
 * @param entries The device's entries, from declareMosfetEntries() for these nets.
 * @param gate Its gate row, from declareMosfetGateEntries() for these nets.
 * @param folded What the device adds at an iterate.
 * @note RT-safe.
 */
inline void stampMosfetFolded(MnaSystemSparse& mna, const MosfetEntries& entries,
                              const MosfetGateEntries& gate, NetID drainNet, NetID gateNet,
                              NetID sourceNet, NetID bulkNet,
                              const MosfetFoldedStamp& folded) noexcept {
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 4; ++column) {
      mna.addToEntry(entries.entry[row][column], folded.siemens[4 * row + column]);
    }
  }
  for (std::size_t column = 0; column < 4; ++column) {
    mna.addToEntry(gate.entry[column], folded.siemens[MosfetFoldedStamp::GATE_ROW + column]);
  }
  mna.addCurrentInto(drainNet, folded.amperes[MosfetFoldedStamp::DRAIN]);
  mna.addCurrentInto(gateNet, folded.amperes[MosfetFoldedStamp::GATE]);
  mna.addCurrentInto(sourceNet, folded.amperes[MosfetFoldedStamp::SOURCE]);
  mna.addCurrentInto(bulkNet, folded.amperes[MosfetFoldedStamp::BULK]);
}

/// The stamp of a step's branches, into a sparse system or a folded stamp, leaving out
/// a branch with both ends on one net.
/// @tparam Ties MosfetTies, or MosfetNoTies for a device on four nets of its own.
/// @note RT-safe.
template <typename System, typename Ties>
inline void stampMosfetChargeWith(System& mna, const MosfetEntries& entries,
                                  const MosfetGateEntries& gate, NetID drainNet, NetID gateNet,
                                  NetID sourceNet, NetID bulkNet, const MosfetChargeStep& step,
                                  Ties tied) noexcept {
  const auto& E = entries.entry;
  const auto& G = gate.entry;
  // From the gate to one of the other three terminals.
  const auto FROM_GATE = [&](const MosfetChargeBranch& branch, std::size_t row, std::size_t column,
                             NetID net) {
    if (tied.same(MosfetEntries::COLUMN_GATE, column)) {
      return;
    }
    mna.addToEntry(G[MosfetEntries::COLUMN_GATE], branch.siemens);
    mna.addToEntry(G[column], -branch.siemens);
    mna.addToEntry(E[row][MosfetEntries::COLUMN_GATE], -branch.siemens);
    mna.addToEntry(E[row][column], branch.siemens);
    mna.addCurrent(gateNet, net, -branch.amperes);
  };
  FROM_GATE(step.gateSource, MosfetEntries::ROW_SOURCE, MosfetEntries::COLUMN_SOURCE, sourceNet);
  FROM_GATE(step.gateDrain, MosfetEntries::ROW_DRAIN, MosfetEntries::COLUMN_DRAIN, drainNet);
  FROM_GATE(step.gateBulk, MosfetEntries::ROW_BULK, MosfetEntries::COLUMN_BULK, bulkNet);
  // From the bulk to a channel end.
  const auto FROM_BULK = [&](const MosfetChargeBranch& branch, std::size_t row, std::size_t column,
                             NetID net) {
    if (tied.same(MosfetEntries::COLUMN_BULK, column)) {
      return;
    }
    mna.addToEntry(E[MosfetEntries::ROW_BULK][MosfetEntries::COLUMN_BULK], branch.siemens);
    mna.addToEntry(E[MosfetEntries::ROW_BULK][column], -branch.siemens);
    mna.addToEntry(E[row][MosfetEntries::COLUMN_BULK], -branch.siemens);
    mna.addToEntry(E[row][column], branch.siemens);
    mna.addCurrent(bulkNet, net, -branch.amperes);
  };
  FROM_BULK(step.bulkDrain, MosfetEntries::ROW_DRAIN, MosfetEntries::COLUMN_DRAIN, drainNet);
  FROM_BULK(step.bulkSource, MosfetEntries::ROW_SOURCE, MosfetEntries::COLUMN_SOURCE, sourceNet);
}

/// The stamp of a step's branches with a device's ties. A device on four nets of its
/// own takes the stamp compiled without ties: the writes alone.
/// @note RT-safe.
template <typename System>
inline void stampMosfetChargeInto(System& mna, const MosfetEntries& entries,
                                  const MosfetGateEntries& gate, MosfetTies ties, NetID drainNet,
                                  NetID gateNet, NetID sourceNet, NetID bulkNet,
                                  const MosfetChargeStep& step) noexcept {
  if (ties.none()) {
    stampMosfetChargeWith(mna, entries, gate, drainNet, gateNet, sourceNet, bulkNet, step,
                          MosfetNoTies{});
  } else {
    stampMosfetChargeWith(mna, entries, gate, drainNet, gateNet, sourceNet, bulkNet, step, ties);
  }
}

/**
 * @brief Stamp a step's five capacitance branches into a sparse system through the
 *        device's declared entries.
 *
 * @param mna System the entries were declared in.
 * @param entries The device's entries, from declareMosfetEntries() for these nets.
 * @param gate Its gate row, from declareMosfetGateEntries() for these nets.
 * @param step The branches, from mosfetChargeStep().
 * @note RT-safe.
 */
inline void stampMosfetCharge(MnaSystemSparse& mna, const MosfetEntries& entries,
                              const MosfetGateEntries& gate, NetID drainNet, NetID gateNet,
                              NetID sourceNet, NetID bulkNet,
                              const MosfetChargeStep& step) noexcept {
  stampMosfetChargeInto(mna, entries, gate, entries.ties, drainNet, gateNet, sourceNet, bulkNet,
                        step);
}

/**
 * @brief Add a step's five capacitance branches to a folded stamp.
 * @param folded What the device adds at this iterate, so far.
 * @param ties The device's terminals on one net: its declared entries' `ties`.
 * @param step The branches, from mosfetChargeStep().
 * @note RT-safe.
 */
inline void stampMosfetCharge(MosfetFoldedStamp& folded, MosfetTies ties,
                              const MosfetChargeStep& step) noexcept {
  stampMosfetChargeInto(folded, MosfetFoldedStamp::entries(), foldedMosfetGateEntries(), ties,
                        MosfetFoldedStamp::DRAIN, MosfetFoldedStamp::GATE,
                        MosfetFoldedStamp::SOURCE, MosfetFoldedStamp::BULK, step);
}

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETCHARGE_HPP
