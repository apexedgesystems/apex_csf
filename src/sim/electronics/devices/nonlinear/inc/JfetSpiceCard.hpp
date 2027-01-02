#ifndef APEX_JFETSPICECARD_HPP
#define APEX_JFETSPICECARD_HPP
/**
 * @file JfetSpiceCard.hpp
 * @brief A junction field-effect transistor model card as SPICE text: the
 *        type word and the parameter list of a `.model` line, for running
 *        the same card in an external simulator.
 *
 * The list names every parameter that is not at its default, so that a
 * reader's defaults stand where the card's do, and is empty for a card at
 * its defaults. Numbers are written with the fewest digits that read back
 * as the same value. TNOM is in kelvin on a card and in degrees Celsius in
 * the text.
 *
 * @note NOT RT-safe: allocates.
 */

#include "src/sim/electronics/devices/nonlinear/inc/JfetSpiceModel.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <optional>
#include <string>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief The type word of a transistor card's `.model` line: NJF or PJF.
 * @note RT-safe.
 */
[[nodiscard]] inline const char* spiceTypeWord(const JfetSpiceModel& card) noexcept {
  return card.pChannel ? "PJF" : "NJF";
}

/**
 * @brief A transistor card as the parameter list of a `.model` line.
 * @note NOT RT-safe: allocates.
 */
[[nodiscard]] inline std::string spiceCardText(const JfetSpiceModel& card) {
  const JfetSpiceModel DEFAULTS;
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
  ADD("VTO", card.vto, DEFAULTS.vto);
  ADD("BETA", card.beta, DEFAULTS.beta);
  ADD("LAMBDA", card.lambda, DEFAULTS.lambda);
  ADD("B", card.b, DEFAULTS.b);
  ADD("RD", card.rd, DEFAULTS.rd);
  ADD("RS", card.rs, DEFAULTS.rs);
  ADD("IS", card.is, DEFAULTS.is);
  ADD("CGS", card.cgs, DEFAULTS.cgs);
  ADD("CGD", card.cgd, DEFAULTS.cgd);
  ADD("PB", card.pb, DEFAULTS.pb);
  ADD("FC", card.fc, DEFAULTS.fc);
  ADD("TCV", card.tcv, DEFAULTS.tcv);
  GIVEN("VTOTC", card.vtotc);
  ADD("BEX", card.bex, DEFAULTS.bex);
  GIVEN("BETATCE", card.betatce);
  ADD("EG", card.eg, DEFAULTS.eg);
  GIVEN("XTI", card.xti);
  if (card.tnom != DEFAULTS.tnom) {
    NAME("TNOM", card.tnom - 273.15);
  }
  return text;
}

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_JFETSPICECARD_HPP
