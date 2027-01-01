#ifndef APEX_MOSFETBSIM3CHARGE_HPP
#define APEX_MOSFETBSIM3CHARGE_HPP
/**
 * @file MosfetBsim3Charge.hpp
 * @brief A BSIM3 device's stored charge over a step in time: the currents into
 *        its terminals, and their stamp.
 *
 * MosfetBsim3::stored() gives the charge on the gate, bulk and drain
 * terminals at a set of terminal voltages, the source holding minus their
 * sum. Over a step the current into a terminal is the rate at which its
 * charge changes, by the integration's rule:
 *
 *   - mosfetBsim3ChargeStep(): the three currents at a step's end, linear in
 *     the four terminal voltages about the voltages in hand;
 *   - mosfetBsim3StoredAlong(): the charges those currents are of at other
 *     voltages, for a step that was solved without a new evaluation;
 *   - mosfetBsim3ChargeHistory(), mosfetBsim3ChargeCarryOn(): what an
 *     integration that reads more of a step than where it ended keeps;
 *   - stampMosfetBsim3Charge(): the currents in a sparse system.
 *
 * The charges are functions of the voltages, so what a step moves onto a
 * terminal is the difference of two of them and no charge is lost over a
 * cycle of the voltages.
 *
 * RT-safety: RT-safe (no allocations, pure math), the stamp into a sparse
 * system through entries declared beforehand.
 * Thread-safety: Safe (no shared state).
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetCharge.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetOperatingPoint.hpp"
#include "src/utilities/compatibility/inc/compat_attributes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace sim::electronics::devices::nonlinear {

/* ----------------------------- A step in time ----------------------------- */

/// One value for each of the three terminals whose charge the model gives.
struct MosfetBsim3Terminals {
  double gate = 0.0;
  double bulk = 0.0;
  double drain = 0.0;
};

/// What a device stored at one solved time, and the terminal voltages it was at.
struct MosfetBsim3ChargeState {
  double vd = 0.0;          ///< Drain terminal voltage (V).
  double vg = 0.0;          ///< Gate terminal voltage (V).
  double vs = 0.0;          ///< Source terminal voltage (V).
  double vb = 0.0;          ///< Bulk terminal voltage (V).
  MosfetBsim3Stored stored; ///< MosfetBsim3::stored() there.
};

/// What the step that arrived at a solved time leaves for an integration that reads
/// more of it than where it ended. At rest, nothing.
struct MosfetBsim3ChargeCarried {
  MosfetBsim3Terminals moved;   ///< Charge the step moved onto each terminal (C).
  MosfetBsim3Terminals amperes; ///< Current into each at the step's end (A).
};

/**
 * @brief The current into each of three terminals at the end of a step, linear in the
 *        four terminal voltages: siemens times the voltages, plus amperes.
 *
 * The source terminal carries minus the three's sum, and each current's
 * slope with the bulk voltage is minus its slopes with the other three, as a
 * current that depends on voltage differences alone has it.
 * mosfetBsim3ChargeStep() fills a step so, and the stamp of a device with
 * terminals on one net takes the bulk's column from the other three.
 */
struct MosfetBsim3ChargeStep {
  enum Terminal : std::size_t { GATE, BULK, DRAIN };

  /// [terminal][MosfetEntries::Column]: the current's slope with each voltage (S).
  std::array<std::array<double, 4>, 3> siemens{};
  std::array<double, 3> amperes{}; ///< [terminal]: the part that is constant (A).
};

