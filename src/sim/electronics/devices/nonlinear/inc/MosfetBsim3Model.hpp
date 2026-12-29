#ifndef APEX_MOSFETBSIM3MODEL_HPP
#define APEX_MOSFETBSIM3MODEL_HPP
/**
 * @file MosfetBsim3Model.hpp
 * @brief The card of a BSIM3v3.3 MOSFET model.
 *
 * The parameters as data, apart from the model that evaluates them
 * (MosfetBsim3.hpp), for code that holds or passes cards without
 * evaluating devices.
 *
 * RT-safety: RT-safe (plain data).
 * Thread-safety: Safe (plain data).
 */

#include <optional>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief A parameter that scales with the channel's size.
 *
 * The value a device uses is `value + l / Leff + w / Weff + p / (Leff Weff)`,
 * with Leff and Weff in micrometres when the card's BINUNIT is 1 and in
 * metres otherwise. On a SPICE card the three coefficients of a parameter X
 * are LX, WX and PX.
 */
struct MosfetBsim3Binned {
  double value = 0.0; ///< X: the parameter of a long and wide channel.
  double l = 0.0;     ///< LX: coefficient of 1 / Leff.
  double w = 0.0;     ///< WX: coefficient of 1 / Weff.
  double p = 0.0;     ///< PX: coefficient of 1 / (Leff Weff).

  [[nodiscard]] bool operator==(const MosfetBsim3Binned&) const = default;
};

/// A size-scaled parameter whose value the card may leave out. The model
/// then derives it or takes a default that depends on other parameters.
struct MosfetBsim3BinnedOptional {
  std::optional<double> value; ///< X, when the card gives it.
  double l = 0.0;              ///< LX.
  double w = 0.0;              ///< WX.
  double p = 0.0;              ///< PX.

  [[nodiscard]] bool operator==(const MosfetBsim3BinnedOptional&) const = default;
};

/**
 * @brief A BSIM3v3.3 `.model` card: the parameters of the static model and
 *        of the charge it stores, by their SPICE names, units and defaults.
 *
 * Parameters left empty are derived as the model derives them. The
 * threshold's body coefficients K1 and K2 come from the doping profile (NCH,
 * NSUB, XT, VBX, VBM or GAMMA1, GAMMA2) unless one of them is given, in
 * which case a missing K1 is 0.53 and a missing K2 is -0.0186 and the
 * profile is not used. VTH0 and VFB are derived from each other; with
 * neither given VFB is -1 V.
 */
struct MosfetBsim3Model {
  bool pChannel = false; ///< PMOS when set, NMOS otherwise.
  int mobMod = 1;        ///< MOBMOD: form of the mobility's fall with the field, 1, 2 or 3.
  int binUnit = 1;       ///< BINUNIT: 1 scales by sizes in micrometres, otherwise in metres.

  /* ------------------------------- Process ------------------------------- */

  double tox = 150.0e-10;           ///< TOX: gate oxide thickness (m).
  std::optional<double> toxm;       ///< TOXM: oxide thickness the card was extracted at (m); TOX.
  MosfetBsim3Binned xj{0.15e-6};    ///< XJ: junction depth (m).
  MosfetBsim3BinnedOptional nch;    ///< NCH: channel doping (1/cm^3); 1.7e17. A value above
                                    ///< 1e20 is taken as 1/m^3.
  MosfetBsim3Binned nsub{6.0e16};   ///< NSUB: substrate doping (1/cm^3).
  MosfetBsim3Binned ngate{0.0};     ///< NGATE: polysilicon gate doping (1/cm^3); 0 = no
                                    ///< depletion. A value above 1e24 is taken as 1/m^3.
  MosfetBsim3Binned xt{1.55e-7};    ///< XT: doping depth (m).
  MosfetBsim3BinnedOptional gamma1; ///< GAMMA1: body coefficient near the surface (V^0.5).
  MosfetBsim3BinnedOptional gamma2; ///< GAMMA2: body coefficient in the bulk (V^0.5).
  MosfetBsim3BinnedOptional vbx;    ///< VBX: body bias at which the depletion width is XT (V).
  MosfetBsim3Binned vbm{-3.0};      ///< VBM: largest body bias of the threshold's fit (V).

  /* ------------------------------ Threshold ------------------------------ */

