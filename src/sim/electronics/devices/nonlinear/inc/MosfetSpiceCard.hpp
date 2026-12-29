#ifndef APEX_MOSFETSPICECARD_HPP
#define APEX_MOSFETSPICECARD_HPP
/**
 * @file MosfetSpiceCard.hpp
 * @brief A MOSFET model card as SPICE text: the parameter list of a `.model`
 *        line, for running the same card in an external simulator.
 *
 * A list starts with the level (LEVEL=2, LEVEL=3, or LEVEL=8 VERSION=3.3.0
 * for BSIM3) and names every parameter that is not at its default, so that
 * a reader's defaults stand where the card's do. The polarity is not in the
 * list: it is the NMOS or PMOS before it on the line. Numbers are written
 * with the fewest digits that read back as the same value. TNOM is in
 * kelvin on a card and in degrees Celsius in the text.
 *
 * @note NOT RT-safe: allocates.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3Model.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2Model.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3Model.hpp"

#include <array>
#include <charconv>
#include <optional>
#include <string>

namespace sim::electronics::devices::nonlinear {

/// A number as the shortest text that reads back as the same value.
[[nodiscard]] inline std::string spiceNumber(double value) {
  std::array<char, 32> text{};
  return {text.data(), std::to_chars(text.data(), text.data() + text.size(), value).ptr};
}

/**
 * @brief The charge-storage parameters of a LEVEL=2 or LEVEL=3 card that are not at their
 *        defaults, each led by a space; empty when all are.
 * @note NOT RT-safe: allocates.
 */
[[nodiscard]] inline std::string spiceChargeText(const MosfetChargeModel& charge) {
  const MosfetChargeModel DEFAULTS;
  std::string text;
  const auto ADD = [&text](const char* name, double value, double byDefault) {
    if (value != byDefault) {
      text += std::string(" ") + name + "=" + spiceNumber(value);
    }
  };
  ADD("CGSO", charge.cgso, DEFAULTS.cgso);
  ADD("CGDO", charge.cgdo, DEFAULTS.cgdo);
  ADD("CGBO", charge.cgbo, DEFAULTS.cgbo);
  // A CBD or CBS the card gives is written whatever its value: given as zero it takes the
  // place of CJ times the area, which an empty one leaves standing.
  if (charge.cbd) {
    text += " CBD=" + spiceNumber(*charge.cbd);
  }
  if (charge.cbs) {
    text += " CBS=" + spiceNumber(*charge.cbs);
  }
  ADD("CJ", charge.cj, DEFAULTS.cj);
  ADD("CJSW", charge.cjsw, DEFAULTS.cjsw);
  ADD("MJ", charge.mj, DEFAULTS.mj);
  ADD("MJSW", charge.mjsw, DEFAULTS.mjsw);
  ADD("FC", charge.fc, DEFAULTS.fc);
  return text;
}

/**
 * @brief A LEVEL=2 card as the parameter list of a `.model` line.
 * @note NOT RT-safe: allocates.
 */