/**
 * @brief What a device's history puts into each terminal's current at the end of a step
 *        by a rule: minus the rule's weights of the charge the step before moved and of
 *        the current at the step's start.
 *
 * It depends on the step's start and its rule alone, so one value serves every Newton
 * iterate of an attempt. By backward Euler it is nothing.
 * @param carried What the step that arrived at this step's start left.
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetBsim3Terminals
mosfetBsim3ChargeHistory(const MosfetBsim3ChargeCarried& carried,
                         const MosfetChargeRule& rule) noexcept {
  const auto OF = [&rule](double moved, double amperes) {
    return -(rule.before * moved + rule.current * amperes);
  };
  return {OF(carried.moved.gate, carried.amperes.gate),
          OF(carried.moved.bulk, carried.amperes.bulk),
          OF(carried.moved.drain, carried.amperes.drain)};
}

/**
 * @brief The currents a device's stored charge draws at the end of a step in time.
 *
 * The current into a terminal is the rule's weight of the charge the step
 * moves onto it, the charge at the voltages in hand less the charge at the
 * step's start, and the device's history. Its slopes are the model's
 * capacitances at that weight; with the bulk voltage a slope is minus the
 * other three's sum, as a charge that depends on voltage differences alone
 * has it.
 *
 * @param last What the device stored at the step's start.
 * @param now MosfetBsim3::stored() at the four voltages, at the step's end.
 * @param sign The prepared device's polarity: +1 N-channel, -1 P-channel.
 * @param weight The rule's weight of the charge the step moves (1/s): one over the
 *        step's length by backward Euler.
 * @param history mosfetBsim3ChargeHistory() of the step's start by the rule.
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetBsim3ChargeStep
mosfetBsim3ChargeStep(const MosfetBsim3Stored& last, const MosfetBsim3Stored& now, double vd,
                      double vg, double vs, double vb, double sign, double weight,
                      const MosfetBsim3Terminals& history) noexcept {
  MosfetBsim3ChargeStep step;
  const auto ROW = [&step, vd, vg, vs, vb, sign, weight](MosfetBsim3ChargeStep::Terminal terminal,
                                                         double coulombs, double lastCoulombs,
                                                         double withGate, double withDrain,
                                                         double withSource, double held) {
    std::array<double, 4>& slope = step.siemens[terminal];
    slope[MosfetEntries::COLUMN_DRAIN] = weight * withDrain;
    slope[MosfetEntries::COLUMN_GATE] = weight * withGate;
    slope[MosfetEntries::COLUMN_SOURCE] = weight * withSource;
    slope[MosfetEntries::COLUMN_BULK] = -weight * (withGate + withDrain + withSource);
    // The model's charges are an N-channel device's; a P-channel one holds their negative.
    const double AMPERES = sign * weight * (coulombs - lastCoulombs) + held;
    step.amperes[terminal] =
        AMPERES -
        (slope[MosfetEntries::COLUMN_DRAIN] * vd + slope[MosfetEntries::COLUMN_GATE] * vg +
         slope[MosfetEntries::COLUMN_SOURCE] * vs + slope[MosfetEntries::COLUMN_BULK] * vb);
  };
  ROW(MosfetBsim3ChargeStep::GATE, now.gate, last.gate, now.cgg, now.cgd, now.cgs, history.gate);
  ROW(MosfetBsim3ChargeStep::BULK, now.bulk, last.bulk, now.cbg, now.cbd, now.cbs, history.bulk);
  ROW(MosfetBsim3ChargeStep::DRAIN, now.drain, last.drain, now.cdg, now.cdd, now.cds,
      history.drain);
  return step;
}

/**
 * @brief What a device stores at four voltages by the straight line through what it
 *        stored at four others: the charges there and the capacitances' worth of the
 *        way between, with the capacitances as they were.
 *
 * mosfetBsim3ChargeStep()'s currents are of these charges at every voltage. A step
 * that was solved with currents linear from @p at has moved, at the voltages it
 * arrived at, the charge this gives there and not the model's own: taking this for
 * what the device stores at the step's end keeps every coulomb the step moved.
 *
 * @param at MosfetBsim3::stored() at the voltages the line goes through.
 * @param atVd, atVg, atVs, atVb Those voltages (V).
 * @param vd, vg, vs, vb The voltages the charges are wanted at (V).
 * @param sign The prepared device's polarity: +1 N-channel, -1 P-channel.
 * @note RT-safe.
 */
