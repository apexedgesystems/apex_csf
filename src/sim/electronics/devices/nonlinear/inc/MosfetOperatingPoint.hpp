#ifndef APEX_MOSFETOPERATINGPOINT_HPP
#define APEX_MOSFETOPERATINGPOINT_HPP
/**
 * @file MosfetOperatingPoint.hpp
 * @brief What the SPICE-level MOSFET models share: a device's operating
 *        point, its stamp, and the constants and temperature laws of the
 *        levels.
 *
 * A model of a level computes a `MosfetOperatingPoint` from four terminal
 * voltages. The point is the same shape for every level: the channel between
 * its acting drain and source, the two bulk junctions, and the substrate
 * current of a model that has one. One stamp writes any of them into an MNA
 * system: by net into a dense system, through entries declared once into a
 * sparse one.
 *
 * RT-safety: the stamps are RT-safe, with the sparse system's entries declared
 *            beforehand. declareMosfetEntries() may allocate.
 * Thread-safety: Safe (stateless, pure functions).
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/Junction.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace sim::electronics::devices::nonlinear {

using algorithms::mna::MnaSystem;
using algorithms::mna::MnaSystemSparse;
using algorithms::mna::NetID;

/// One transistor of a model: the instance parameters the SPICE levels share,
/// with SPICE's defaults.
struct MosfetSpiceInstance {
  double w = 1e-4;      ///< W: channel width (m).
  double l = 1e-4;      ///< L: drawn channel length (m).
  double m = 1.0;       ///< M: number of devices in parallel.
  double ad = 0.0;      ///< AD: drain diffusion area (m^2).
  double as = 0.0;      ///< AS: source diffusion area (m^2).
  double pd = 0.0;      ///< PD: drain diffusion perimeter (m).
  double ps = 0.0;      ///< PS: source diffusion perimeter (m).
  double temp = 300.15; ///< Device temperature (K).
};

/// The channel at one bias, in the frame where the drain end is the higher one.
struct MosfetChannelPoint {
  double id = 0.0;    ///< Current from the drain end to the source end (A), not negative.
  double gm = 0.0;    ///< d id / d vgs (S).
  double gds = 0.0;   ///< d id / d vds (S).
  double gmbs = 0.0;  ///< d id / d vbs (S).
  double von = 0.0;   ///< Turn-on voltage (V).
  double vdsat = 0.0; ///< Saturation voltage (V).

  /// Substrate current (A): carriers made by impact ionization at the drain
  /// end, flowing from that end to the bulk. Zero, with its derivatives, in a
  /// model that has none.
  double isub = 0.0;
  double gsubGate = 0.0;  ///< d isub / d vgs (S).
  double gsubDrain = 0.0; ///< d isub / d vds (S).
  double gsubBulk = 0.0;  ///< d isub / d vbs (S).
};

/// A device at its terminal voltages. Currents and voltages are of an
/// N-channel device: for a P-channel one every voltage was negated going in.
struct MosfetOperatingPoint {
  MosfetChannelPoint channel; ///< The channel, between its acting drain and source.
  bool reversed = false;      ///< The source terminal acts as the drain.
  double ibs = 0.0;           ///< Bulk-source junction current, bulk to source (A).
  double gbs = 0.0;           ///< Its conductance (S).
  double ibd = 0.0;           ///< Bulk-drain junction current, bulk to drain (A).
  double gbd = 0.0;           ///< Its conductance (S).
  double sign = 1.0;          ///< +1 N-channel, -1 P-channel.

  /// Current into the drain terminal of the device as built (A): the
  /// channel's, with the substrate current when the drain is the acting
  /// drain, less what the bulk-drain junction delivers to the drain.
  [[nodiscard]] double drainCurrent() const noexcept {
    return sign * ((reversed ? -channel.id : channel.id + channel.isub) - ibd);
  }

  /// Current into the bulk terminal of the device as built (A): the two
  /// junctions', less the substrate current the bulk collects.
  [[nodiscard]] double bulkCurrent() const noexcept { return sign * (ibs + ibd - channel.isub); }
};

/**
 * @brief Stamp a device's linearization at the voltages it was evaluated at.
 *
 * Writes the channel's three conductances between its acting ends, the two
 * junction conductances, the substrate current's three where there is one,
 * and the constant currents that make the stamped device carry the model's
 * currents at the linearization point.
 *
 * Terminals may share a net. A branch whose two ends are one net carries
 * nothing and a term controlled by the voltage between two terminals on one
 * net is zero: neither is written, so the device adds to the system what it
 * carries and never a pair of values that only cancel.
 *
 * @param mna System to stamp into.
 * @param drainNet Drain net.
 * @param gateNet Gate net.
 * @param sourceNet Source net.
 * @param bulkNet Bulk net.
 * @param vd Drain voltage the device was evaluated at (V); likewise vg, vs, vb.
 * @param at The device at those voltages.
 *
 * @note RT-safe (stamps into pre-allocated matrix/vector).
 */
