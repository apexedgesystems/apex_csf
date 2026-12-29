/**
 * @file MosfetSpiceCard_uTest.cpp
 * @brief Unit tests for the MOSFET cards as SPICE text and for their equality.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <gtest/gtest.h>

#include <string>

using sim::electronics::devices::nonlinear::MosfetBsim3Model;
using sim::electronics::devices::nonlinear::MosfetLevel2Model;
using sim::electronics::devices::nonlinear::MosfetLevel3Model;
using sim::electronics::devices::nonlinear::spiceCardText;
using sim::electronics::devices::nonlinear::spiceNumber;

/** @test A number is written with the fewest digits that read back as the same value. */
TEST(MosfetSpiceCardTest, NumberIsTheShortestTextThatReadsBackTheSame) {
  EXPECT_EQ(spiceNumber(0.1), "0.1");
  EXPECT_EQ(spiceNumber(-2.5e-7), "-2.5e-07");
  const double THIRD = 1.0 / 3.0;
  EXPECT_EQ(std::stod(spiceNumber(THIRD)), THIRD);
}

/** @test A card at its defaults is its level alone, so that the reader's defaults stand. */
TEST(MosfetSpiceCardTest, CardAtItsDefaultsIsItsLevelAlone) {
  EXPECT_EQ(spiceCardText(MosfetLevel2Model{}), "LEVEL=2");
  EXPECT_EQ(spiceCardText(MosfetLevel3Model{}), "LEVEL=3");
  EXPECT_EQ(spiceCardText(MosfetBsim3Model{}), "LEVEL=8 VERSION=3.3.0");
}

/** @test The polarity is not in the list: it is the NMOS or PMOS before it on the line. */
TEST(MosfetSpiceCardTest, PolarityIsNotInTheList) {
  MosfetLevel2Model level2;
  level2.pChannel = true;
  MosfetLevel3Model level3;
  level3.pChannel = true;
  MosfetBsim3Model bsim3;
  bsim3.pChannel = true;
  EXPECT_EQ(spiceCardText(level2), "LEVEL=2");
  EXPECT_EQ(spiceCardText(level3), "LEVEL=3");
  EXPECT_EQ(spiceCardText(bsim3), "LEVEL=8 VERSION=3.3.0");
}

/** @test A Level 2 card names what is given and what is off its default: an optional
 *  parameter once it holds a value (a zero too), the gate type as an integer, and the
 *  nominal temperature in degrees Celsius. */
TEST(MosfetSpiceCardTest, Level2CardNamesWhatIsGivenOrOffItsDefault) {
  MosfetLevel2Model card;
  card.vto = 0.0;
  card.kp = 2.5e-5;
  card.lambda = 0.02;
  card.tpg = -1;
  card.u0 = 650.0;
  card.tnom = 323.15;
  EXPECT_EQ(spiceCardText(card), "LEVEL=2 VTO=0 KP=2.5e-05 LAMBDA=0.02 TPG=-1 UO=650 TNOM=50");
}

/** @test A Level 3 card likewise, with the level's own parameters. */
TEST(MosfetSpiceCardTest, Level3CardNamesWhatIsGivenOrOffItsDefault) {
  MosfetLevel3Model card;
  card.vto = 0.0;
  card.gamma = 0.4;
  card.phi = 0.65;
  card.theta = 0.05;
  card.eta = 0.01;
  card.kappa = 0.5;
  EXPECT_EQ(spiceCardText(card), "LEVEL=3 VTO=0 GAMMA=0.4 PHI=0.65 THETA=0.05 ETA=0.01 KAPPA=0.5");
}

/** @test A BSIM3 card names a size-scaled parameter by its name and its three coefficients
 *  by that name after L, W and P, each only where it is off its default; an optional one
 *  once it holds a value; the integers as integers; the nominal temperature in degrees
 *  Celsius. */
TEST(MosfetSpiceCardTest, Bsim3CardNamesValuesAndBinningCoefficients) {
  MosfetBsim3Model card;
  card.mobMod = 2;
  card.tnom = 323.15;
  card.tox = 9.0e-9;
  card.vth0.value = 0.7;
  card.vth0.l = 0.01;
  card.k1.w = -0.02;
  card.vsat.value = 9.0e4;
  card.vsat.p = 3.0;
  const std::string TEXT = spiceCardText(card);
  EXPECT_EQ(TEXT, "LEVEL=8 VERSION=3.3.0 mobmod=2 tnom=50 tox=9e-09 vsat=90000 pvsat=3 vth0=0.7 "
                  "lvth0=0.01 wk1=-0.02");
}

/** @test A BSIM3 card names the parameters of the charge likewise: the form and division of
 *  the channel's charge, an overlap or offset once it is given, and the junctions'. */