  MosfetBsim3BinnedOptional vth0;  ///< VTH0: threshold of a long channel at no body bias (V);
                                   ///< negative for an enhancement PMOS.
  MosfetBsim3BinnedOptional vfb;   ///< VFB: flat-band voltage (V).
  MosfetBsim3BinnedOptional k1;    ///< K1: first body coefficient (V^0.5).
  MosfetBsim3BinnedOptional k2;    ///< K2: second body coefficient.
  MosfetBsim3Binned k3{80.0};      ///< K3: narrow-width coefficient.
  MosfetBsim3Binned k3b{0.0};      ///< K3B: body effect of K3 (1/V).
  MosfetBsim3Binned w0{2.5e-6};    ///< W0: narrow-width offset (m).
  MosfetBsim3Binned nlx{1.74e-7};  ///< NLX: lateral non-uniform doping length (m).
  MosfetBsim3Binned dvt0{2.2};     ///< DVT0: short-channel coefficient.
  MosfetBsim3Binned dvt1{0.53};    ///< DVT1: short-channel exponent coefficient.
  MosfetBsim3Binned dvt2{-0.032};  ///< DVT2: body bias of the short-channel effect (1/V).
  MosfetBsim3Binned dvt0w{0.0};    ///< DVT0W: narrow-channel coefficient at short length (1/m).
  MosfetBsim3Binned dvt1w{5.3e6};  ///< DVT1W: its exponent coefficient (1/m).
  MosfetBsim3Binned dvt2w{-0.032}; ///< DVT2W: its body bias coefficient (1/V).
  MosfetBsim3Binned eta0{0.08};    ///< ETA0: the drain's lowering of the threshold.
  MosfetBsim3Binned etab{-0.07};   ///< ETAB: body bias of ETA0 (1/V).
  MosfetBsim3BinnedOptional dsub;  ///< DSUB: exponent coefficient of ETA0's fall with length;
                                   ///< DROUT.

  /* ---------------------------- Subthreshold ----------------------------- */

  MosfetBsim3Binned voff{-0.08};  ///< VOFF: offset voltage of the subthreshold current (V).
  MosfetBsim3Binned nfactor{1.0}; ///< NFACTOR: subthreshold swing coefficient.
  MosfetBsim3Binned cdsc{2.4e-4}; ///< CDSC: drain and source to channel coupling (F/m^2).
  MosfetBsim3Binned cdscb{0.0};   ///< CDSCB: its body bias sensitivity (F/V/m^2).
  MosfetBsim3Binned cdscd{0.0};   ///< CDSCD: its drain bias sensitivity (F/V/m^2).
  MosfetBsim3Binned cit{0.0};     ///< CIT: interface state capacitance (F/m^2).

  /* ------------------------------ Mobility ------------------------------- */

  MosfetBsim3BinnedOptional u0;   ///< U0: low-field mobility at TNOM; above 1 it is in
                                  ///< cm^2/V/s, otherwise m^2/V/s. 670 (NMOS), 250 (PMOS).
  MosfetBsim3Binned ua{2.25e-9};  ///< UA: first-order field coefficient (m/V).
  MosfetBsim3Binned ub{5.87e-19}; ///< UB: second-order field coefficient (m^2/V^2).
  MosfetBsim3BinnedOptional uc;   ///< UC: body bias coefficient: -4.65e-11 m/V^2 for MOBMOD 1
                                  ///< and 2, -0.0465 1/V for MOBMOD 3.

  /* ------------------- Saturation and the bulk charge -------------------- */

  MosfetBsim3Binned vsat{8.0e4};  ///< VSAT: saturation velocity at TNOM (m/s).
  MosfetBsim3Binned a0{1.0};      ///< A0: bulk charge coefficient of the channel length.
  MosfetBsim3Binned ags{0.0};     ///< AGS: gate bias coefficient of the bulk charge (1/V).
  MosfetBsim3Binned a1{0.0};      ///< A1: first non-saturation coefficient (1/V).
  MosfetBsim3Binned a2{1.0};      ///< A2: second non-saturation coefficient.
  MosfetBsim3Binned b0{0.0};      ///< B0: bulk charge coefficient of the channel width (m).
  MosfetBsim3Binned b1{0.0};      ///< B1: its width offset (m).
  MosfetBsim3Binned keta{-0.047}; ///< KETA: body bias coefficient of the bulk charge (1/V).
  MosfetBsim3Binned delta{0.01};  ///< DELTA: width of the join between the linear region and
                                  ///< saturation (V).

  /* ------------------ Width, length and series resistance ---------------- */

  MosfetBsim3Binned dwg{0.0};  ///< DWG: narrowing of the channel per volt of gate drive (m/V).
  MosfetBsim3Binned dwb{0.0};  ///< DWB: narrowing with the body bias (m/V^0.5).
  MosfetBsim3Binned rdsw{0.0}; ///< RDSW: source and drain resistance per width (ohm um^WR).
  MosfetBsim3Binned prwg{0.0}; ///< PRWG: its gate bias coefficient (1/V).
  MosfetBsim3Binned prwb{0.0}; ///< PRWB: its body bias coefficient (1/V^0.5).
  MosfetBsim3Binned wr{1.0};   ///< WR: width exponent of RDSW.