inline void stampMosfetOperatingPoint(MnaSystem& mna, NetID drainNet, NetID gateNet,
                                      NetID sourceNet, NetID bulkNet, double vd, double vg,
                                      double vs, double vb, const MosfetOperatingPoint& at) {
  const double S = at.sign;
  const MosfetChannelPoint& c = at.channel;

  // The channel, from its acting drain to its acting source.
  const NetID HIGH = at.reversed ? sourceNet : drainNet;
  const NetID LOW = at.reversed ? drainNet : sourceNet;
  const double VLOW = at.reversed ? vd : vs;
  const double VHIGH = at.reversed ? vs : vd;
  const double VGS = S * (vg - VLOW);
  const double VDS = S * (VHIGH - VLOW);
  const double VBS = S * (vb - VLOW);
  // What the gate or the bulk controls is zero when it shares the acting source's net.
  const bool GATE_AT_LOW = gateNet == LOW;
  const bool BULK_AT_LOW = bulkNet == LOW;
  if (HIGH != LOW) {
    const double GM = GATE_AT_LOW ? 0.0 : c.gm;
    const double GMBS = BULK_AT_LOW ? 0.0 : c.gmbs;
    const double EQUIVALENT = S * (c.id - c.gm * VGS - c.gds * VDS - c.gmbs * VBS);
    mna.addConductance(HIGH, LOW, c.gds);
    mna.addTransconductance(HIGH, LOW, gateNet, LOW, GM);
    mna.addTransconductance(HIGH, LOW, bulkNet, LOW, GMBS);
    mna.addCurrent(HIGH, LOW, -EQUIVALENT);
  }

  // The substrate current, from the acting drain to the bulk.
  if ((c.isub != 0.0 || c.gsubGate != 0.0 || c.gsubDrain != 0.0 || c.gsubBulk != 0.0) &&
      HIGH != bulkNet) {
    const double GATE = GATE_AT_LOW ? 0.0 : c.gsubGate;
    const double DRAIN = HIGH == LOW ? 0.0 : c.gsubDrain;
    const double BULK = BULK_AT_LOW ? 0.0 : c.gsubBulk;
    const double SUBSTRATE_EQUIVALENT =
        S * (c.isub - c.gsubGate * VGS - c.gsubDrain * VDS - c.gsubBulk * VBS);
    mna.addTransconductance(HIGH, bulkNet, gateNet, LOW, GATE);
    mna.addTransconductance(HIGH, bulkNet, HIGH, LOW, DRAIN);
    mna.addTransconductance(HIGH, bulkNet, bulkNet, LOW, BULK);
    mna.addCurrent(HIGH, bulkNet, -SUBSTRATE_EQUIVALENT);
  }

  // The junctions, from the bulk to each end.
  if (bulkNet != sourceNet) {
    const double BS_EQUIVALENT = S * (at.ibs - at.gbs * S * (vb - vs));
    mna.addConductance(bulkNet, sourceNet, at.gbs);
    mna.addCurrent(bulkNet, sourceNet, -BS_EQUIVALENT);
  }
  if (bulkNet != drainNet) {
    const double BD_EQUIVALENT = S * (at.ibd - at.gbd * S * (vb - vd));
    mna.addConductance(bulkNet, drainNet, at.gbd);
    mna.addCurrent(bulkNet, drainNet, -BD_EQUIVALENT);
  }
}

