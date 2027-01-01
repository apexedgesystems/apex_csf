#ifndef APEX_MOSFETLEVEL3MODEL_HPP
#define APEX_MOSFETLEVEL3MODEL_HPP
/**
 * @file MosfetLevel3Model.hpp
 * @brief The card of a SPICE LEVEL=3 MOSFET model.
 *
 * The parameters as data, apart from the model that evaluates them
 * (MosfetLevel3.hpp), for code that holds or passes cards without
 * evaluating devices.
 *
 * RT-safety: RT-safe (plain data).
 * Thread-safety: Safe (plain data).
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetChargeModel.hpp"

#include <optional>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief A LEVEL=3 `.model` card: SPICE's parameter names, units and defaults.
 *
 * An optional parameter that is left empty is derived as SPICE derives it:
 * KP from U0 and TOX; and, when NSUB is given, GAMMA, PHI and VTO from NSUB,
 * NSS, TPG and TOX. Without NSUB the empty ones are VTO = 0, GAMMA = 0 and
 * PHI = 0.6, and the short-channel factor and the channel-length modulation
 * are absent, since both are built on the depletion width NSUB gives.
 */
struct MosfetLevel3Model {
  bool pChannel = false; ///< PMOS when set, NMOS otherwise.

  std::optional<double> vto;   ///< VTO: zero-bias threshold voltage (V); negative for an
                               ///< enhancement PMOS.
  std::optional<double> kp;    ///< KP: transconductance parameter (A/V^2).
  std::optional<double> gamma; ///< GAMMA: bulk threshold parameter (V^0.5).
  std::optional<double> phi;   ///< PHI: surface potential (V).

  double tox = 1e-7; ///< TOX: oxide thickness (m).
  double nsub = 0.0; ///< NSUB: substrate doping (1/cm^3); 0 = not given.
  double nss = 0.0;  ///< NSS: surface state density (1/cm^2).
  double nfs = 0.0;  ///< NFS: fast surface state density (1/cm^2); 0 = no weak inversion.
  int tpg = 1;       ///< TPG: gate material. 1 opposite to the substrate, -1 the same, 0 aluminum.
  double xj = 0.0;   ///< XJ: metallurgical junction depth (m).
  double ld = 0.0;   ///< LD: lateral diffusion (m).
  double xl = 0.0;   ///< XL: length mask adjustment (m); the channel is L - 2 LD + XL long.
  double wd = 0.0;   ///< WD: width narrowing by diffusion (m).
  double xw = 0.0;   ///< XW: width mask adjustment (m); the channel is W - 2 WD + XW wide.
  double delvto = 0.0; ///< DELVTO: threshold voltage adjustment (V).
  double u0 = 600.0;   ///< U0: surface mobility (cm^2/V/s).
  double vmax = 0.0;   ///< VMAX: maximum drift velocity of carriers (m/s); 0 = no limit.
  double delta = 0.0;  ///< DELTA: width effect on the threshold voltage.
  double theta = 0.0;  ///< THETA: mobility modulation by the gate voltage (1/V).
  double eta = 0.0;    ///< ETA: static feedback of the drain voltage on the threshold.
  double kappa = 0.2;  ///< KAPPA: saturation field factor of the channel-length modulation.

  double is = 1e-14;    ///< IS: bulk junction saturation current (A).
  double js = 0.0;      ///< JS: bulk junction saturation current density (A/m^2).
  double pb = 0.8;      ///< PB: bulk junction potential (V).
  double tnom = 300.15; ///< TNOM: temperature the parameters were measured at (K).

  MosfetChargeModel charge{}; ///< Overlap and junction capacitances.

  [[nodiscard]] bool operator==(const MosfetLevel3Model&) const = default;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETLEVEL3MODEL_HPP
