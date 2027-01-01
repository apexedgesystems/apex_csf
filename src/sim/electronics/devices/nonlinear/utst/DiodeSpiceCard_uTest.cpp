/**
 * @file DiodeSpiceCard_uTest.cpp
 * @brief Unit tests for a diode card as SPICE text.
 */

#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpiceCard.hpp"

#include <gtest/gtest.h>

#include <string>

using sim::electronics::devices::nonlinear::DiodeSpiceModel;
using sim::electronics::devices::nonlinear::spiceCardText;

/** @test A card at its defaults is an empty list, so that the reader's defaults stand. */
TEST(DiodeSpiceCardTest, CardAtItsDefaultsIsEmpty) {
  EXPECT_EQ(spiceCardText(DiodeSpiceModel{}), "");
}

/** @test A parameter off its default is named, in the card's order, one space apart. */
TEST(DiodeSpiceCardTest, ParametersOffTheirDefaultsAreNamed) {
  DiodeSpiceModel card;
  card.is = 2.5e-9;
  card.n = 1.8;
  card.rs = 0.6;
  card.cjo = 4.0e-12;
  card.vj = 0.6;
  card.m = 0.33;
  card.fc = 0.4;
  card.tt = 6.0e-9;
  card.eg = 0.69;
  card.xti = 2.0;
  card.ibv = 5.0e-6;
  EXPECT_EQ(spiceCardText(card), "IS=2.5e-09 N=1.8 RS=0.6 IBV=5e-06 CJO=4e-12 VJ=0.6 M=0.33 FC=0.4 "
                                 "TT=6e-09 EG=0.69 XTI=2");
}

/** @test A parameter the card may leave out is named once it holds a value, a zero too. */
TEST(DiodeSpiceCardTest, GivenParametersAreNamedWhateverTheirValue) {
  DiodeSpiceModel card;
  card.bv = 75.0;
  card.nbv = 2.4;
  card.ikf = 2.0e-3;
  card.ikr = 0.0;
  EXPECT_EQ(spiceCardText(card), "BV=75 NBV=2.4 IKF=0.002 IKR=0");
}

/** @test The nominal temperature is in kelvin on the card and in degrees Celsius in the text. */
TEST(DiodeSpiceCardTest, NominalTemperatureIsWrittenInCelsius) {
  DiodeSpiceModel card;
  card.tnom = 323.15;
  EXPECT_EQ(spiceCardText(card), "TNOM=50");
}