[[nodiscard]] inline MosfetBsim3Stored mosfetBsim3StoredAlong(const MosfetBsim3Stored& at,
                                                              double atVd, double atVg, double atVs,
                                                              double atVb, double vd, double vg,
                                                              double vs, double vb,
                                                              double sign) noexcept {
  // A charge depends on the three voltages above the bulk, and the model's charges are an
  // N-channel device's.
  const double GATE = sign * ((vg - vb) - (atVg - atVb));
  const double DRAIN = sign * ((vd - vb) - (atVd - atVb));
  const double SOURCE = sign * ((vs - vb) - (atVs - atVb));
  MosfetBsim3Stored along = at;
  along.gate += at.cgg * GATE + at.cgd * DRAIN + at.cgs * SOURCE;
  along.bulk += at.cbg * GATE + at.cbd * DRAIN + at.cbs * SOURCE;
  along.drain += at.cdg * GATE + at.cdd * DRAIN + at.cds * SOURCE;
  return along;
}

/**
 * @brief Carry a device's stored charge on to the end of a step that was solved by a
 *        rule: where it ended, what it moved onto each terminal, and the current into
 *        each there.
 *
 * @param state What the device stored at the step's start; at its end on return.
 * @param carried What the step leaves for the next, on return.
 * @param end MosfetBsim3::stored() at the four voltages the step arrived at.
 * @param sign The prepared device's polarity.
 * @param weight The weight the step was solved with (1/s).
 * @param history The history the step was solved with.
 * @note RT-safe.
 */
inline void mosfetBsim3ChargeCarryOn(MosfetBsim3ChargeState& state,
                                     MosfetBsim3ChargeCarried& carried,
                                     const MosfetBsim3Stored& end, double vd, double vg, double vs,
                                     double vb, double sign, double weight,
                                     const MosfetBsim3Terminals& history) noexcept {
  carried.moved = {sign * (end.gate - state.stored.gate), sign * (end.bulk - state.stored.bulk),
                   sign * (end.drain - state.stored.drain)};
  carried.amperes = {weight * carried.moved.gate + history.gate,
                     weight * carried.moved.bulk + history.bulk,
                     weight * carried.moved.drain + history.drain};
  state = {vd, vg, vs, vb, end};
}

/* ----------------------------- Stamping ----------------------------- */

/// The stamp of a step's terminal currents for a device on four nets of its own, into a
/// sparse system or a folded stamp.
/// @note RT-safe.
template <typename System>
COMPAT_ALWAYS_INLINE void stampMosfetBsim3ChargeApart(System& mna, const MosfetEntries& entries,
                                                      const MosfetGateEntries& gate, NetID drainNet,
                                                      NetID gateNet, NetID sourceNet, NetID bulkNet,
                                                      const MosfetBsim3ChargeStep& step) noexcept {
  const auto& E = entries.entry;
  const std::array<double, 4>& ofGate = step.siemens[MosfetBsim3ChargeStep::GATE];
  const std::array<double, 4>& ofBulk = step.siemens[MosfetBsim3ChargeStep::BULK];
  const std::array<double, 4>& ofDrain = step.siemens[MosfetBsim3ChargeStep::DRAIN];
  for (std::size_t column = 0; column < 4; ++column) {
    mna.addToEntry(gate.entry[column], ofGate[column]);
    mna.addToEntry(E[MosfetEntries::ROW_BULK][column], ofBulk[column]);
    mna.addToEntry(E[MosfetEntries::ROW_DRAIN][column], ofDrain[column]);
    mna.addToEntry(E[MosfetEntries::ROW_SOURCE][column],
                   -(ofGate[column] + ofBulk[column] + ofDrain[column]));
  }
  // A terminal's constant current leaves its net and arrives at the source's.
  mna.addCurrent(gateNet, sourceNet, -step.amperes[MosfetBsim3ChargeStep::GATE]);
  mna.addCurrent(bulkNet, sourceNet, -step.amperes[MosfetBsim3ChargeStep::BULK]);
  mna.addCurrent(drainNet, sourceNet, -step.amperes[MosfetBsim3ChargeStep::DRAIN]);
}

