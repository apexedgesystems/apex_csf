/**
 * @file JfetSpiceCard_uTest.cpp
 * @brief Unit tests for a junction field-effect transistor card as SPICE text.
 */

#include "src/sim/electronics/devices/nonlinear/inc/JfetSpiceCard.hpp"

#include <gtest/gtest.h>

#include <string>

using sim::electronics::devices::nonlinear::JfetSpiceModel;
using sim::electronics::devices::nonlinear::spiceCardText;
using sim::electronics::devices::nonlinear::spiceTypeWord;

/** @test A card at its defaults is an empty list, so that the reader's defaults stand. */
TEST(JfetSpiceCardTest, CardAtItsDefaultsIsEmpty) {
  EXPECT_EQ(spiceCardText(JfetSpiceModel{}), "");
}

/** @test The type word is NJF or PJF, and the type is not in the parameter list. */
TEST(JfetSpiceCardTest, TypeWordIsNjfOrPjf) {
  JfetSpiceModel card;
  EXPECT_STREQ(spiceTypeWord(card), "NJF");
  card.pChannel = true;
  EXPECT_STREQ(spiceTypeWord(card), "PJF");
  EXPECT_EQ(spiceCardText(card), "");
}

/** @test A parameter off its default is named, in the card's order, one space apart. */
TEST(JfetSpiceCardTest, ParametersOffTheirDefaultsAreNamed) {
  JfetSpiceModel card;
  card.vto = -3.1;
  card.beta = 1.3e-3;
  card.lambda = 0.004;
  card.b = 0.7;
  card.rd = 12.0;
  card.rs = 9.0;
  card.is = 2.1e-13;
  EXPECT_EQ(spiceCardText(card), "VTO=-3.1 BETA=0.0013 LAMBDA=0.004 B=0.7 RD=12 RS=9 IS=2.1e-13");

  card = JfetSpiceModel{};
  card.cgs = 4.0e-12;
  card.cgd = 1.6e-12;
  card.pb = 0.8;
  card.fc = 0.4;
  card.tcv = 2.5e-3;
  card.bex = -1.5;
  card.eg = 1.05;
  EXPECT_EQ(spiceCardText(card), "CGS=4e-12 CGD=1.6e-12 PB=0.8 FC=0.4 TCV=0.0025 BEX=-1.5 EG=1.05");
}

/** @test A parameter named alone leaves every other one out. */
TEST(JfetSpiceCardTest, EachParameterIsNamedByItsOwnValue) {
  struct One {
    double JfetSpiceModel::* field;
    double value;
    const char* text;
  };
  for (const One& one :
       {One{&JfetSpiceModel::vto, -1.0, "VTO=-1"}, One{&JfetSpiceModel::beta, 2.0e-4, "BETA=2e-04"},
        One{&JfetSpiceModel::lambda, 0.01, "LAMBDA=0.01"}, One{&JfetSpiceModel::b, 0.5, "B=0.5"},
        One{&JfetSpiceModel::rd, 3.0, "RD=3"}, One{&JfetSpiceModel::rs, 4.0, "RS=4"},
        One{&JfetSpiceModel::is, 1.0e-12, "IS=1e-12"},
        One{&JfetSpiceModel::cgs, 1.0e-12, "CGS=1e-12"},
        One{&JfetSpiceModel::cgd, 2.0e-12, "CGD=2e-12"}, One{&JfetSpiceModel::pb, 0.7, "PB=0.7"},
        One{&JfetSpiceModel::fc, 0.6, "FC=0.6"}, One{&JfetSpiceModel::tcv, 0.001, "TCV=0.001"},
        One{&JfetSpiceModel::bex, 1.0, "BEX=1"}, One{&JfetSpiceModel::eg, 1.2, "EG=1.2"}}) {
    JfetSpiceModel card;
    card.*one.field = one.value;
    EXPECT_EQ(spiceCardText(card), one.text);
  }
}

/** @test A parameter the card may leave out is named once it holds a value, a zero too. */
TEST(JfetSpiceCardTest, GivenParametersAreNamedWhateverTheirValue) {
  JfetSpiceModel card;
  card.vtotc = -2.5e-3;
  card.betatce = 0.0;
  card.xti = 3.0;
  EXPECT_EQ(spiceCardText(card), "VTOTC=-0.0025 BETATCE=0 XTI=3");

  card = JfetSpiceModel{};
  card.vtotc = 0.0;
  EXPECT_EQ(spiceCardText(card), "VTOTC=0");
  card = JfetSpiceModel{};
  card.betatce = -0.5;
  EXPECT_EQ(spiceCardText(card), "BETATCE=-0.5");
  card = JfetSpiceModel{};
  card.xti = 0.0;
  EXPECT_EQ(spiceCardText(card), "XTI=0");
}

/** @test The nominal temperature is in kelvin on the card and in degrees Celsius in the text. */
TEST(JfetSpiceCardTest, NominalTemperatureIsWrittenInCelsius) {
  JfetSpiceModel card;
  card.tnom = 323.15;
  EXPECT_EQ(spiceCardText(card), "TNOM=50");
}
