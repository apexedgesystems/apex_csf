#ifndef APEX_MOSFETLEVEL2MODEL_HPP
#define APEX_MOSFETLEVEL2MODEL_HPP
/**
 * @file MosfetLevel2Model.hpp
 * @brief The card of a SPICE LEVEL=2 MOSFET model.
 *
 * The parameters as data, apart from the model that evaluates them
 * (MosfetLevel2.hpp), for code that holds or passes cards without
 * evaluating devices.
 *
 * RT-safety: RT-safe (plain data).
 * Thread-safety: Safe (plain data).
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetChargeModel.hpp"

#include <optional>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief A LEVEL=2 `.model` card: SPICE's parameter names, units and defaults.
 *
 * An optional parameter that is left empty is derived as SPICE derives it:
 * KP from U0 and TOX; and, when NSUB is given, GAMMA, PHI and VTO from NSUB,
 * NSS, TPG and TOX. Without NSUB the empty ones are VTO = 0, GAMMA = 0 and
 * PHI = 0.6.
 */
struct MosfetLevel2Model {
  bool pChannel = false; ///< PMOS when set, NMOS otherwise.

  std::optional<double> vto;   ///< VTO: zero-bias threshold voltage (V); negative for an
                               ///< enhancement PMOS.
  std::optional<double> kp;    ///< KP: transconductance parameter (A/V^2).
  std::optional<double> gamma; ///< GAMMA: bulk threshold parameter (V^0.5).
  std::optional<double> phi;   ///< PHI: surface potential (V).
  double lambda = 0.0;         ///< LAMBDA: channel-length modulation (1/V); 0 = computed
                               ///< from NSUB when that is given.

  double tox = 1e-7;  ///< TOX: oxide thickness (m).
  double nsub = 0.0;  ///< NSUB: substrate doping (1/cm^3); 0 = not given.
  double nss = 0.0;   ///< NSS: surface state density (1/cm^2).
  double nfs = 0.0;   ///< NFS: fast surface state density (1/cm^2); 0 = no weak inversion.
  int tpg = 1;        ///< TPG: gate material. 1 opposite to the substrate, -1 the same, 0 aluminum.
  double xj = 0.0;    ///< XJ: metallurgical junction depth (m).
  double ld = 0.0;    ///< LD: lateral diffusion (m); the channel is L - 2 LD long.
  double u0 = 600.0;  ///< U0: surface mobility (cm^2/V/s).
  double ucrit = 1e4; ///< UCRIT: critical field for mobility degradation (V/cm).
  double uexp = 0.0;  ///< UEXP: exponent of the mobility degradation.
  double vmax = 0.0;  ///< VMAX: maximum drift velocity of carriers (m/s); 0 = no limit.
  double neff = 1.0;  ///< NEFF: total channel charge coefficient.
  double delta = 0.0; ///< DELTA: width effect on the threshold voltage.

  double is = 1e-14;    ///< IS: bulk junction saturation current (A).
  double js = 0.0;      ///< JS: bulk junction saturation current density (A/m^2).
  double pb = 0.8;      ///< PB: bulk junction potential (V).
  double tnom = 300.15; ///< TNOM: temperature the parameters were measured at (K).

  MosfetChargeModel charge{}; ///< Overlap and junction capacitances.

  [[nodiscard]] bool operator==(const MosfetLevel2Model&) const = default;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETLEVEL2MODEL_HPP
