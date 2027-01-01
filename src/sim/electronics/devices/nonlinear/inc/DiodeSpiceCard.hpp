#ifndef APEX_DIODESPICECARD_HPP
#define APEX_DIODESPICECARD_HPP
/**
 * @file DiodeSpiceCard.hpp
 * @brief A diode model card as SPICE text: the parameter list of a `.model D`
 *        line, for running the same card in an external simulator.
 *
 * The list names every parameter that is not at its default, so that a
 * reader's defaults stand where the card's do, and is empty for a card at
 * its defaults. Numbers are written with the fewest digits that read back
 * as the same value. TNOM is in kelvin on a card and in degrees Celsius in
 * the text.
 *
 * @note NOT RT-safe: allocates.
 */

#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpiceModel.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <optional>
#include <string>

namespace sim::electronics::devices::nonlinear {

/**
 * @brief A diode card as the parameter list of a `.model D` line.
 * @note NOT RT-safe: allocates.
 */
[[nodiscard]] inline std::string spiceCardText(const DiodeSpiceModel& card) {
  const DiodeSpiceModel DEFAULTS;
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
  ADD("N", card.n, DEFAULTS.n);
  ADD("RS", card.rs, DEFAULTS.rs);
  GIVEN("BV", card.bv);
  ADD("IBV", card.ibv, DEFAULTS.ibv);
  GIVEN("NBV", card.nbv);
  GIVEN("IKF", card.ikf);
  GIVEN("IKR", card.ikr);
  ADD("CJO", card.cjo, DEFAULTS.cjo);
  ADD("VJ", card.vj, DEFAULTS.vj);
  ADD("M", card.m, DEFAULTS.m);
  ADD("FC", card.fc, DEFAULTS.fc);
  ADD("TT", card.tt, DEFAULTS.tt);
  ADD("EG", card.eg, DEFAULTS.eg);
  ADD("XTI", card.xti, DEFAULTS.xti);
  if (card.tnom != DEFAULTS.tnom) {
    NAME("TNOM", card.tnom - 273.15);
  }
  return text;
}

} // namespace sim::electronics::devices::nonlinear

#endif // APEX_DIODESPICECARD_HPP