[[nodiscard]] inline std::string spiceCardText(const MosfetLevel2Model& card) {
  const MosfetLevel2Model DEFAULTS;
  std::string text = "LEVEL=2";
  const auto ADD = [&text](const char* name, double value) {
    text += std::string(" ") + name + "=" + spiceNumber(value);
  };
  if (card.vto) {
    ADD("VTO", *card.vto);
  }
  if (card.kp) {
    ADD("KP", *card.kp);
  }
  if (card.gamma) {
    ADD("GAMMA", *card.gamma);
  }
  if (card.phi) {
    ADD("PHI", *card.phi);
  }
  if (card.lambda != DEFAULTS.lambda) {
    ADD("LAMBDA", card.lambda);
  }
  if (card.tox != DEFAULTS.tox) {
    ADD("TOX", card.tox);
  }
  if (card.nsub != DEFAULTS.nsub) {
    ADD("NSUB", card.nsub);
  }
  if (card.nss != DEFAULTS.nss) {
    ADD("NSS", card.nss);
  }
  if (card.nfs != DEFAULTS.nfs) {
    ADD("NFS", card.nfs);
  }
  if (card.tpg != DEFAULTS.tpg) {
    text += " TPG=" + std::to_string(card.tpg);
  }
  if (card.xj != DEFAULTS.xj) {
    ADD("XJ", card.xj);
  }
  if (card.ld != DEFAULTS.ld) {
    ADD("LD", card.ld);
  }
  if (card.u0 != DEFAULTS.u0) {
    ADD("UO", card.u0);
  }
  if (card.ucrit != DEFAULTS.ucrit) {
    ADD("UCRIT", card.ucrit);
  }
  if (card.uexp != DEFAULTS.uexp) {
    ADD("UEXP", card.uexp);
  }
  if (card.vmax != DEFAULTS.vmax) {
    ADD("VMAX", card.vmax);
  }
  if (card.neff != DEFAULTS.neff) {
    ADD("NEFF", card.neff);
  }
  if (card.delta != DEFAULTS.delta) {
    ADD("DELTA", card.delta);
  }
  if (card.is != DEFAULTS.is) {
    ADD("IS", card.is);
  }
  if (card.js != DEFAULTS.js) {
    ADD("JS", card.js);
  }
  if (card.pb != DEFAULTS.pb) {
    ADD("PB", card.pb);
  }
  if (card.tnom != DEFAULTS.tnom) {
    ADD("TNOM", card.tnom - 273.15);
  }
  text += spiceChargeText(card.charge);
  return text;
}

/**
 * @brief A LEVEL=3 card as the parameter list of a `.model` line.
 * @note NOT RT-safe: allocates.
 */
[[nodiscard]] inline std::string spiceCardText(const MosfetLevel3Model& card) {
  const MosfetLevel3Model DEFAULTS;
  std::string text = "LEVEL=3";
  const auto ADD = [&text](const char* name, double value) {
    text += std::string(" ") + name + "=" + spiceNumber(value);
  };
  if (card.vto) {
    ADD("VTO", *card.vto);
  }
  if (card.kp) {
    ADD("KP", *card.kp);
  }
  if (card.gamma) {
    ADD("GAMMA", *card.gamma);
  }
  if (card.phi) {
    ADD("PHI", *card.phi);
  }
  if (card.tox != DEFAULTS.tox) {
    ADD("TOX", card.tox);
  }
  if (card.nsub != DEFAULTS.nsub) {
    ADD("NSUB", card.nsub);
  }
  if (card.nss != DEFAULTS.nss) {
    ADD("NSS", card.nss);
  }
  if (card.nfs != DEFAULTS.nfs) {
    ADD("NFS", card.nfs);
  }
  if (card.tpg != DEFAULTS.tpg) {
    text += " TPG=" + std::to_string(card.tpg);
  }
  if (card.xj != DEFAULTS.xj) {
    ADD("XJ", card.xj);
  }
  if (card.ld != DEFAULTS.ld) {
    ADD("LD", card.ld);
  }
  if (card.xl != DEFAULTS.xl) {
    ADD("XL", card.xl);
  }
  if (card.wd != DEFAULTS.wd) {
    ADD("WD", card.wd);
  }
  if (card.xw != DEFAULTS.xw) {
    ADD("XW", card.xw);
  }
  if (card.delvto != DEFAULTS.delvto) {
    ADD("DELVTO", card.delvto);
  }
  if (card.u0 != DEFAULTS.u0) {
    ADD("UO", card.u0);
  }
  if (card.vmax != DEFAULTS.vmax) {
    ADD("VMAX", card.vmax);
  }
  if (card.delta != DEFAULTS.delta) {
    ADD("DELTA", card.delta);
  }
  if (card.theta != DEFAULTS.theta) {
    ADD("THETA", card.theta);
  }
  if (card.eta != DEFAULTS.eta) {
    ADD("ETA", card.eta);
  }
  if (card.kappa != DEFAULTS.kappa) {
    ADD("KAPPA", card.kappa);
  }
  if (card.is != DEFAULTS.is) {
    ADD("IS", card.is);
  }
  if (card.js != DEFAULTS.js) {
    ADD("JS", card.js);
  }
  if (card.pb != DEFAULTS.pb) {
    ADD("PB", card.pb);
  }
  if (card.tnom != DEFAULTS.tnom) {
    ADD("TNOM", card.tnom - 273.15);
  }
  text += spiceChargeText(card.charge);
  return text;
}