/**
 * @brief Which of a device's four terminals are on one net.
 *
 * One bit for each pair of terminals, set when the two are on one net.
 * Terminals are numbered drain, gate, source, bulk, as MosfetEntries::Column
 * numbers them. Terminals on ground are on one net as any others are.
 */
struct MosfetTies {
  std::uint8_t pairs = 0;

  /// The bit of a pair of different terminals.
  [[nodiscard]] static constexpr std::uint8_t bit(std::size_t a, std::size_t b) noexcept {
    const std::size_t LOW = a < b ? a : b;
    const std::size_t HIGH = a < b ? b : a;
    // (0,1) (0,2) (0,3) (1,2) (1,3) (2,3), in that order.
    const std::size_t INDEX = LOW == 0 ? HIGH - 1 : (LOW == 1 ? HIGH + 1 : 5);
    return static_cast<std::uint8_t>(1U << INDEX);
  }

  /// The ties of a device between four nets.
  [[nodiscard]] static constexpr MosfetTies of(NetID drainNet, NetID gateNet, NetID sourceNet,
                                               NetID bulkNet) noexcept {
    const std::array<NetID, 4> NETS = {drainNet, gateNet, sourceNet, bulkNet};
    MosfetTies ties;
    for (std::size_t a = 0; a < NETS.size(); ++a) {
      for (std::size_t b = a + 1; b < NETS.size(); ++b) {
        if (NETS[a] == NETS[b]) {
          ties.pairs = static_cast<std::uint8_t>(ties.pairs | bit(a, b));
        }
      }
    }
    return ties;
  }

  /// Whether two different terminals are on one net.
  [[nodiscard]] constexpr bool same(std::size_t a, std::size_t b) const noexcept {
    return (pairs & bit(a, b)) != 0;
  }

  /// Whether no two terminals are on one net.
  [[nodiscard]] constexpr bool none() const noexcept { return pairs == 0; }
};

/// The ties of a device on four nets of its own, known when a stamp is compiled: with
/// it a stamp is the writes alone.
struct MosfetNoTies {
  [[nodiscard]] static constexpr bool same(std::size_t /*a*/, std::size_t /*b*/) noexcept {
    return false;
  }
};

/**
 * @brief The matrix entries one device stamps in a sparse system.
 *
 * The rows of its drain, source and bulk nets by the columns of its four
 * nets. The gate carries no current of the operating point and has no row.
 * Terminals on one net share entries, and an entry on the ground row or
 * column takes stamps and discards them, so a device stamps the same way
 * however it is connected. `ties` records which terminals share a net: a
 * stamp leaves out what those make zero.
 */
struct MosfetEntries {
  enum Row : std::size_t { ROW_DRAIN, ROW_SOURCE, ROW_BULK };
  enum Column : std::size_t { COLUMN_DRAIN, COLUMN_GATE, COLUMN_SOURCE, COLUMN_BULK };

  std::array<std::array<MnaSystemSparse::EntryId, 4>, 3> entry{}; ///< [row][column].
  MosfetTies ties{}; ///< The terminals on one net, by Column.
};

/**
 * @brief Declare the entries of a device between four nets.
 * @note NOT RT-safe: may allocate. Changes the system's pattern.
 */
[[nodiscard]] inline MosfetEntries declareMosfetEntries(MnaSystemSparse& mna, NetID drainNet,
                                                        NetID gateNet, NetID sourceNet,
                                                        NetID bulkNet) {
  const std::array<NetID, 3> ROWS = {drainNet, sourceNet, bulkNet};
  const std::array<NetID, 4> COLUMNS = {drainNet, gateNet, sourceNet, bulkNet};
  MosfetEntries entries;
  entries.ties = MosfetTies::of(drainNet, gateNet, sourceNet, bulkNet);
  for (std::size_t row = 0; row < ROWS.size(); ++row) {
    for (std::size_t column = 0; column < COLUMNS.size(); ++column) {
      entries.entry[row][column] = mna.declareEntry(ROWS[row], COLUMNS[column]);
    }
  }
  return entries;
}