/// The stamp of a step's terminal currents for a device whose bulk is on its source's net
/// and whose drain and gate are on nets of their own: the gate's row and the drain's by
/// the three nets, and the row of the net the source and the bulk are on, which is minus
/// those two.
/// @note RT-safe.
template <typename System>
COMPAT_ALWAYS_INLINE void
stampMosfetBsim3ChargeBulkOnSource(System& mna, const MosfetEntries& entries,
                                   const MosfetGateEntries& gate, NetID drainNet, NetID gateNet,
                                   NetID sourceNet, const MosfetBsim3ChargeStep& step) noexcept {
  constexpr std::size_t DRAIN = MosfetEntries::COLUMN_DRAIN;
  constexpr std::size_t GATE = MosfetEntries::COLUMN_GATE;
  constexpr std::size_t SOURCE = MosfetEntries::COLUMN_SOURCE;
  const auto& E = entries.entry;
  const std::array<double, 4>& ofGate = step.siemens[MosfetBsim3ChargeStep::GATE];
  const std::array<double, 4>& ofDrain = step.siemens[MosfetBsim3ChargeStep::DRAIN];
  // A row's slope with the voltage of the net the source and the bulk are on is minus
  // its slopes with the other two.
  const double GATES = ofGate[DRAIN] + ofGate[GATE];
  const double DRAINS = ofDrain[DRAIN] + ofDrain[GATE];
  mna.addToEntry(gate.entry[DRAIN], ofGate[DRAIN]);
  mna.addToEntry(gate.entry[GATE], ofGate[GATE]);
  mna.addToEntry(gate.entry[SOURCE], -GATES);
  mna.addToEntry(E[MosfetEntries::ROW_DRAIN][DRAIN], ofDrain[DRAIN]);
  mna.addToEntry(E[MosfetEntries::ROW_DRAIN][GATE], ofDrain[GATE]);
  mna.addToEntry(E[MosfetEntries::ROW_DRAIN][SOURCE], -DRAINS);
  mna.addToEntry(E[MosfetEntries::ROW_SOURCE][DRAIN], -(ofGate[DRAIN] + ofDrain[DRAIN]));
  mna.addToEntry(E[MosfetEntries::ROW_SOURCE][GATE], -(ofGate[GATE] + ofDrain[GATE]));
  mna.addToEntry(E[MosfetEntries::ROW_SOURCE][SOURCE], GATES + DRAINS);
  mna.addCurrent(gateNet, sourceNet, -step.amperes[MosfetBsim3ChargeStep::GATE]);
  mna.addCurrent(drainNet, sourceNet, -step.amperes[MosfetBsim3ChargeStep::DRAIN]);
}

/**
 * @brief The stamp of a step's terminal currents for a device with terminals on one
 *        net: one value for each pair of the device's nets, and one current for each
 *        net the source is not on.
 *
 * Terminals on one net share a row and a column of the system. The step's
 * rows are summed by net and its columns by net, and each sum is added
 * once, at the entry of the first terminal on the net. The sums leave out
 * the rows of the terminals on the source's net and the columns of those on
 * the bulk's, because those two are by definition minus the rest: the
 * source's row is minus the other three's sum, so the row of the net the
 * source is on is minus the rows of the other nets; and a step's slope with
 * the bulk voltage is minus the other three's sum, so the column of the net
 * the bulk is on is minus the columns of the other nets. Nothing is added
 * only to be taken away again: a device with all four terminals on one net
 * adds nothing, and a current between two terminals on one net adds nothing
 * to it.
 *
 * @note RT-safe.
 */