/// BSIM3's parameters by their SPICE names.
namespace bsim3_names {

struct BinnedName {
  const char* name;
  MosfetBsim3Binned MosfetBsim3Model::* field;
};

struct OptionalName {
  const char* name;
  MosfetBsim3BinnedOptional MosfetBsim3Model::* field;
};

struct ScalarName {
  const char* name;
  double MosfetBsim3Model::* field;
};

struct GivenName {
  const char* name;
  std::optional<double> MosfetBsim3Model::* field;
};

constexpr auto BINNED = std::to_array<BinnedName>({
    {"xj", &MosfetBsim3Model::xj},           {"nsub", &MosfetBsim3Model::nsub},
    {"ngate", &MosfetBsim3Model::ngate},     {"xt", &MosfetBsim3Model::xt},
    {"vbm", &MosfetBsim3Model::vbm},         {"k3", &MosfetBsim3Model::k3},
    {"k3b", &MosfetBsim3Model::k3b},         {"w0", &MosfetBsim3Model::w0},
    {"nlx", &MosfetBsim3Model::nlx},         {"dvt0", &MosfetBsim3Model::dvt0},
    {"dvt1", &MosfetBsim3Model::dvt1},       {"dvt2", &MosfetBsim3Model::dvt2},
    {"dvt0w", &MosfetBsim3Model::dvt0w},     {"dvt1w", &MosfetBsim3Model::dvt1w},
    {"dvt2w", &MosfetBsim3Model::dvt2w},     {"eta0", &MosfetBsim3Model::eta0},
    {"etab", &MosfetBsim3Model::etab},       {"voff", &MosfetBsim3Model::voff},
    {"nfactor", &MosfetBsim3Model::nfactor}, {"cdsc", &MosfetBsim3Model::cdsc},
    {"cdscb", &MosfetBsim3Model::cdscb},     {"cdscd", &MosfetBsim3Model::cdscd},
    {"cit", &MosfetBsim3Model::cit},         {"ua", &MosfetBsim3Model::ua},
    {"ub", &MosfetBsim3Model::ub},           {"vsat", &MosfetBsim3Model::vsat},
    {"a0", &MosfetBsim3Model::a0},           {"ags", &MosfetBsim3Model::ags},
    {"a1", &MosfetBsim3Model::a1},           {"a2", &MosfetBsim3Model::a2},
    {"b0", &MosfetBsim3Model::b0},           {"b1", &MosfetBsim3Model::b1},
    {"keta", &MosfetBsim3Model::keta},       {"delta", &MosfetBsim3Model::delta},
    {"dwg", &MosfetBsim3Model::dwg},         {"dwb", &MosfetBsim3Model::dwb},
    {"rdsw", &MosfetBsim3Model::rdsw},       {"prwg", &MosfetBsim3Model::prwg},
    {"prwb", &MosfetBsim3Model::prwb},       {"wr", &MosfetBsim3Model::wr},
    {"pclm", &MosfetBsim3Model::pclm},       {"pdiblc1", &MosfetBsim3Model::pdiblc1},
    {"pdiblc2", &MosfetBsim3Model::pdiblc2}, {"pdiblcb", &MosfetBsim3Model::pdiblcb},
    {"drout", &MosfetBsim3Model::drout},     {"pscbe1", &MosfetBsim3Model::pscbe1},
    {"pscbe2", &MosfetBsim3Model::pscbe2},   {"pvag", &MosfetBsim3Model::pvag},
    {"alpha0", &MosfetBsim3Model::alpha0},   {"alpha1", &MosfetBsim3Model::alpha1},
    {"beta0", &MosfetBsim3Model::beta0},     {"kt1", &MosfetBsim3Model::kt1},
    {"kt1l", &MosfetBsim3Model::kt1l},       {"kt2", &MosfetBsim3Model::kt2},
    {"ute", &MosfetBsim3Model::ute},         {"ua1", &MosfetBsim3Model::ua1},
    {"ub1", &MosfetBsim3Model::ub1},         {"at", &MosfetBsim3Model::at},
    {"prt", &MosfetBsim3Model::prt},         {"vfbcv", &MosfetBsim3Model::vfbcv},
    {"noff", &MosfetBsim3Model::noff},       {"voffcv", &MosfetBsim3Model::voffcv},
    {"acde", &MosfetBsim3Model::acde},       {"moin", &MosfetBsim3Model::moin},
    {"clc", &MosfetBsim3Model::clc},         {"cle", &MosfetBsim3Model::cle},
    {"cgsl", &MosfetBsim3Model::cgsl},       {"cgdl", &MosfetBsim3Model::cgdl},
    {"ckappa", &MosfetBsim3Model::ckappa},
});

constexpr auto OPTIONAL = std::to_array<OptionalName>({
    {"nch", &MosfetBsim3Model::nch},
    {"gamma1", &MosfetBsim3Model::gamma1},
    {"gamma2", &MosfetBsim3Model::gamma2},
    {"vbx", &MosfetBsim3Model::vbx},
    {"vth0", &MosfetBsim3Model::vth0},
    {"vfb", &MosfetBsim3Model::vfb},
    {"k1", &MosfetBsim3Model::k1},
    {"k2", &MosfetBsim3Model::k2},
    {"dsub", &MosfetBsim3Model::dsub},
    {"u0", &MosfetBsim3Model::u0},
    {"uc", &MosfetBsim3Model::uc},
    {"uc1", &MosfetBsim3Model::uc1},
    {"cf", &MosfetBsim3Model::cf},
});

/// Parameters the model derives from others when the card leaves them out.
constexpr auto GIVEN = std::to_array<GivenName>({
    {"dlc", &MosfetBsim3Model::dlc},
    {"llc", &MosfetBsim3Model::llc},
    {"lwc", &MosfetBsim3Model::lwc},
    {"lwlc", &MosfetBsim3Model::lwlc},
    {"dwc", &MosfetBsim3Model::dwc},
    {"wlc", &MosfetBsim3Model::wlc},
    {"wwc", &MosfetBsim3Model::wwc},
    {"wwlc", &MosfetBsim3Model::wwlc},
    {"cgso", &MosfetBsim3Model::cgso},
    {"cgdo", &MosfetBsim3Model::cgdo},
    {"cgbo", &MosfetBsim3Model::cgbo},
    {"cjswg", &MosfetBsim3Model::cjswg},
    {"mjswg", &MosfetBsim3Model::mjswg},
    {"pbswg", &MosfetBsim3Model::pbswg},
});

constexpr auto SCALARS = std::to_array<ScalarName>({
    {"tox", &MosfetBsim3Model::tox},       {"lint", &MosfetBsim3Model::lint},
    {"ll", &MosfetBsim3Model::ll},         {"lln", &MosfetBsim3Model::lln},
    {"lw", &MosfetBsim3Model::lw},         {"lwn", &MosfetBsim3Model::lwn},
    {"lwl", &MosfetBsim3Model::lwl},       {"wint", &MosfetBsim3Model::wint},
    {"wl", &MosfetBsim3Model::wl},         {"wln", &MosfetBsim3Model::wln},
    {"ww", &MosfetBsim3Model::ww},         {"wwn", &MosfetBsim3Model::wwn},
    {"wwl", &MosfetBsim3Model::wwl},       {"xl", &MosfetBsim3Model::xl},
    {"xw", &MosfetBsim3Model::xw},         {"js", &MosfetBsim3Model::js},
    {"jsw", &MosfetBsim3Model::jsw},       {"nj", &MosfetBsim3Model::nj},
    {"xti", &MosfetBsim3Model::xti},       {"ijth", &MosfetBsim3Model::ijth},
    {"xpart", &MosfetBsim3Model::xpart},   {"cj", &MosfetBsim3Model::cj},
    {"mj", &MosfetBsim3Model::mj},         {"pb", &MosfetBsim3Model::pb},
    {"cjsw", &MosfetBsim3Model::cjsw},     {"mjsw", &MosfetBsim3Model::mjsw},
    {"pbsw", &MosfetBsim3Model::pbsw},     {"tcj", &MosfetBsim3Model::tcj},
    {"tcjsw", &MosfetBsim3Model::tcjsw},   {"tcjswg", &MosfetBsim3Model::tcjswg},
    {"tpb", &MosfetBsim3Model::tpb},       {"tpbsw", &MosfetBsim3Model::tpbsw},
    {"tpbswg", &MosfetBsim3Model::tpbswg},
});

} // namespace bsim3_names

