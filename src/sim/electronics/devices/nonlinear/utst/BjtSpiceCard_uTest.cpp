/**
 * @file BjtSpiceCard_uTest.cpp
 * @brief Unit tests for a bipolar transistor card as SPICE text.
 */

#include "src/sim/electronics/devices/nonlinear/inc/BjtSpiceCard.hpp"

#include <gtest/gtest.h>

#include <string>

using sim::electronics::devices::nonlinear::BjtSpiceModel;
using sim::electronics::devices::nonlinear::spiceCardText;
using sim::electronics::devices::nonlinear::spiceTypeWord;

/** @test A card at its defaults is an empty list, so that the reader's defaults stand. */
TEST(BjtSpiceCardTest, CardAtItsDefaultsIsEmpty) { EXPECT_EQ(spiceCardText(BjtSpiceModel{}), ""); }

/** @test The type word is NPN or PNP, and the type is not in the parameter list. */
TEST(BjtSpiceCardTest, TypeWordIsNpnOrPnp) {
  BjtSpiceModel card;
  EXPECT_STREQ(spiceTypeWord(card), "NPN");
  card.pnp = true;
  EXPECT_STREQ(spiceTypeWord(card), "PNP");
  EXPECT_EQ(spiceCardText(card), "");
}

/** @test A parameter off its default is named, in the card's order, one space apart. */
TEST(BjtSpiceCardTest, ParametersOffTheirDefaultsAreNamed) {
  BjtSpiceModel card;
  card.is = 1.4e-14;
  card.bf = 255.0;
  card.nf = 1.02;
  card.ise = 1.4e-14;
  card.ne = 1.31;
  card.br = 6.1;
  card.nr = 1.01;
  card.isc = 3.0e-13;
  card.nc = 1.9;
  EXPECT_EQ(spiceCardText(card),
            "IS=1.4e-14 BF=255 NF=1.02 ISE=1.4e-14 NE=1.31 BR=6.1 NR=1.01 ISC=3e-13 NC=1.9");

  card = BjtSpiceModel{};
  card.rb = 10.0;
  card.irb = 2.0e-5;
  card.re = 0.4;
  card.rc = 1.0;
  card.cje = 2.2e-11;
  card.vje = 0.71;
  card.mje = 0.38;
  card.tf = 4.1e-10;
  card.xtf = 3.0;
  card.itf = 0.6;
  EXPECT_EQ(spiceCardText(card), "RB=10 IRB=2e-05 RE=0.4 RC=1 CJE=2.2e-11 VJE=0.71 MJE=0.38 "
                                 "TF=4.1e-10 XTF=3 ITF=0.6");

  card = BjtSpiceModel{};
  card.cjc = 7.3e-12;
  card.vjc = 0.68;
  card.mjc = 0.34;
  card.xcjc = 0.6;
  card.tr = 4.6e-8;
  card.fc = 0.4;
  card.xtb = 1.5;
  card.eg = 1.05;
  card.xti = 2.4;
  EXPECT_EQ(spiceCardText(card),
            "CJC=7.3e-12 VJC=0.68 MJC=0.34 XCJC=0.6 TR=4.6e-08 FC=0.4 XTB=1.5 EG=1.05 XTI=2.4");
}

/** @test A parameter the card may leave out is named once it holds a value, a zero too. */
TEST(BjtSpiceCardTest, GivenParametersAreNamedWhateverTheirValue) {
  BjtSpiceModel card;
  card.vaf = 74.0;
  card.ikf = 0.28;
  card.nkf = 0.5;
  card.var = 0.0;
  card.ikr = 0.012;
  card.rbm = 2.5;
  card.vtf = 1.7;
  EXPECT_EQ(spiceCardText(card), "VAF=74 IKF=0.28 NKF=0.5 VAR=0 IKR=0.012 RBM=2.5 VTF=1.7");
}

/** @test The nominal temperature is in kelvin on the card and in degrees Celsius in the text. */
TEST(BjtSpiceCardTest, NominalTemperatureIsWrittenInCelsius) {
  BjtSpiceModel card;
  card.tnom = 323.15;
  EXPECT_EQ(spiceCardText(card), "TNOM=50");
}