template <typename System>
inline void stampMosfetBsim3ChargeTied(System& mna, const MosfetEntries& entries,
                                       const MosfetGateEntries& gate, MosfetTies ties,
                                       NetID drainNet, NetID gateNet, NetID sourceNet,
                                       NetID bulkNet, const MosfetBsim3ChargeStep& step) noexcept {
  constexpr std::size_t TERMINALS = 4;
  // The three terminals a step holds a row for, by MosfetEntries::Column, and the three
  // voltages its slopes are independent in.
  constexpr std::array<std::size_t, 3> ROW_TERMINAL = {
      MosfetEntries::COLUMN_GATE, MosfetEntries::COLUMN_BULK, MosfetEntries::COLUMN_DRAIN};
  constexpr std::array<std::size_t, 3> FREE_COLUMN = {
      MosfetEntries::COLUMN_DRAIN, MosfetEntries::COLUMN_GATE, MosfetEntries::COLUMN_SOURCE};
  const std::array<NetID, TERMINALS> NET = {drainNet, gateNet, sourceNet, bulkNet};
  // Each terminal's row of entries, by MosfetEntries::Column.
  const std::array<const std::array<MnaSystemSparse::EntryId, 4>*, TERMINALS> ROW = {
      &entries.entry[MosfetEntries::ROW_DRAIN], &gate.entry,
      &entries.entry[MosfetEntries::ROW_SOURCE], &entries.entry[MosfetEntries::ROW_BULK]};

  // The first terminal on each terminal's net: a net goes by it.
  std::array<std::size_t, TERMINALS> first{};
  for (std::size_t t = 0; t < TERMINALS; ++t) {
    first[t] = t;
    for (std::size_t u = 0; u < t; ++u) {
      if (ties.same(u, t)) {
        first[t] = u;
        break;
      }
    }
  }
  const std::size_t OF_SOURCE = first[MosfetEntries::COLUMN_SOURCE];
  const std::size_t OF_BULK = first[MosfetEntries::COLUMN_BULK];

  // The rows by net and in each the columns by net, without the source's net among the
  // rows and the bulk's among the columns.
  std::array<std::array<double, TERMINALS>, TERMINALS> sum{};
  std::array<double, TERMINALS> amperes{};
  for (std::size_t k = 0; k < ROW_TERMINAL.size(); ++k) {
    const std::size_t NET_OF_ROW = first[ROW_TERMINAL[k]];
    if (NET_OF_ROW == OF_SOURCE) {
      continue;
    }
    amperes[NET_OF_ROW] += step.amperes[k];
    for (const std::size_t COLUMN : FREE_COLUMN) {
      const std::size_t NET_OF_COLUMN = first[COLUMN];
      if (NET_OF_COLUMN != OF_BULK) {
        sum[NET_OF_ROW][NET_OF_COLUMN] += step.siemens[k][COLUMN];
      }
    }
  }

  // Each sum once, and with it what it takes from the bulk's column and the source's row.
  std::array<double, TERMINALS> ofSource{};
  double corner = 0.0;
  for (std::size_t net = 0; net < TERMINALS; ++net) {
    if (first[net] != net || net == OF_SOURCE) {
      continue;
    }
    double ofBulk = 0.0;
    for (std::size_t other = 0; other < TERMINALS; ++other) {
      if (first[other] != other || other == OF_BULK) {
        continue;
      }
      mna.addToEntry((*ROW[net])[other], sum[net][other]);
      ofBulk -= sum[net][other];
      ofSource[other] -= sum[net][other];
    }
    mna.addToEntry((*ROW[net])[OF_BULK], ofBulk);
    corner -= ofBulk;
    // What the net's terminals take in leaves it and arrives at the source's.
    mna.addCurrent(NET[net], sourceNet, -amperes[net]);
  }
  for (std::size_t other = 0; other < TERMINALS; ++other) {
    if (first[other] != other || other == OF_BULK) {
      continue;
    }
    mna.addToEntry((*ROW[OF_SOURCE])[other], ofSource[other]);
  }
  mna.addToEntry((*ROW[OF_SOURCE])[OF_BULK], corner);
}

/// The ties of a device whose bulk is on its source's net and that has no other two
/// terminals on one net.
inline constexpr std::uint8_t MOSFET_BSIM3_BULK_ON_SOURCE =
    MosfetTies::bit(MosfetEntries::COLUMN_SOURCE, MosfetEntries::COLUMN_BULK);