/**
 * @brief A BSIM3v3.3 card as the parameter list of a `.model` line, the
 *        binning coefficients under their L, W and P names.
 * @note NOT RT-safe: allocates.
 */
[[nodiscard]] inline std::string spiceCardText(const MosfetBsim3Model& card) {
  const MosfetBsim3Model DEFAULTS;
  std::string text = "LEVEL=8 VERSION=3.3.0";
  const auto ADD = [&text](const std::string& name, double value) {
    text += " " + name + "=" + spiceNumber(value);
  };
  const auto ADD_COEFFICIENTS = [&ADD](const char* name, double l, double w, double p) {
    if (l != 0.0) {
      ADD(std::string("l") + name, l);
    }
    if (w != 0.0) {
      ADD(std::string("w") + name, w);
    }
    if (p != 0.0) {
      ADD(std::string("p") + name, p);
    }
  };
  if (card.mobMod != DEFAULTS.mobMod) {
    text += " mobmod=" + std::to_string(card.mobMod);
  }
  if (card.binUnit != DEFAULTS.binUnit) {
    text += " binunit=" + std::to_string(card.binUnit);
  }
  if (card.capMod != DEFAULTS.capMod) {
    text += " capmod=" + std::to_string(card.capMod);
  }
  if (card.toxm) {
    ADD("toxm", *card.toxm);
  }
  if (card.tnom != DEFAULTS.tnom) {
    ADD("tnom", card.tnom - 273.15);
  }
  for (const bsim3_names::ScalarName& s : bsim3_names::SCALARS) {
    if (card.*s.field != DEFAULTS.*s.field) {
      ADD(s.name, card.*s.field);
    }
  }
  for (const bsim3_names::BinnedName& b : bsim3_names::BINNED) {
    const MosfetBsim3Binned& value = card.*b.field;
    if (value.value != (DEFAULTS.*b.field).value) {
      ADD(b.name, value.value);
    }
    ADD_COEFFICIENTS(b.name, value.l, value.w, value.p);
  }
  for (const bsim3_names::OptionalName& o : bsim3_names::OPTIONAL) {
    const MosfetBsim3BinnedOptional& value = card.*o.field;
    if (value.value) {
      ADD(o.name, *value.value);
    }
    ADD_COEFFICIENTS(o.name, value.l, value.w, value.p);
  }
  for (const bsim3_names::GivenName& g : bsim3_names::GIVEN) {
    if (card.*g.field) {
      ADD(g.name, *(card.*g.field));
    }
  }
  return text;
}

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_MOSFETSPICECARD_HPP