/**
 * @brief Everything one device adds to a sparse system at one iterate, summed: a value
 *        for each of the sixteen entries of its four rows and a current into each of its
 *        four nets.
 *
 * The stamps that write through a device's declared entries write to this the same
 * way, with entries() and foldedMosfetGateEntries() for the entries, its own four
 * nets for the currents and the device's ties for what to leave out.
 * stampMosfetFolded() adds the sums to a system. A device whose evaluation serves
 * another iterate of a step adds the same sums again, which is sixteen entries and
 * four currents and no arithmetic of the device's.
 */
struct MosfetFoldedStamp {
  enum Net : NetID { DRAIN, GATE, SOURCE, BULK };

  std::array<double, 16> siemens{}; ///< By entries() and, from GATE_ROW, the gate's row.
  std::array<double, 4> amperes{};  ///< Into each net, by Net.

  /// The entries of the drain, source and bulk rows: where MosfetEntries points here.
  [[nodiscard]] static constexpr MosfetEntries entries() noexcept {
    MosfetEntries all;
    for (std::size_t row = 0; row < 3; ++row) {
      for (std::size_t column = 0; column < 4; ++column) {
        all.entry[row][column] = static_cast<MnaSystemSparse::EntryId>(4 * row + column);
      }
    }
    return all;
  }

  static constexpr std::size_t GATE_ROW = 12; ///< First entry of the gate's row.

  void addToEntry(MnaSystemSparse::EntryId entry, double value) noexcept {
    siemens[entry] += value;
  }
  void addCurrent(NetID a, NetID b, double i) noexcept {
    amperes[a] += i;
    amperes[b] -= i;
  }
};