  double lint = 0.0; ///< LINT: length offset on each side (m).
  double ll = 0.0;   ///< LL: its coefficient of 1 / L^LLN.
  double lln = 1.0;  ///< LLN: power of the length in the length offset.
  double lw = 0.0;   ///< LW: its coefficient of 1 / W^LWN.
  double lwn = 1.0;  ///< LWN: power of the width in the length offset.
  double lwl = 0.0;  ///< LWL: its coefficient of the cross term.
  double wint = 0.0; ///< WINT: width offset on each side (m).
  double wl = 0.0;   ///< WL: its coefficient of 1 / L^WLN.
  double wln = 1.0;  ///< WLN: power of the length in the width offset.
  double ww = 0.0;   ///< WW: its coefficient of 1 / W^WWN.
  double wwn = 1.0;  ///< WWN: power of the width in the width offset.
  double wwl = 0.0;  ///< WWL: its coefficient of the cross term.
  double xl = 0.0;   ///< XL: length mask adjustment (m).
  double xw = 0.0;   ///< XW: width mask adjustment (m).

  /* -------------------------- Output resistance -------------------------- */

  MosfetBsim3Binned pclm{1.3};       ///< PCLM: channel-length modulation coefficient.
  MosfetBsim3Binned pdiblc1{0.39};   ///< PDIBLC1: the drain's effect on the output resistance.
  MosfetBsim3Binned pdiblc2{0.0086}; ///< PDIBLC2: its part that does not fall with length.
  MosfetBsim3Binned pdiblcb{0.0};    ///< PDIBLCB: its body bias coefficient (1/V).
  MosfetBsim3Binned drout{0.56};     ///< DROUT: exponent coefficient of PDIBLC1's fall with length.
  MosfetBsim3Binned pscbe1{4.24e8};  ///< PSCBE1: substrate current body effect exponent (V/m).
  MosfetBsim3Binned pscbe2{1.0e-5};  ///< PSCBE2: its coefficient (m/V).
  MosfetBsim3Binned pvag{0.0};       ///< PVAG: gate bias coefficient of the Early voltage.

  /* -------------------------- Substrate current -------------------------- */

  MosfetBsim3Binned alpha0{0.0}; ///< ALPHA0: impact ionization coefficient (m/V); with ALPHA1
                                 ///< zero as well there is no substrate current.
  MosfetBsim3Binned alpha1{0.0}; ///< ALPHA1: its part in proportion to the length (1/V).
  MosfetBsim3Binned beta0{30.0}; ///< BETA0: impact ionization exponent (V).

  /* ----------------------------- Temperature ----------------------------- */

  double tnom = 300.15;             ///< TNOM: temperature the parameters were measured at (K).
  MosfetBsim3Binned kt1{-0.11};     ///< KT1: temperature coefficient of the threshold (V).
  MosfetBsim3Binned kt1l{0.0};      ///< KT1L: its channel length coefficient (V m).
  MosfetBsim3Binned kt2{0.022};     ///< KT2: its body bias coefficient.
  MosfetBsim3Binned ute{-1.5};      ///< UTE: temperature exponent of the mobility.
  MosfetBsim3Binned ua1{4.31e-9};   ///< UA1: temperature coefficient of UA (m/V).
  MosfetBsim3Binned ub1{-7.61e-18}; ///< UB1: temperature coefficient of UB (m^2/V^2).
  MosfetBsim3BinnedOptional uc1;    ///< UC1: temperature coefficient of UC: -5.6e-11 m/V^2
                                    ///< for MOBMOD 1 and 2, -0.056 1/V for MOBMOD 3.
  MosfetBsim3Binned at{3.3e4};      ///< AT: temperature coefficient of VSAT (m/s).
  MosfetBsim3Binned prt{0.0};       ///< PRT: temperature coefficient of RDSW (ohm um).

  /* ------------------------------ Junctions ------------------------------ */

  double js = 1.0e-4; ///< JS: junction saturation current per area (A/m^2).
  double jsw = 0.0;   ///< JSW: junction saturation current per perimeter length (A/m).
  double nj = 1.0;    ///< NJ: junction emission coefficient.
  double xti = 3.0;   ///< XTI: temperature exponent of the junction current.
  double ijth = 0.1;  ///< IJTH: current above which a junction is a straight line (A); 0 = none.

  /* ------------------------- Charge of the channel ------------------------ */