TEST(MosfetSpiceCardTest, Bsim3CardNamesTheChargesParameters) {
  MosfetBsim3Model card;
  card.capMod = 2;
  card.xpart = 0.5;
  card.cj = 9.0e-4;
  card.pbsw = 0.8;
  card.tcjswg = 1.0e-3;
  card.noff = {2.0, 0.0, 0.1, 0.0};
  card.ckappa.value = 0.4;
  card.cf.value = 1.0e-10;
  card.cf.l = 2.0e-12;
  card.dlc = 2.0e-8;
  card.cgso = 0.0;
  card.mjswg = 0.4;
  EXPECT_EQ(spiceCardText(card),
            "LEVEL=8 VERSION=3.3.0 capmod=2 xpart=0.5 cj=9e-04 pbsw=0.8 tcjswg=0.001 noff=2 "
            "wnoff=0.1 ckappa=0.4 cf=1e-10 lcf=2e-12 dlc=2e-08 cgso=0 mjswg=0.4");

  // Every parameter of the charge under its SPICE name. The values tell the names apart; they
  // are no device's.
  MosfetBsim3Model all;
  all.xpart = 0.4;
  all.cj = 0.002;
  all.mj = 0.41;
  all.pb = 0.81;
  all.cjsw = 0.003;
  all.mjsw = 0.31;
  all.pbsw = 0.71;
  all.tcj = 0.011;
  all.tcjsw = 0.012;
  all.tcjswg = 0.013;
  all.tpb = 0.014;
  all.tpbsw = 0.015;
  all.tpbswg = 0.016;
  all.vfbcv.value = -0.9;
  all.noff.value = 1.1;
  all.voffcv.value = 0.02;
  all.acde.value = 1.2;
  all.moin.value = 14.0;
  all.clc.value = 0.004;
  all.cle.value = 0.5;
  all.cgsl.value = 0.005;
  all.cgdl.value = 0.006;
  all.ckappa.value = 0.7;
  all.cf.value = 0.007;
  all.dlc = 0.021;
  all.llc = 0.022;
  all.lwc = 0.023;
  all.lwlc = 0.024;
  all.dwc = 0.025;
  all.wlc = 0.026;
  all.wwc = 0.027;
  all.wwlc = 0.028;
  all.cgso = 0.031;
  all.cgdo = 0.032;
  all.cgbo = 0.033;
  all.cjswg = 0.034;
  all.mjswg = 0.35;
  all.pbswg = 0.36;
  EXPECT_EQ(spiceCardText(all),
            "LEVEL=8 VERSION=3.3.0 xpart=0.4 cj=0.002 mj=0.41 pb=0.81 cjsw=0.003 mjsw=0.31 "
            "pbsw=0.71 tcj=0.011 tcjsw=0.012 tcjswg=0.013 tpb=0.014 tpbsw=0.015 tpbswg=0.016 "
            "vfbcv=-0.9 noff=1.1 voffcv=0.02 acde=1.2 moin=14 clc=0.004 cle=0.5 cgsl=0.005 "
            "cgdl=0.006 ckappa=0.7 cf=0.007 dlc=0.021 llc=0.022 lwc=0.023 lwlc=0.024 dwc=0.025 "
            "wlc=0.026 wwc=0.027 wwlc=0.028 cgso=0.031 cgdo=0.032 cgbo=0.033 cjswg=0.034 "
            "mjswg=0.35 pbswg=0.36");

  // A given value that equals what the model would derive is still a given one.
  MosfetBsim3Model other;
  other.cgbo = 0.0;
  EXPECT_NE(other, MosfetBsim3Model{});
  EXPECT_EQ(spiceCardText(other), "LEVEL=8 VERSION=3.3.0 cgbo=0");
}

/** @test Two cards are equal when every parameter is, the polarity and an optional
 *  parameter's being given included. */
TEST(MosfetSpiceCardTest, CardsAreEqualWhenEveryParameterIs) {
  MosfetLevel2Model level2;
  EXPECT_EQ(level2, MosfetLevel2Model{});
  level2.vto = 0.0;
  EXPECT_NE(level2, MosfetLevel2Model{});

  MosfetLevel3Model level3;
  EXPECT_EQ(level3, MosfetLevel3Model{});
  level3.pChannel = true;
  EXPECT_NE(level3, MosfetLevel3Model{});

  MosfetBsim3Model bsim3;
  EXPECT_EQ(bsim3, MosfetBsim3Model{});
  bsim3.vth0.w = 1.0e-3;
  EXPECT_NE(bsim3, MosfetBsim3Model{});
  bsim3 = MosfetBsim3Model{};
  bsim3.vsat.p = 1.0;
  EXPECT_NE(bsim3, MosfetBsim3Model{});
}

/**
 * @test The charge-storage parameters of a LEVEL=2 and a LEVEL=3 card are written when they
 *       are not at their defaults, after the rest. A CBD or CBS the card gives is written
 *       whatever its value: given as zero it stands in for CJ times the area.
 */
TEST(MosfetSpiceCardTest, ChargeParametersFollowTheRest) {
  MosfetLevel2Model level2;
  level2.charge.cgso = 3e-10;
  level2.charge.cgdo = 4e-10;
  level2.charge.cgbo = 5e-10;
  level2.charge.cj = 2e-4;
  level2.charge.cjsw = 1e-9;
  level2.charge.mj = 0.4;
  level2.charge.mjsw = 0.25;
  level2.charge.fc = 0.6;
  EXPECT_EQ(spiceCardText(level2),
            "LEVEL=2 CGSO=3e-10 CGDO=4e-10 CGBO=5e-10 CJ=2e-04 CJSW=1e-09 MJ=0.4 MJSW=0.25 FC=0.6");

  MosfetLevel3Model level3;
  level3.charge.cbd = 7e-15;
  level3.charge.cbs = 0.0;
  EXPECT_EQ(spiceCardText(level3), "LEVEL=3 CBD=7e-15 CBS=0");
  level3.charge.cbd = 0.0;
  level3.charge.cbs = 6e-15;
  EXPECT_EQ(spiceCardText(level3), "LEVEL=3 CBD=0 CBS=6e-15");
  EXPECT_NE(level3, MosfetLevel3Model{});
}