/// The stamp through declared entries, into a sparse system or a folded stamp, leaving
/// out what the ties make nothing of.
/// @tparam Ties MosfetTies, or MosfetNoTies for a device on four nets of its own.
/// @note RT-safe.
template <typename System, typename Ties>
inline void stampMosfetOperatingPointWith(System& mna, const MosfetEntries& entries, NetID drainNet,
                                          NetID sourceNet, NetID bulkNet, double vd, double vg,
                                          double vs, double vb, const MosfetOperatingPoint& at,
                                          Ties tied) noexcept {
  const double S = at.sign;
  const MosfetChannelPoint& c = at.channel;
  const auto& E = entries.entry;

  // The channel, from its acting drain to its acting source.
  const std::size_t HIGH_ROW = at.reversed ? MosfetEntries::ROW_SOURCE : MosfetEntries::ROW_DRAIN;
  const std::size_t LOW_ROW = at.reversed ? MosfetEntries::ROW_DRAIN : MosfetEntries::ROW_SOURCE;
  const std::size_t HIGH = at.reversed ? MosfetEntries::COLUMN_SOURCE : MosfetEntries::COLUMN_DRAIN;
  const std::size_t LOW = at.reversed ? MosfetEntries::COLUMN_DRAIN : MosfetEntries::COLUMN_SOURCE;
  const NetID HIGH_NET = at.reversed ? sourceNet : drainNet;
  const NetID LOW_NET = at.reversed ? drainNet : sourceNet;
  const double VLOW = at.reversed ? vd : vs;
  const double VHIGH = at.reversed ? vs : vd;
  const double VGS = S * (vg - VLOW);
  const double VDS = S * (VHIGH - VLOW);
  const double VBS = S * (vb - VLOW);

  // The channel carries nothing with its two ends on one net, and what the gate or the
  // bulk controls is zero when it shares the acting source's net.
  const bool ENDS_APART = !tied.same(MosfetEntries::COLUMN_DRAIN, MosfetEntries::COLUMN_SOURCE);
  const bool GATE_APART =
      !(at.reversed ? tied.same(MosfetEntries::COLUMN_GATE, MosfetEntries::COLUMN_DRAIN)
                    : tied.same(MosfetEntries::COLUMN_GATE, MosfetEntries::COLUMN_SOURCE));
  const bool BULK_APART =
      !(at.reversed ? tied.same(MosfetEntries::COLUMN_BULK, MosfetEntries::COLUMN_DRAIN)
                    : tied.same(MosfetEntries::COLUMN_BULK, MosfetEntries::COLUMN_SOURCE));
  if (ENDS_APART) {
    const double GM = GATE_APART ? c.gm : 0.0;
    const double GMBS = BULK_APART ? c.gmbs : 0.0;
    const double EQUIVALENT = S * (c.id - c.gm * VGS - c.gds * VDS - c.gmbs * VBS);
    const double CHANNEL_TOTAL = c.gds + GM + GMBS;
    mna.addToEntry(E[HIGH_ROW][HIGH], c.gds);
    mna.addToEntry(E[LOW_ROW][HIGH], -c.gds);
    if (GATE_APART) {
      mna.addToEntry(E[HIGH_ROW][MosfetEntries::COLUMN_GATE], c.gm);
      mna.addToEntry(E[LOW_ROW][MosfetEntries::COLUMN_GATE], -c.gm);
    }
    if (BULK_APART) {
      mna.addToEntry(E[HIGH_ROW][MosfetEntries::COLUMN_BULK], c.gmbs);
      mna.addToEntry(E[LOW_ROW][MosfetEntries::COLUMN_BULK], -c.gmbs);
    }
    mna.addToEntry(E[HIGH_ROW][LOW], -CHANNEL_TOTAL);
    mna.addToEntry(E[LOW_ROW][LOW], CHANNEL_TOTAL);
    mna.addCurrent(HIGH_NET, LOW_NET, -EQUIVALENT);
  }

  // The substrate current, from the acting drain to the bulk.
  if ((c.isub != 0.0 || c.gsubGate != 0.0 || c.gsubDrain != 0.0 || c.gsubBulk != 0.0) &&
      !(at.reversed ? tied.same(MosfetEntries::COLUMN_BULK, MosfetEntries::COLUMN_SOURCE)
                    : tied.same(MosfetEntries::COLUMN_BULK, MosfetEntries::COLUMN_DRAIN))) {
    const double GATE = GATE_APART ? c.gsubGate : 0.0;
    const double DRAIN = ENDS_APART ? c.gsubDrain : 0.0;
    const double BULK = BULK_APART ? c.gsubBulk : 0.0;
    const double SUBSTRATE_EQUIVALENT =
        S * (c.isub - c.gsubGate * VGS - c.gsubDrain * VDS - c.gsubBulk * VBS);
    const double SUBSTRATE_TOTAL = GATE + DRAIN + BULK;
    mna.addToEntry(E[HIGH_ROW][MosfetEntries::COLUMN_GATE], GATE);
    mna.addToEntry(E[HIGH_ROW][HIGH], DRAIN);
    mna.addToEntry(E[HIGH_ROW][MosfetEntries::COLUMN_BULK], BULK);
    mna.addToEntry(E[HIGH_ROW][LOW], -SUBSTRATE_TOTAL);
    mna.addToEntry(E[MosfetEntries::ROW_BULK][MosfetEntries::COLUMN_GATE], -GATE);
    mna.addToEntry(E[MosfetEntries::ROW_BULK][HIGH], -DRAIN);
    mna.addToEntry(E[MosfetEntries::ROW_BULK][MosfetEntries::COLUMN_BULK], -BULK);
    mna.addToEntry(E[MosfetEntries::ROW_BULK][LOW], SUBSTRATE_TOTAL);
    mna.addCurrent(HIGH_NET, bulkNet, -SUBSTRATE_EQUIVALENT);
  }

  // The junctions, from the bulk to each end.
  const bool SOURCE_APART = !tied.same(MosfetEntries::COLUMN_BULK, MosfetEntries::COLUMN_SOURCE);
  const bool DRAIN_APART = !tied.same(MosfetEntries::COLUMN_BULK, MosfetEntries::COLUMN_DRAIN);
  mna.addToEntry(E[MosfetEntries::ROW_BULK][MosfetEntries::COLUMN_BULK],
                 (SOURCE_APART ? at.gbs : 0.0) + (DRAIN_APART ? at.gbd : 0.0));
  if (SOURCE_APART) {
    const double BS_EQUIVALENT = S * (at.ibs - at.gbs * S * (vb - vs));
    mna.addToEntry(E[MosfetEntries::ROW_BULK][MosfetEntries::COLUMN_SOURCE], -at.gbs);
    mna.addToEntry(E[MosfetEntries::ROW_SOURCE][MosfetEntries::COLUMN_SOURCE], at.gbs);
    mna.addToEntry(E[MosfetEntries::ROW_SOURCE][MosfetEntries::COLUMN_BULK], -at.gbs);
    mna.addCurrent(bulkNet, sourceNet, -BS_EQUIVALENT);
  }
  if (DRAIN_APART) {
    const double BD_EQUIVALENT = S * (at.ibd - at.gbd * S * (vb - vd));
    mna.addToEntry(E[MosfetEntries::ROW_BULK][MosfetEntries::COLUMN_DRAIN], -at.gbd);
    mna.addToEntry(E[MosfetEntries::ROW_DRAIN][MosfetEntries::COLUMN_DRAIN], at.gbd);
    mna.addToEntry(E[MosfetEntries::ROW_DRAIN][MosfetEntries::COLUMN_BULK], -at.gbd);
    mna.addCurrent(bulkNet, drainNet, -BD_EQUIVALENT);
  }
}