/// The stamp of a step's terminal currents by the device's ties: the body for four
/// nets, the one for a bulk on the source, or the one for any other terminals on one
/// net.
/// @note RT-safe.
template <typename System>
COMPAT_ALWAYS_INLINE void
stampMosfetBsim3ChargeInto(System& mna, const MosfetEntries& entries, const MosfetGateEntries& gate,
                           MosfetTies ties, NetID drainNet, NetID gateNet, NetID sourceNet,
                           NetID bulkNet, const MosfetBsim3ChargeStep& step) noexcept {
  if (ties.none()) {
    stampMosfetBsim3ChargeApart(mna, entries, gate, drainNet, gateNet, sourceNet, bulkNet, step);
  } else if (ties.pairs == MOSFET_BSIM3_BULK_ON_SOURCE) {
    stampMosfetBsim3ChargeBulkOnSource(mna, entries, gate, drainNet, gateNet, sourceNet, step);
  } else {
    stampMosfetBsim3ChargeTied(mna, entries, gate, ties, drainNet, gateNet, sourceNet, bulkNet,
                               step);
  }
}

/**
 * @brief Stamp a step's terminal currents into a sparse system through the device's
 *        declared entries.
 *
 * Each of the three terminals' rows takes its current; the source's row
 * takes minus their sum, so what enters the device leaves it. A device with
 * terminals on one net (the entries' `ties`) adds one value for each pair of
 * its nets, summed before it is added, and nothing for a current between
 * terminals on one net.
 *
 * @param mna System the entries were declared in.
 * @param entries The device's entries, from declareMosfetEntries() for these nets.
 * @param gate Its gate row, from declareMosfetGateEntries() for these nets.
 * @param step The currents, from mosfetBsim3ChargeStep().
 * @note RT-safe.
 */
inline void stampMosfetBsim3Charge(MnaSystemSparse& mna, const MosfetEntries& entries,
                                   const MosfetGateEntries& gate, NetID drainNet, NetID gateNet,
                                   NetID sourceNet, NetID bulkNet,
                                   const MosfetBsim3ChargeStep& step) noexcept {
  stampMosfetBsim3ChargeInto(mna, entries, gate, entries.ties, drainNet, gateNet, sourceNet,
                             bulkNet, step);
}

/**
 * @brief Add a step's terminal currents to a folded stamp.
 * @param folded What the device adds at this iterate, so far.
 * @param ties The device's terminals on one net: its declared entries' `ties`.
 * @param step The currents, from mosfetBsim3ChargeStep().
 * @note RT-safe.
 */
COMPAT_ALWAYS_INLINE void stampMosfetBsim3Charge(MosfetFoldedStamp& folded, MosfetTies ties,
                                                 const MosfetBsim3ChargeStep& step) noexcept {
  constexpr MosfetEntries ENTRIES = MosfetFoldedStamp::entries();
  constexpr MosfetGateEntries GATE_ROW = foldedMosfetGateEntries();
  if (ties.none()) {
    stampMosfetBsim3ChargeApart(folded, ENTRIES, GATE_ROW, MosfetFoldedStamp::DRAIN,
                                MosfetFoldedStamp::GATE, MosfetFoldedStamp::SOURCE,
                                MosfetFoldedStamp::BULK, step);
  } else if (ties.pairs == MOSFET_BSIM3_BULK_ON_SOURCE) {
    stampMosfetBsim3ChargeBulkOnSource(folded, ENTRIES, GATE_ROW, MosfetFoldedStamp::DRAIN,
                                       MosfetFoldedStamp::GATE, MosfetFoldedStamp::SOURCE, step);
  } else {
    // The general body is a call, and a stamp handed to a call lives in memory. It
    // writes one of its own, added here, so that the caller's stamp stays in registers
    // on the two paths above.
    MosfetFoldedStamp byNets;
    stampMosfetBsim3ChargeTied(byNets, ENTRIES, GATE_ROW, ties, MosfetFoldedStamp::DRAIN,
                               MosfetFoldedStamp::GATE, MosfetFoldedStamp::SOURCE,
                               MosfetFoldedStamp::BULK, step);
    for (std::size_t entry = 0; entry < folded.siemens.size(); ++entry) {
      folded.siemens[entry] += byNets.siemens[entry];
    }
    for (std::size_t net = 0; net < folded.amperes.size(); ++net) {
      folded.amperes[net] += byNets.amperes[net];
    }
  }
}

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETBSIM3CHARGE_HPP
