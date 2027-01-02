#ifndef APEX_BJTSPICECARD_HPP
#define APEX_BJTSPICECARD_HPP
/**
 * @file BjtSpiceCard.hpp
 * @brief A bipolar transistor model card as SPICE text: the type word and the
 *        parameter list of a `.model` line, for running the same card in an
 *        external simulator.
 *
 * The list names every parameter that is not at its default, so that a
 * reader's defaults stand where the card's do, and is empty for a card at
 * its defaults. Numbers are written with the fewest digits that read back
 * as the same value. TNOM is in kelvin on a card and in degrees Celsius in
 * the text.
 *
 * @note NOT RT-safe: allocates.
 */

#include "src/sim/electronics/devices/nonlinear/inc/BjtSpiceModel.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <optional>
#include <string>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief The type word of a transistor card's `.model` line: NPN or PNP.
 * @note RT-safe.
 */
[[nodiscard]] inline const char* spiceTypeWord(const BjtSpiceModel& card) noexcept {
  return card.pnp ? "PNP" : "NPN";
}

/**
 * @brief A transistor card as the parameter list of a `.model` line.
 * @note NOT RT-safe: allocates.
 */
[[nodiscard]] inline std::string spiceCardText(const BjtSpiceModel& card) {
  const BjtSpiceModel DEFAULTS;
  std::string text;
  const auto NAME = [&text](const char* name, double value) {
    if (!text.empty()) {
      text += " ";
    }
    text += std::string(name) + "=" + spiceNumber(value);
  };
  const auto ADD = [&NAME](const char* name, double value, double byDefault) {
    if (value != byDefault) {
      NAME(name, value);
    }
  };
  const auto GIVEN = [&NAME](const char* name, const std::optional<double>& value) {
    if (value) {
      NAME(name, *value);
    }
  };
  ADD("IS", card.is, DEFAULTS.is);
  ADD("BF", card.bf, DEFAULTS.bf);
  ADD("NF", card.nf, DEFAULTS.nf);
  GIVEN("VAF", card.vaf);
  GIVEN("IKF", card.ikf);
  GIVEN("NKF", card.nkf);
  ADD("ISE", card.ise, DEFAULTS.ise);
  ADD("NE", card.ne, DEFAULTS.ne);
  ADD("BR", card.br, DEFAULTS.br);
  ADD("NR", card.nr, DEFAULTS.nr);
  GIVEN("VAR", card.var);
  GIVEN("IKR", card.ikr);
  ADD("ISC", card.isc, DEFAULTS.isc);
  ADD("NC", card.nc, DEFAULTS.nc);
  ADD("RB", card.rb, DEFAULTS.rb);
  ADD("IRB", card.irb, DEFAULTS.irb);
  GIVEN("RBM", card.rbm);
  ADD("RE", card.re, DEFAULTS.re);
  ADD("RC", card.rc, DEFAULTS.rc);
  ADD("CJE", card.cje, DEFAULTS.cje);
  ADD("VJE", card.vje, DEFAULTS.vje);
  ADD("MJE", card.mje, DEFAULTS.mje);
  ADD("TF", card.tf, DEFAULTS.tf);
  ADD("XTF", card.xtf, DEFAULTS.xtf);
  GIVEN("VTF", card.vtf);
  ADD("ITF", card.itf, DEFAULTS.itf);
  ADD("CJC", card.cjc, DEFAULTS.cjc);
  ADD("VJC", card.vjc, DEFAULTS.vjc);
  ADD("MJC", card.mjc, DEFAULTS.mjc);
  ADD("XCJC", card.xcjc, DEFAULTS.xcjc);
  ADD("TR", card.tr, DEFAULTS.tr);
  ADD("FC", card.fc, DEFAULTS.fc);
  ADD("XTB", card.xtb, DEFAULTS.xtb);
  ADD("EG", card.eg, DEFAULTS.eg);
  ADD("XTI", card.xti, DEFAULTS.xti);
  if (card.tnom != DEFAULTS.tnom) {
    NAME("TNOM", card.tnom - 273.15);
  }
  return text;
}

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_BJTSPICECARD_HPP