/// The stamp through declared entries with a device's ties. A device on four nets of
/// its own takes the stamp compiled without ties: the writes alone.
/// @note RT-safe.
template <typename System>
inline void stampMosfetOperatingPointInto(System& mna, const MosfetEntries& entries,
                                          MosfetTies ties, NetID drainNet, NetID sourceNet,
                                          NetID bulkNet, double vd, double vg, double vs, double vb,
                                          const MosfetOperatingPoint& at) noexcept {
  if (ties.none()) {
    stampMosfetOperatingPointWith(mna, entries, drainNet, sourceNet, bulkNet, vd, vg, vs, vb, at,
                                  MosfetNoTies{});
  } else {
    stampMosfetOperatingPointWith(mna, entries, drainNet, sourceNet, bulkNet, vd, vg, vs, vb, at,
                                  ties);
  }
}

/**
 * @brief Stamp a device's linearization into a sparse system through its declared entries.
 *
 * The stamp of the dense overload: the same conductances and constant
 * currents, added in place to entries declared once for the device, and the
 * same terms left out where terminals share a net.
 *
 * @param mna System the entries were declared in.
 * @param entries The device's entries, from declareMosfetEntries() for these nets.
 * @param drainNet Drain net; likewise sourceNet and bulkNet.
 * @param vd Drain voltage the device was evaluated at (V); likewise vg, vs, vb.
 * @param at The device at those voltages.
 *
 * @note RT-safe.
 */
inline void stampMosfetOperatingPoint(MnaSystemSparse& mna, const MosfetEntries& entries,
                                      NetID drainNet, NetID sourceNet, NetID bulkNet, double vd,
                                      double vg, double vs, double vb,
                                      const MosfetOperatingPoint& at) noexcept {
  stampMosfetOperatingPointInto(mna, entries, entries.ties, drainNet, sourceNet, bulkNet, vd, vg,
                                vs, vb, at);
}

/**
 * @brief Add a device's linearization to a folded stamp.
 * @param folded What the device adds at this iterate, so far.
 * @param ties The device's terminals on one net: its declared entries' `ties`.
 * @param vd Drain voltage the device was evaluated at (V); likewise vg, vs, vb.
 * @param at The device at those voltages.
 * @note RT-safe.
 */
inline void stampMosfetOperatingPoint(MosfetFoldedStamp& folded, MosfetTies ties, double vd,
                                      double vg, double vs, double vb,
                                      const MosfetOperatingPoint& at) noexcept {
  stampMosfetOperatingPointInto(folded, MosfetFoldedStamp::entries(), ties,
                                MosfetFoldedStamp::DRAIN, MosfetFoldedStamp::SOURCE,
                                MosfetFoldedStamp::BULK, vd, vg, vs, vb, at);
}

/// Constants and temperature laws of SPICE's MOSFET levels.
struct MosfetSpicePhysics {
  static constexpr double CHARGE = 1.6021766208e-19;  ///< Elementary charge (C).
  static constexpr double BOLTZMANN = 1.38064852e-23; ///< Boltzmann's constant (J/K).
  static constexpr double BOLTZMANN_OVER_CHARGE = BOLTZMANN / CHARGE;
  static constexpr double EPS_VACUUM = 8.854214871e-12;    ///< Permittivity of vacuum (F/m).
  static constexpr double EPS_SILICON = 11.7 * EPS_VACUUM; ///< Of silicon (F/m).
  static constexpr double EPS_OXIDE = 3.9 * EPS_VACUUM;    ///< Of the gate oxide (F/m).
  static constexpr double REFERENCE_KELVIN = 300.15;       ///< 27 degrees Celsius.
  static constexpr double MAX_EXPONENT = 709.0;            ///< Largest argument given to exp.