  int capMod = 3;     ///< CAPMOD: form of the channel's charge; 3 is the charge-thickness one.
  double xpart = 0.0; ///< XPART: how the channel's charge divides between drain and source in
                      ///< saturation: below 0.5 is 40/60, 0.5 is 50/50, above is 0/100.
                      ///< Negative: the channel stores no charge.
  MosfetBsim3Binned vfbcv{-1.0}; ///< VFBCV: flat-band voltage of CAPMOD 0 (V).
  MosfetBsim3Binned noff{1.0};   ///< NOFF: width of the charge's turn-on, in swing factors.
  MosfetBsim3Binned voffcv{0.0}; ///< VOFFCV: shift of the charge's turn-on (V).
  MosfetBsim3Binned acde{1.0};   ///< ACDE: growth of the charge's depth in accumulation and
                                 ///< depletion (m/V).
  MosfetBsim3Binned moin{15.0};  ///< MOIN: coefficient of the surface potential's rise with
                                 ///< the gate drive.
  MosfetBsim3Binned clc{0.1e-6}; ///< CLC: length at which the bulk charge factor of the
                                 ///< charge doubles (m).
  MosfetBsim3Binned cle{0.6};    ///< CLE: exponent of its rise at shorter lengths.

  std::optional<double> dlc;  ///< DLC: length offset of the charge on each side (m); LINT.
  std::optional<double> llc;  ///< LLC: its coefficient of 1 / L^LLN; LL.
  std::optional<double> lwc;  ///< LWC: its coefficient of 1 / W^LWN; LW.
  std::optional<double> lwlc; ///< LWLC: its coefficient of the cross term; LWL.
  std::optional<double> dwc;  ///< DWC: width offset of the charge on each side (m); WINT.
  std::optional<double> wlc;  ///< WLC: its coefficient of 1 / L^WLN; WL.
  std::optional<double> wwc;  ///< WWC: its coefficient of 1 / W^WWN; WW.
  std::optional<double> wwlc; ///< WWLC: its coefficient of the cross term; WWL.

  /* -------------------------- Overlap and fringe -------------------------- */

  std::optional<double> cgso;    ///< CGSO: gate-source overlap per width (F/m). Left out it is
                                 ///< DLC cox - CGSL when DLC is given and positive, else
                                 ///< 0.6 XJ cox.
  std::optional<double> cgdo;    ///< CGDO: gate-drain overlap per width (F/m); likewise with CGDL.
  std::optional<double> cgbo;    ///< CGBO: gate-bulk overlap per length (F/m); 2 DWC cox.
  MosfetBsim3Binned cgsl{0.0};   ///< CGSL: gate-source overlap over the lightly doped region,
                                 ///< which a negative gate-source voltage depletes (F/m).
  MosfetBsim3Binned cgdl{0.0};   ///< CGDL: the same at the drain (F/m).
  MosfetBsim3Binned ckappa{0.6}; ///< CKAPPA: voltage scale of that depletion (V).
  MosfetBsim3BinnedOptional cf;  ///< CF: fringing capacitance per width (F/m);
                                 ///< 2 eps_ox / pi ln(1 + 0.4 um / TOX).

  /* ------------------------- Junction capacitance ------------------------- */

  double cj = 5.0e-4;          ///< CJ: bottom capacitance per area at no bias (F/m^2).
  double mj = 0.5;             ///< MJ: its grading coefficient.
  double pb = 1.0;             ///< PB: its built-in potential (V).
  double cjsw = 5.0e-10;       ///< CJSW: sidewall capacitance per length at no bias (F/m).
  double mjsw = 0.33;          ///< MJSW: its grading coefficient.
  double pbsw = 1.0;           ///< PBSW: its built-in potential (V).
  std::optional<double> cjswg; ///< CJSWG: capacitance per length of the sidewall along the
                               ///< gate (F/m); CJSW.
  std::optional<double> mjswg; ///< MJSWG: its grading coefficient; MJSW.
  std::optional<double> pbswg; ///< PBSWG: its built-in potential (V); PBSW.
  double tcj = 0.0;            ///< TCJ: temperature coefficient of CJ (1/K).
  double tcjsw = 0.0;          ///< TCJSW: of CJSW (1/K).
  double tcjswg = 0.0;         ///< TCJSWG: of CJSWG (1/K).
  double tpb = 0.0;            ///< TPB: fall of PB with temperature (V/K).
  double tpbsw = 0.0;          ///< TPBSW: of PBSW (V/K).
  double tpbswg = 0.0;         ///< TPBSWG: of PBSWG (V/K).

  [[nodiscard]] bool operator==(const MosfetBsim3Model&) const = default;
};

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETBSIM3MODEL_HPP