  /// Whether a value can be a temperature (K): a finite number above zero.
  [[nodiscard]] static bool isTemperature(double kelvin) noexcept {
    return kelvin > 0.0 && std::isfinite(kelvin);
  }

  /// Whether every value of a list is a finite number. A prepared device is
  /// tested with it before it is given out: a product or a quotient of card
  /// values that leaves the range of a double is not a device's quantity.
  [[nodiscard]] static bool allFinite(std::initializer_list<double> values) noexcept {
    for (const double VALUE : values) {
      if (!std::isfinite(VALUE)) {
        return false;
      }
    }
    return true;
  }

  /// Silicon's energy gap (eV) at a temperature (K).
  [[nodiscard]] static double gap(double kelvin) noexcept {
    return 1.16 - (7.02e-4 * kelvin * kelvin) / (kelvin + 1108.0);
  }

  /// The term a junction or surface potential moves by between the reference
  /// temperature and another, for the gap at that temperature.
  [[nodiscard]] static double potentialTerm(double kelvin, double gapAt) noexcept {
    const double KT = BOLTZMANN * kelvin;
    const double ARG =
        -gapAt / (KT + KT) + 1.1150877 / (BOLTZMANN * (REFERENCE_KELVIN + REFERENCE_KELVIN));
    return -2.0 * kelvin * BOLTZMANN_OVER_CHARGE *
           (1.5 * std::log(kelvin / REFERENCE_KELVIN) + CHARGE * ARG);
  }

  /// Fall of a junction capacitance's reference per kelvin (1/K).
  static constexpr double JUNCTION_CAPACITANCE_PER_KELVIN = 400e-6;

  /**
   * @brief One junction's potential and capacitance at a device temperature,
   *        as SPICE's bipolar and junction field-effect transistors move them.
   *
   * From the nominal temperature to the reference one and from there to the
   * device's.
   *
   * @param cj Zero-bias capacitance of the card (F).
   * @param vj Junction potential of the card (V).
   * @param fc Fraction of the potential above which the capacitance is straight.
   * @param t Device temperature (K).
   * @param tnom Nominal temperature (K).
   * @param shape Its grading is read; its potential, straightFrom and f1 to f3 are set.
   * @return The zero-bias capacitance at the device temperature (F).
   * @note RT-safe.
   */
  [[nodiscard]] static double junctionAtTemperature(double cj, double vj, double fc, double t,
                                                    double tnom,
                                                    JunctionDepletion& shape) noexcept {
    const double M = shape.grading;
    const double FACT1 = tnom / REFERENCE_KELVIN;
    const double FACT2 = t / REFERENCE_KELVIN;
    const double PBFACT1 = potentialTerm(tnom, gap(tnom));
    const double PBFACT = potentialTerm(t, gap(t));
    const double PBO = (vj - PBFACT1) / FACT1;
    const double GMA_OLD = (vj - PBO) / PBO;
    double capacitance =
        cj / (1.0 + M * (JUNCTION_CAPACITANCE_PER_KELVIN * (tnom - REFERENCE_KELVIN) - GMA_OLD));
    shape.potential = FACT2 * PBO + PBFACT;
    const double GMA_NEW = (shape.potential - PBO) / PBO;
    capacitance *= 1.0 + M * (JUNCTION_CAPACITANCE_PER_KELVIN * (t - REFERENCE_KELVIN) - GMA_NEW);

    const double XFC = std::log(1.0 - fc);
    shape.straightFrom = fc * shape.potential;
    shape.f1 = shape.potential * (1.0 - std::exp((1.0 - M) * XFC)) / (1.0 - M);
    shape.f2 = std::exp((1.0 + M) * XFC);
    shape.f3 = 1.0 - fc * (1.0 + M);
    return capacitance;
  }
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETOPERATINGPOINT_HPP
