/**
 * @file MosfetCharge_uTest.cpp
 * @brief Unit tests for the charge a LEVEL=2 or LEVEL=3 MOSFET stores: Meyer's gate
 *        capacitances, the bulk junctions' depletion charge, their preparation, and the
 *        branches they make over a step in time.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetCharge.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3.hpp"

#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::devices::nonlinear::declareMosfetEntries;
using sim::electronics::devices::nonlinear::declareMosfetGateEntries;
using sim::electronics::devices::nonlinear::depletionCharge;
using sim::electronics::devices::nonlinear::gateCapacitancesAt;
using sim::electronics::devices::nonlinear::meyerCapacitances;
using sim::electronics::devices::nonlinear::MosfetChargeBranch;
using sim::electronics::devices::nonlinear::MosfetChargeCarried;
using sim::electronics::devices::nonlinear::mosfetChargeCarryOn;
using sim::electronics::devices::nonlinear::MosfetChargeDevice;
using sim::electronics::devices::nonlinear::MosfetChargeGeometry;
using sim::electronics::devices::nonlinear::MosfetChargeHeld;
using sim::electronics::devices::nonlinear::mosfetChargeHistory;
using sim::electronics::devices::nonlinear::MosfetChargeModel;
using sim::electronics::devices::nonlinear::MosfetChargeRule;
using sim::electronics::devices::nonlinear::MosfetChargeState;
using sim::electronics::devices::nonlinear::mosfetChargeStateAt;
using sim::electronics::devices::nonlinear::mosfetChargeStep;
using sim::electronics::devices::nonlinear::MosfetChargeStep;
using sim::electronics::devices::nonlinear::MosfetEntries;
using sim::electronics::devices::nonlinear::MosfetFoldedStamp;
using sim::electronics::devices::nonlinear::MosfetGateCapacitances;
using sim::electronics::devices::nonlinear::MosfetGateEntries;
using sim::electronics::devices::nonlinear::MosfetJunctionCharge;
using sim::electronics::devices::nonlinear::MosfetLevel2;
using sim::electronics::devices::nonlinear::MosfetLevel2Device;
using sim::electronics::devices::nonlinear::MosfetLevel2Model;
using sim::electronics::devices::nonlinear::MosfetLevel3;
using sim::electronics::devices::nonlinear::MosfetLevel3Device;
using sim::electronics::devices::nonlinear::MosfetLevel3Model;
using sim::electronics::devices::nonlinear::MosfetOperatingPoint;
using sim::electronics::devices::nonlinear::MosfetSpiceInstance;
using sim::electronics::devices::nonlinear::prepareMosfetCharge;
using sim::electronics::devices::nonlinear::stampMosfetCharge;
using sim::electronics::devices::nonlinear::stampMosfetFolded;
using sim::electronics::devices::nonlinear::stampMosfetOperatingPoint;

namespace {

constexpr double OXIDE = 9.0e-15; // F
constexpr double PHI = 0.6;       // V
constexpr double VON = 0.8;       // V
constexpr double VDSAT = 1.2;     // V

/// A device 10 um wide and 2 um long, twice over, and what its level's prepare() hands on.
const MosfetSpiceInstance INSTANCE{
    .w = 10e-6, .l = 2e-6, .m = 2.0, .ad = 30e-12, .as = 40e-12, .pd = 26e-6, .ps = 28e-6};
const MosfetChargeGeometry GEOMETRY{.oxide = OXIDE,
                                    .overlapWidth = 20e-6,
                                    .overlapLength = 4e-6,
                                    .potential = 0.8,
                                    .potentialAtNominal = 0.8,
                                    .potentialAtReference = 0.8,
                                    .tnom = 300.15};

/// A card with every kind of capacitance, and gradings that are not a half.
MosfetChargeModel everyCapacitance() {
  MosfetChargeModel card;
  card.cgso = 3e-10;
  card.cgdo = 4e-10;
  card.cgbo = 5e-10;
  card.cj = 2e-4;
  card.cjsw = 1e-9;
  card.mj = 0.4;
  card.mjsw = 0.25;
  return card;
}

/// Backward Euler over a step of one over @p perSecond.

MosfetChargeDevice prepared(const MosfetChargeModel& card,
                            const MosfetSpiceInstance& instance = INSTANCE,
                            const MosfetChargeGeometry& geometry = GEOMETRY) {
  MosfetChargeDevice device;
  EXPECT_TRUE(prepareMosfetCharge(card, instance, geometry, device));
  return device;
}

} // namespace

/* ----------------------------- Gate ----------------------------- */

/** @test More than PHI below turn-on, the whole oxide capacitance is to the bulk. */
TEST(MosfetChargeTest, GateFacesTheBulkWhileOff) {
  const MosfetGateCapacitances AT =
      meyerCapacitances(VON - PHI - 0.5, -3.0, VON, VDSAT, PHI, OXIDE);
  EXPECT_DOUBLE_EQ(AT.toBulk, OXIDE);
  EXPECT_EQ(AT.toSource, 0.0);
  EXPECT_EQ(AT.toDrain, 0.0);
}

/**
 * @test Through the last PHI below turn-on the part to the bulk falls in a straight line to
 *       nothing, and through its upper half the part to the source rises to two thirds.
 */
TEST(MosfetChargeTest, BulkPartFallsAndSourcePartRisesBelowTurnOn) {
  const double VGD = -5.0; // the drain far above: saturated throughout
  const MosfetGateCapacitances THREE_QUARTERS =
      meyerCapacitances(VON - 0.75 * PHI, VGD, VON, VDSAT, PHI, OXIDE);
  EXPECT_NEAR(THREE_QUARTERS.toBulk, 0.75 * OXIDE, 1e-27);
  EXPECT_EQ(THREE_QUARTERS.toSource, 0.0);

  const MosfetGateCapacitances HALF =
      meyerCapacitances(VON - 0.5 * PHI, VGD, VON, VDSAT, PHI, OXIDE);
  EXPECT_NEAR(HALF.toBulk, 0.5 * OXIDE, 1e-27);
  EXPECT_NEAR(HALF.toSource, 0.0, 1e-27);

  const MosfetGateCapacitances QUARTER =
      meyerCapacitances(VON - 0.25 * PHI, VGD, VON, VDSAT, PHI, OXIDE);
  EXPECT_NEAR(QUARTER.toBulk, 0.25 * OXIDE, 1e-27);
  EXPECT_NEAR(QUARTER.toSource, OXIDE / 3.0, 1e-27);
  EXPECT_EQ(QUARTER.toDrain, 0.0);

  const MosfetGateCapacitances TURN_ON = meyerCapacitances(VON, VGD, VON, VDSAT, PHI, OXIDE);
  EXPECT_NEAR(TURN_ON.toBulk, 0.0, 1e-27);
  EXPECT_NEAR(TURN_ON.toSource, OXIDE * 2.0 / 3.0, 1e-27);
}

/** @test A saturated channel hangs on the source: two thirds to it, nothing to the drain. */
TEST(MosfetChargeTest, SaturatedChannelHangsOnTheSource) {
  const double VGS = VON + 2.0;
  const MosfetGateCapacitances AT =
      meyerCapacitances(VGS, VGS - VDSAT - 0.3, VON, VDSAT, PHI, OXIDE);
  EXPECT_DOUBLE_EQ(AT.toSource, OXIDE * 2.0 / 3.0);
  EXPECT_EQ(AT.toDrain, 0.0);
  EXPECT_EQ(AT.toBulk, 0.0);
}

/**
 * @test A channel that conducts from end to end divides two thirds between its ends: a half
 *       of the whole to each with the drain on the source, and 16/27 and 10/27 with the
 *       drain half way to saturation.
 */
TEST(MosfetChargeTest, ChannelFromEndToEndDividesBetweenItsEnds) {
  const double VGS = VON + 2.0;
  const MosfetGateCapacitances LEVEL = meyerCapacitances(VGS, VGS, VON, VDSAT, PHI, OXIDE);
  EXPECT_NEAR(LEVEL.toSource, 0.5 * OXIDE, 1e-27);
  EXPECT_NEAR(LEVEL.toDrain, 0.5 * OXIDE, 1e-27);
  EXPECT_EQ(LEVEL.toBulk, 0.0);

  const MosfetGateCapacitances HALF_WAY =
      meyerCapacitances(VGS, VGS - 0.5 * VDSAT, VON, VDSAT, PHI, OXIDE);
  EXPECT_NEAR(HALF_WAY.toSource, OXIDE * 16.0 / 27.0, 1e-27);
  EXPECT_NEAR(HALF_WAY.toDrain, OXIDE * 10.0 / 27.0, 1e-27);
}

/**
 * @test Nothing jumps: over the gate's range at three drain voltages, each capacitance at
 *       one gate voltage is within the steepest slope's reach of the one a millivolt on.
 */
TEST(MosfetChargeTest, NothingJumpsAcrossTheStates) {
  // The steepest straight line is the source part's rise below turn-on, OXIDE / (0.75 PHI)
  // a volt; the division between the ends is no steeper than a few of that.
  const double REACH = 6.0 * OXIDE / (0.75 * PHI) * 1e-3;
  for (const double VD : {0.0, 0.4, 3.0}) {
    MosfetGateCapacitances before = meyerCapacitances(-1.0, -1.0 - VD, VON, VDSAT, PHI, OXIDE);
    for (double vgs = -0.999; vgs < 4.0; vgs += 1e-3) {
      const MosfetGateCapacitances AT = meyerCapacitances(vgs, vgs - VD, VON, VDSAT, PHI, OXIDE);
      ASSERT_NEAR(AT.toSource, before.toSource, REACH) << "vgs " << vgs << " vds " << VD;
      ASSERT_NEAR(AT.toDrain, before.toDrain, REACH) << "vgs " << vgs << " vds " << VD;
      ASSERT_NEAR(AT.toBulk, before.toBulk, REACH) << "vgs " << vgs << " vds " << VD;
      before = AT;
    }
  }
}

/** @test A saturation voltage below 25 mV is taken as 25 mV. */
TEST(MosfetChargeTest, SaturationVoltageIsTakenAs25MillivoltsAtLeast) {
  const double VGS = VON + 0.01;
  const MosfetGateCapacitances NONE = meyerCapacitances(VGS, VGS - 0.0125, VON, 0.0, PHI, OXIDE);
  const MosfetGateCapacitances LEAST = meyerCapacitances(VGS, VGS - 0.0125, VON, 0.025, PHI, OXIDE);
  EXPECT_EQ(NONE.toSource, LEAST.toSource);
  EXPECT_EQ(NONE.toDrain, LEAST.toDrain);
  EXPECT_NEAR(LEAST.toDrain, OXIDE * 10.0 / 27.0, 1e-27);
}

/**
 * @test At an operating point the capacitances go to the terminals as they are written: a
 *       device whose source acts as its drain has the two exchanged, and a P-channel device
 *       is the N-channel one at the negated voltages.
 */
TEST(MosfetChargeTest, OperatingPointGivesTheTerminalsAsWritten) {
  MosfetOperatingPoint at;
  at.channel.von = VON;
  at.channel.vdsat = VDSAT;

  // Saturated with the drain terminal high: all of the channel's part on the source.
  const MosfetGateCapacitances FORWARD = gateCapacitancesAt(at, 5.0, 2.8, 0.0, PHI, OXIDE);
  EXPECT_DOUBLE_EQ(FORWARD.toSource, OXIDE * 2.0 / 3.0);
  EXPECT_EQ(FORWARD.toDrain, 0.0);

  // The same device with its terminals' voltages exchanged: on the drain terminal.
  at.reversed = true;
  const MosfetGateCapacitances REVERSED = gateCapacitancesAt(at, 0.0, 2.8, 5.0, PHI, OXIDE);
  EXPECT_EQ(REVERSED.toSource, 0.0);
  EXPECT_DOUBLE_EQ(REVERSED.toDrain, OXIDE * 2.0 / 3.0);

  // A P-channel device at the negated voltages.
  at.reversed = false;
  at.sign = -1.0;
  const MosfetGateCapacitances P_CHANNEL = gateCapacitancesAt(at, -5.0, -2.8, 0.0, PHI, OXIDE);
  EXPECT_DOUBLE_EQ(P_CHANNEL.toSource, FORWARD.toSource);
  EXPECT_EQ(P_CHANNEL.toDrain, 0.0);
}

/* ----------------------------- Junctions ----------------------------- */

/** @test At zero volts a junction holds no charge and has the capacitance it was given. */
TEST(MosfetChargeTest, JunctionAtZeroBiasHasItsGivenCapacitance) {
  const MosfetChargeDevice DEVICE = prepared(everyCapacitance());
  const MosfetJunctionCharge AT = depletionCharge(0.0, DEVICE.drain, DEVICE);
  EXPECT_EQ(AT.coulombs, 0.0);
  // CJ AD M + CJSW PD M.
  EXPECT_NEAR(AT.farads, 2e-4 * 30e-12 * 2.0 + 1e-9 * 26e-6 * 2.0, 1e-27);
}

/** @test Reversed by three junction potentials, a part of grading a half has half its capacitance.
 */
TEST(MosfetChargeTest, ReversedJunctionFollowsTheDepletionLaw) {
  MosfetChargeModel card;
  card.cbd = 4e-14;
  const MosfetChargeDevice DEVICE = prepared(card);
  const MosfetJunctionCharge AT = depletionCharge(-2.4, DEVICE.drain, DEVICE);
  EXPECT_NEAR(AT.farads, 2e-14 * 2.0, 1e-27);
  // PB C0 (1 - (1 + 3)^0.5) / 0.5.
  EXPECT_NEAR(AT.coulombs, 0.8 * 4e-14 * 2.0 * (1.0 - 2.0) / 0.5, 1e-27);
}

/**
 * @test The capacitance is the charge's slope, reversed and forward, below the limit and
 *       above it, with gradings of a half and with others.
 */
TEST(MosfetChargeTest, JunctionCapacitanceIsTheChargesSlope) {
  MosfetChargeModel halves = everyCapacitance();
  halves.mj = 0.5;
  halves.mjsw = 0.5;
  for (const MosfetChargeModel& card : {everyCapacitance(), halves}) {
    const MosfetChargeDevice DEVICE = prepared(card);
    for (const double V : {-5.0, -0.7, 0.0, 0.2, 0.39, 0.41, 0.6, 0.9}) {
      const double STEP = 1e-6;
      const double SLOPE = (depletionCharge(V + STEP, DEVICE.source, DEVICE).coulombs -
                            depletionCharge(V - STEP, DEVICE.source, DEVICE).coulombs) /
                           (2.0 * STEP);
      const double FARADS = depletionCharge(V, DEVICE.source, DEVICE).farads;
      EXPECT_NEAR(SLOPE, FARADS, 1e-7 * FARADS) << "at " << V << " V, MJ " << card.mj;
    }
  }
}

/** @test At the limit FC PB the charge, the capacitance and the capacitance's slope are continuous.
 */
TEST(MosfetChargeTest, JunctionIsContinuousAtTheLimit) {
  const MosfetChargeDevice DEVICE = prepared(everyCapacitance());
  EXPECT_DOUBLE_EQ(DEVICE.limit, 0.4);
  const double GAP = 1e-9;
  const MosfetJunctionCharge BELOW = depletionCharge(DEVICE.limit - GAP, DEVICE.drain, DEVICE);
  const MosfetJunctionCharge ABOVE = depletionCharge(DEVICE.limit + GAP, DEVICE.drain, DEVICE);
  EXPECT_NEAR(BELOW.coulombs, ABOVE.coulombs, 3.0 * GAP * ABOVE.farads);
  EXPECT_NEAR(BELOW.farads, ABOVE.farads, 1e-7 * ABOVE.farads);
  const double STEP = 1e-4;
  const double SLOPE_BELOW =
      (depletionCharge(DEVICE.limit - GAP, DEVICE.drain, DEVICE).farads -
       depletionCharge(DEVICE.limit - GAP - STEP, DEVICE.drain, DEVICE).farads) /
      STEP;
  EXPECT_NEAR(SLOPE_BELOW, DEVICE.drain.forwardSlope, 1e-3 * DEVICE.drain.forwardSlope);
}

/**
 * @test From the limit upward the capacitance is a straight line, through the junction's
 *       potential and beyond it, where the depletion law has no value.
 */
TEST(MosfetChargeTest, JunctionCapacitanceIsAStraightLineAboveTheLimit) {
  const MosfetChargeDevice DEVICE = prepared(everyCapacitance());
  const double AT_LIMIT = depletionCharge(DEVICE.limit, DEVICE.drain, DEVICE).farads;
  for (const double ABOVE : {0.1, 0.3, 0.4, 1.0}) {
    ASSERT_GT(DEVICE.potential, DEVICE.limit + 0.3);
    const double FARADS = depletionCharge(DEVICE.limit + ABOVE, DEVICE.drain, DEVICE).farads;
    EXPECT_NEAR(FARADS, AT_LIMIT + ABOVE * DEVICE.drain.forwardSlope, 1e-12 * FARADS)
        << ABOVE << " V above the limit";
  }
}

/** @test A junction with no capacitance holds no charge at any voltage. */
TEST(MosfetChargeTest, JunctionWithoutCapacitanceHoldsNothing) {
  const MosfetChargeDevice DEVICE = prepared(MosfetChargeModel{});
  for (const double V : {-3.0, 0.0, 0.7}) {
    EXPECT_EQ(depletionCharge(V, DEVICE.drain, DEVICE).coulombs, 0.0);
    EXPECT_EQ(depletionCharge(V, DEVICE.drain, DEVICE).farads, 0.0);
  }
}

/* ----------------------------- Preparation ----------------------------- */

/** @test The overlaps are the card's per metre: of the width to source and drain, of the length to
 * the bulk. */
TEST(MosfetChargeTest, OverlapsAreTheCardsPerMetreTimesTheGeometry) {
  const MosfetChargeDevice DEVICE = prepared(everyCapacitance());
  EXPECT_DOUBLE_EQ(DEVICE.gateSourceOverlap, 3e-10 * 20e-6);
  EXPECT_DOUBLE_EQ(DEVICE.gateDrainOverlap, 4e-10 * 20e-6);
  EXPECT_DOUBLE_EQ(DEVICE.gateBulkOverlap, 5e-10 * 4e-6);
  EXPECT_EQ(DEVICE.oxide, OXIDE);
  EXPECT_TRUE(DEVICE.stores);
}

/**
 * @test A bottom capacitance the card gives takes the place of CJ times the area, also given
 *       as zero; the sidewall is of the perimeter either way; all times M.
 */
TEST(MosfetChargeTest, GivenBottomCapacitanceTakesThePlaceOfTheArea) {
  MosfetChargeModel card = everyCapacitance();
  const MosfetChargeDevice BY_AREA = prepared(card);
  EXPECT_DOUBLE_EQ(BY_AREA.drain.bottom, 2e-4 * 30e-12 * 2.0);
  EXPECT_DOUBLE_EQ(BY_AREA.source.bottom, 2e-4 * 40e-12 * 2.0);
  EXPECT_DOUBLE_EQ(BY_AREA.drain.sidewall, 1e-9 * 26e-6 * 2.0);
  EXPECT_DOUBLE_EQ(BY_AREA.source.sidewall, 1e-9 * 28e-6 * 2.0);

  card.cbd = 7e-15;
  card.cbs = 0.0;
  const MosfetChargeDevice GIVEN = prepared(card);
  EXPECT_DOUBLE_EQ(GIVEN.drain.bottom, 7e-15 * 2.0);
  EXPECT_EQ(GIVEN.source.bottom, 0.0);
  EXPECT_DOUBLE_EQ(GIVEN.source.sidewall, BY_AREA.source.sidewall);
}

/**
 * @test The junction capacitances move with temperature: by nothing at TNOM, and at a device
 *       temperature 50 K above the reference, where the junction potential has fallen from
 *       0.8 to 0.75 V, by 1 + M (4e-4 * 50 + 0.05 / 0.8). The overlaps do not move.
 */
TEST(MosfetChargeTest, TemperatureMovesTheJunctionCapacitances) {
  const MosfetChargeModel CARD = everyCapacitance();
  const MosfetChargeDevice AT_TNOM = prepared(CARD);
  MosfetSpiceInstance hot = INSTANCE;
  hot.temp = 350.15;
  MosfetChargeGeometry geometry = GEOMETRY;
  geometry.potential = 0.75;
  const MosfetChargeDevice HOT = prepared(CARD, hot, geometry);
  EXPECT_NEAR(HOT.drain.bottom / AT_TNOM.drain.bottom, 1.0 + 0.4 * (0.02 + 0.0625), 1e-12);
  EXPECT_NEAR(HOT.drain.sidewall / AT_TNOM.drain.sidewall, 1.0 + 0.25 * (0.02 + 0.0625), 1e-12);
  EXPECT_DOUBLE_EQ(HOT.potential, 0.75);
  EXPECT_DOUBLE_EQ(HOT.limit, 0.375);
  EXPECT_EQ(HOT.gateSourceOverlap, AT_TNOM.gateSourceOverlap);

  // A card measured 20 K above the reference, where its PB of 0.8 V stands for 0.82 V at
  // the reference: back at the reference the capacitance is the card's over
  // 1 + M (4e-4 * 20 - (0.8 - 0.82) / 0.82).
  MosfetChargeGeometry measuredWarm = GEOMETRY;
  measuredWarm.tnom = 320.15;
  measuredWarm.potentialAtReference = 0.82;
  measuredWarm.potential = 0.82;
  const MosfetChargeDevice BACK = prepared(CARD, INSTANCE, measuredWarm);
  EXPECT_NEAR(BACK.drain.bottom / AT_TNOM.drain.bottom, 1.0 / (1.0 + 0.4 * (0.008 + 0.02 / 0.82)),
              1e-12);
}

/** @test Negative or unbounded capacitances, areas and perimeters are refused, and the device is
 * not written. */
TEST(MosfetChargeTest, RefusesWhatAreNoCapacitances) {
  MosfetChargeDevice device;
  device.oxide = -1.0;
  const auto REFUSED = [&device](const MosfetChargeModel& card,
                                 const MosfetSpiceInstance& instance) {
    return !prepareMosfetCharge(card, instance, GEOMETRY, device) && device.oxide == -1.0;
  };
  for (double MosfetChargeModel::* const FIELD :
       {&MosfetChargeModel::cgso, &MosfetChargeModel::cgdo, &MosfetChargeModel::cgbo,
        &MosfetChargeModel::cj, &MosfetChargeModel::cjsw}) {
    MosfetChargeModel card;
    card.*FIELD = -1e-12;
    EXPECT_TRUE(REFUSED(card, INSTANCE));
    card.*FIELD = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(REFUSED(card, INSTANCE));
    card.*FIELD = std::numeric_limits<double>::infinity();
    EXPECT_TRUE(REFUSED(card, INSTANCE));
  }
  MosfetChargeModel card;
  card.cbd = -1e-15;
  EXPECT_TRUE(REFUSED(card, INSTANCE));
  card.cbd.reset();
  card.cbs = -1e-15;
  EXPECT_TRUE(REFUSED(card, INSTANCE));
  for (double MosfetSpiceInstance::* const FIELD :
       {&MosfetSpiceInstance::ad, &MosfetSpiceInstance::as, &MosfetSpiceInstance::pd,
        &MosfetSpiceInstance::ps}) {
    MosfetSpiceInstance instance = INSTANCE;
    instance.*FIELD = -1e-12;
    EXPECT_TRUE(REFUSED(MosfetChargeModel{}, instance));
  }

  // Values that each pass and whose product is past a double: a junction's capacitance
  // for an area times its area, and for a length times its perimeter. The same values on
  // the instance's own areas and perimeters are a device.
  for (double MosfetChargeModel::* const FIELD :
       {&MosfetChargeModel::cj, &MosfetChargeModel::cjsw}) {
    const bool BY_AREA = FIELD == &MosfetChargeModel::cj;
    for (const bool DRAIN : {true, false}) {
      MosfetSpiceInstance vast = INSTANCE;
      (BY_AREA ? (DRAIN ? vast.ad : vast.as) : (DRAIN ? vast.pd : vast.ps)) = 1e10;
      card = MosfetChargeModel{};
      card.*FIELD = 1e300;
      EXPECT_TRUE(REFUSED(card, vast)) << BY_AREA << " " << DRAIN;
    }
    card = MosfetChargeModel{};
    card.*FIELD = 1e300;
    MosfetChargeDevice taken;
    EXPECT_TRUE(prepareMosfetCharge(card, INSTANCE, GEOMETRY, taken)) << BY_AREA;
    EXPECT_TRUE(std::isfinite(taken.drain.forwardCharge)) << BY_AREA;
    EXPECT_TRUE(std::isfinite(taken.source.forwardCharge)) << BY_AREA;
  }
}

/**
 * @test A grading of 1 or more, an FC of 1 or more and a junction potential that is not
 *       positive are refused where a junction has a capacitance, and count for nothing where
 *       none has.
 */
TEST(MosfetChargeTest, JunctionParametersCountOnlyWhereAJunctionStores) {
  MosfetChargeDevice device;
  for (double MosfetChargeModel::* const FIELD :
       {&MosfetChargeModel::mj, &MosfetChargeModel::mjsw, &MosfetChargeModel::fc}) {
    for (const double VALUE : {1.0, 1.5, -0.1}) {
      MosfetChargeModel none;
      none.*FIELD = VALUE;
      EXPECT_TRUE(prepareMosfetCharge(none, INSTANCE, GEOMETRY, device));
      MosfetChargeModel some = everyCapacitance();
      some.*FIELD = VALUE;
      EXPECT_FALSE(prepareMosfetCharge(some, INSTANCE, GEOMETRY, device));
    }
  }
  for (double MosfetChargeGeometry::* const FIELD :
       {&MosfetChargeGeometry::potential, &MosfetChargeGeometry::potentialAtNominal,
        &MosfetChargeGeometry::potentialAtReference}) {
    MosfetChargeGeometry geometry = GEOMETRY;
    geometry.*FIELD = 0.0;
    EXPECT_TRUE(prepareMosfetCharge(MosfetChargeModel{}, INSTANCE, geometry, device));
    EXPECT_FALSE(prepareMosfetCharge(everyCapacitance(), INSTANCE, geometry, device));
  }
}

/** @test With no oxide capacitance and a card at its defaults there is nothing to store. */
TEST(MosfetChargeTest, StoresNothingWithoutACapacitance) {
  MosfetChargeGeometry geometry = GEOMETRY;
  geometry.oxide = 0.0;
  EXPECT_FALSE(prepared(MosfetChargeModel{}, INSTANCE, geometry).stores);
  EXPECT_TRUE(prepared(MosfetChargeModel{}).stores);
  MosfetChargeModel sidewallOnly;
  sidewallOnly.cjsw = 1e-9;
  EXPECT_TRUE(prepared(sidewallOnly, INSTANCE, geometry).stores);
}

/* ----------------------------- A step in time ----------------------------- */

/**
 * @test Over a step a gate capacitance is its overlap and the mean of Meyer's at the
 *       step's two ends, and its branch carries that capacitance times the change of its
 *       own voltage since the step's start, a step long.
 */
TEST(MosfetChargeTest, StepTakesAGateCapacitanceAsItsOverlapAndTheMeanOfItsEnds) {
  MosfetChargeDevice device;
  device.oxide = OXIDE;
  device.gateSourceOverlap = 1.0e-15;
  device.gateDrainOverlap = 2.0e-15;
  device.gateBulkOverlap = 3.0e-15;
  MosfetOperatingPoint at;
  at.channel.von = VON;
  at.channel.vdsat = VDSAT;
  // The step ends with a channel from end to end, which divides unevenly between the ends.
  const double VD = 1.0;
  const double VG = 3.0;
  const double VS = 0.2;
  const double VB = -0.5;
  const MosfetGateCapacitances NOW = gateCapacitancesAt(at, VD, VG, VS, PHI, OXIDE);
  ASSERT_GT(NOW.toDrain, 0.0);
  ASSERT_GT(NOW.toSource, NOW.toDrain);
  const MosfetChargeState LAST{.vd = 0.4,
                               .vg = 1.1,
                               .vs = 0.1,
                               .vb = -0.3,
                               .gate = {4.0e-15, 5.0e-15, 6.0e-15},
                               .bulkDrain = 0.0,
                               .bulkSource = 0.0};
  const double PER_SECOND = 1.0 / 2.0e-12;
  const MosfetChargeStep STEP = mosfetChargeStep(LAST, at, VD, VG, VS, VB, PHI, device, PER_SECOND);

  const double TO_SOURCE = 1.0e-15 + 0.5 * (4.0e-15 + NOW.toSource);
  const double TO_DRAIN = 2.0e-15 + 0.5 * (5.0e-15 + NOW.toDrain);
  const double TO_BULK = 3.0e-15 + 0.5 * (6.0e-15 + NOW.toBulk);
  EXPECT_DOUBLE_EQ(STEP.gateSource.siemens, TO_SOURCE * PER_SECOND);
  EXPECT_DOUBLE_EQ(STEP.gateDrain.siemens, TO_DRAIN * PER_SECOND);
  EXPECT_DOUBLE_EQ(STEP.gateBulk.siemens, TO_BULK * PER_SECOND);
  // At the voltages in hand each carries its capacitance times its voltage's change.
  const auto THROUGH = [](const MosfetChargeBranch& branch, double volts) {
    return branch.siemens * volts + branch.amperes;
  };
  EXPECT_NEAR(THROUGH(STEP.gateSource, VG - VS), TO_SOURCE * (2.8 - 1.0) * PER_SECOND, 1e-15);
  EXPECT_NEAR(THROUGH(STEP.gateDrain, VG - VD), TO_DRAIN * (2.0 - 0.7) * PER_SECOND, 1e-15);
  EXPECT_NEAR(THROUGH(STEP.gateBulk, VG - VB), TO_BULK * (3.5 - 1.4) * PER_SECOND, 1e-15);
  // A device without junction capacitance has no branch from its bulk.
  EXPECT_EQ(STEP.bulkDrain.siemens, 0.0);
  EXPECT_EQ(STEP.bulkDrain.amperes, 0.0);
  EXPECT_EQ(STEP.bulkSource.siemens, 0.0);
  EXPECT_EQ(STEP.bulkSource.amperes, 0.0);
}

/**
 * @test A junction's branch over a step is its charge's linearization at the voltage in
 *       hand: there it carries the charge that came since the step's start, a step long,
 *       and its slope is the junction's capacitance there. The two junctions are told
 *       apart, and a P-channel device is the N-channel one at the negated voltages with
 *       its currents negated.
 */
TEST(MosfetChargeTest, StepLinearizesAJunctionAtTheVoltageInHand) {
  const MosfetChargeDevice DEVICE = prepared(everyCapacitance());
  const double PER_SECOND = 1.0 / 2.0e-12;
  for (const double SIGN : {1.0, -1.0}) {
    SCOPED_TRACE(SIGN > 0.0 ? "N-channel" : "P-channel");
    MosfetOperatingPoint at;
    at.sign = SIGN;
    at.channel.von = VON;
    at.channel.vdsat = VDSAT;
    // The step starts with the drain 2 V and the source 0.5 V in reverse, and ends with
    // the drain 1.2 V in reverse and the source 0.1 V forward.
    const double VB = SIGN * 0.3;
    const double VG = SIGN * -1.0;
    const MosfetChargeState LAST =
        mosfetChargeStateAt(at, SIGN * 2.3, VG, SIGN * 0.8, VB, PHI, DEVICE);
    EXPECT_DOUBLE_EQ(LAST.bulkDrain, depletionCharge(-2.0, DEVICE.drain, DEVICE).coulombs);
    EXPECT_DOUBLE_EQ(LAST.bulkSource, depletionCharge(-0.5, DEVICE.source, DEVICE).coulombs);
    const double VD = SIGN * 1.5;
    const double VS = SIGN * 0.2;
    const MosfetChargeStep STEP =
        mosfetChargeStep(LAST, at, VD, VG, VS, VB, PHI, DEVICE, PER_SECOND);

    const MosfetJunctionCharge DRAIN = depletionCharge(-1.2, DEVICE.drain, DEVICE);
    const MosfetJunctionCharge SOURCE = depletionCharge(0.1, DEVICE.source, DEVICE);
    ASSERT_NE(DRAIN.farads, SOURCE.farads);
    EXPECT_DOUBLE_EQ(STEP.bulkDrain.siemens, DRAIN.farads * PER_SECOND);
    EXPECT_DOUBLE_EQ(STEP.bulkSource.siemens, SOURCE.farads * PER_SECOND);
    const double INTO_DRAIN = SIGN * (DRAIN.coulombs - LAST.bulkDrain) * PER_SECOND;
    const double INTO_SOURCE = SIGN * (SOURCE.coulombs - LAST.bulkSource) * PER_SECOND;
    EXPECT_GT(SIGN * INTO_DRAIN, 1e-3);
    EXPECT_GT(SIGN * INTO_SOURCE, 1e-3);
    EXPECT_NEAR(STEP.bulkDrain.siemens * (VB - VD) + STEP.bulkDrain.amperes, INTO_DRAIN,
                1e-12 * std::abs(INTO_DRAIN));
    EXPECT_NEAR(STEP.bulkSource.siemens * (VB - VS) + STEP.bulkSource.amperes, INTO_SOURCE,
                1e-12 * std::abs(INTO_SOURCE));
  }
}

/// A step's start with a history of its own for each capacitance, and the step's end.
struct RuledStep {
  MosfetOperatingPoint at;
  MosfetChargeState last;
  MosfetChargeCarried carried;
  double vd;
  double vg;
  double vs;
  double vb;
};

RuledStep ruledStep(double sign) {
  RuledStep step;
  step.at.sign = sign;
  step.at.channel.von = VON;
  step.at.channel.vdsat = VDSAT;
  step.last.vd = sign * 0.4;
  step.last.vg = sign * 1.1;
  step.last.vs = sign * 0.1;
  step.last.vb = sign * -0.3;
  step.last.gate = {4.0e-15, 5.0e-15, 6.0e-15};
  step.last.bulkDrain = 7.0e-15;
  step.last.bulkSource = -8.0e-15;
  step.carried.moved = {0.3e-15, -0.9e-15, 0.8e-15, 0.6e-15, -0.7e-15};
  step.carried.amperes = {1.0e-4, -2.0e-4, 3.0e-4, -4.0e-4, 5.0e-4};
  step.vd = sign * 1.0;
  step.vg = sign * 3.0;
  step.vs = sign * 0.2;
  step.vb = sign * -0.5;
  return step;
}

/// Backward Euler, the trapezoidal rule, and Gear's formula after a step of the same length.
std::array<MosfetChargeRule, 3> rulesOf(double perSecond) {
  return {MosfetChargeRule{perSecond, 0.0, 0.0}, MosfetChargeRule{2.0 * perSecond, 0.0, 1.0},
          MosfetChargeRule{1.5 * perSecond, 0.5 * perSecond, 0.0}};
}

/**
 * @test A device's history puts into each capacitance's current minus the rule's weights
 *       of the charge the step before moved and of the current at the step's start, each
 *       capacitance by its own: nothing by backward Euler, and nothing from rest.
 */
TEST(MosfetChargeTest, HistoryIsTheRulesWeightsOfWhatMovedAndWhatFlowed) {
  const MosfetChargeCarried LAST = ruledStep(1.0).carried;
  for (const MosfetChargeHeld& NOTHING : {mosfetChargeHistory(LAST, {5.0e11, 0.0, 0.0}),
                                          mosfetChargeHistory({}, {5.0e11, 2.0e11, 0.5})}) {
    EXPECT_EQ(NOTHING.gateSource, 0.0);
    EXPECT_EQ(NOTHING.gateDrain, 0.0);
    EXPECT_EQ(NOTHING.gateBulk, 0.0);
    EXPECT_EQ(NOTHING.bulkDrain, 0.0);
    EXPECT_EQ(NOTHING.bulkSource, 0.0);
  }

  const MosfetChargeHeld BOTH = mosfetChargeHistory(LAST, {5.0e11, 2.0e11, 0.5});
  EXPECT_DOUBLE_EQ(BOTH.gateSource, -(2.0e11 * 0.3e-15 + 0.5 * 1.0e-4));
  EXPECT_DOUBLE_EQ(BOTH.gateDrain, -(2.0e11 * -0.9e-15 + 0.5 * -2.0e-4));
  EXPECT_DOUBLE_EQ(BOTH.gateBulk, -(2.0e11 * 0.8e-15 + 0.5 * 3.0e-4));
  EXPECT_DOUBLE_EQ(BOTH.bulkDrain, -(2.0e11 * 0.6e-15 + 0.5 * -4.0e-4));
  EXPECT_DOUBLE_EQ(BOTH.bulkSource, -(2.0e11 * -0.7e-15 + 0.5 * 5.0e-4));
}

/**
 * @test Each integration weighs a capacitance's history as its rule says: by backward
 *       Euler's weights the ruled step is backward Euler's own, and at the voltages in hand
 *       a branch carries
 *
 *         now * dq - before * dq1 - current * i1
 *
 *       with dq the charge the step moves, which for a gate capacitance is the
 *       capacitance times its voltage's change and for a junction the change of its
 *       depletion charge. Held for backward Euler, the trapezoidal rule and Gear's formula
 *       after a step of the same length, for both polarities, and with each capacitance's
 *       history its own.
 */
TEST(MosfetChargeTest, StepWeighsEachCapacitancesHistoryByTheRule) {
  const MosfetChargeDevice DEVICE = prepared(everyCapacitance());
  const double PER_SECOND = 1.0 / 2.0e-12;
  for (const MosfetChargeRule& RULE : rulesOf(PER_SECOND)) {
    for (const double SIGN : {1.0, -1.0}) {
      SCOPED_TRACE(::testing::Message()
                   << "weight of the last current " << RULE.current << ", of the charge before "
                   << RULE.before / PER_SECOND << ", sign " << SIGN);
      const RuledStep S = ruledStep(SIGN);
      const MosfetChargeStep STEP =
          mosfetChargeStep(S.last, S.at, S.vd, S.vg, S.vs, S.vb, PHI, DEVICE, RULE.now,
                           mosfetChargeHistory(S.carried, RULE));

      const MosfetGateCapacitances NOW =
          gateCapacitancesAt(S.at, S.vd, S.vg, S.vs, PHI, DEVICE.oxide);
      const auto EXPECT_RULED = [&RULE](const MosfetChargeBranch& branch, double volts, double dq,
                                        double dq1, double i1, const char* name) {
        const double EXPECTED = RULE.now * dq - RULE.before * dq1 - RULE.current * i1;
        EXPECT_NEAR(branch.siemens * volts + branch.amperes, EXPECTED,
                    1e-11 * std::abs(EXPECTED) + 1e-15)
            << name;
      };
      const double TO_SOURCE = DEVICE.gateSourceOverlap + 0.5 * (4.0e-15 + NOW.toSource);
      const double TO_DRAIN = DEVICE.gateDrainOverlap + 0.5 * (5.0e-15 + NOW.toDrain);
      const double TO_BULK = DEVICE.gateBulkOverlap + 0.5 * (6.0e-15 + NOW.toBulk);
      const MosfetJunctionCharge DRAIN = depletionCharge(-1.5, DEVICE.drain, DEVICE);
      const MosfetJunctionCharge SOURCE = depletionCharge(-0.7, DEVICE.source, DEVICE);
      EXPECT_RULED(STEP.gateSource, S.vg - S.vs, TO_SOURCE * SIGN * (2.8 - 1.0), 0.3e-15, 1.0e-4,
                   "gate to source");
      EXPECT_RULED(STEP.gateDrain, S.vg - S.vd, TO_DRAIN * SIGN * (2.0 - 0.7), -0.9e-15, -2.0e-4,
                   "gate to drain");
      EXPECT_RULED(STEP.gateBulk, S.vg - S.vb, TO_BULK * SIGN * (3.5 - 1.4), 0.8e-15, 3.0e-4,
                   "gate to bulk");
      EXPECT_RULED(STEP.bulkDrain, S.vb - S.vd, SIGN * (DRAIN.coulombs - 7.0e-15), 0.6e-15, -4.0e-4,
                   "bulk to drain");
      EXPECT_RULED(STEP.bulkSource, S.vb - S.vs, SIGN * (SOURCE.coulombs + 8.0e-15), -0.7e-15,
                   5.0e-4, "bulk to source");
      if (RULE.before == 0.0 && RULE.current == 0.0) {
        const MosfetChargeStep EULER =
            mosfetChargeStep(S.last, S.at, S.vd, S.vg, S.vs, S.vb, PHI, DEVICE, RULE.now);
        EXPECT_EQ(STEP.gateSource.amperes, EULER.gateSource.amperes);
        EXPECT_EQ(STEP.gateDrain.amperes, EULER.gateDrain.amperes);
        EXPECT_EQ(STEP.gateBulk.amperes, EULER.gateBulk.amperes);
        EXPECT_EQ(STEP.bulkDrain.amperes, EULER.bulkDrain.amperes);
        EXPECT_EQ(STEP.bulkSource.amperes, EULER.bulkSource.amperes);
      }
      // The slopes are the rule's weight of the charge the step moves.
      EXPECT_DOUBLE_EQ(STEP.gateSource.siemens, TO_SOURCE * RULE.now);
      EXPECT_DOUBLE_EQ(STEP.bulkDrain.siemens, DRAIN.farads * RULE.now);
    }
  }
}

/**
 * @test What a solved step leaves for the next is what the step carried: the voltages it
 *       arrived at, Meyer's capacitances and each junction's depletion charge there, the
 *       charge the step moved through each capacitance, and through each the current its
 *       branch had at those voltages. Held for the three integrations and both polarities.
 */
TEST(MosfetChargeTest, CarriedOnIsWhatTheStepCarried) {
  const MosfetChargeDevice DEVICE = prepared(everyCapacitance());
  const double PER_SECOND = 1.0 / 2.0e-12;
  for (const MosfetChargeRule& RULE : rulesOf(PER_SECOND)) {
    for (const double SIGN : {1.0, -1.0}) {
      SCOPED_TRACE(::testing::Message()
                   << "weight of the last current " << RULE.current << ", of the charge before "
                   << RULE.before / PER_SECOND << ", sign " << SIGN);
      const RuledStep S = ruledStep(SIGN);
      const MosfetChargeHeld HISTORY = mosfetChargeHistory(S.carried, RULE);
      const MosfetChargeStep STEP =
          mosfetChargeStep(S.last, S.at, S.vd, S.vg, S.vs, S.vb, PHI, DEVICE, RULE.now, HISTORY);
      MosfetChargeState after = S.last;
      MosfetChargeCarried carried = S.carried;
      mosfetChargeCarryOn(after, carried, S.at, S.vd, S.vg, S.vs, S.vb, PHI, DEVICE, RULE.now,
                          HISTORY);

      EXPECT_EQ(after.vd, S.vd);
      EXPECT_EQ(after.vg, S.vg);
      EXPECT_EQ(after.vs, S.vs);
      EXPECT_EQ(after.vb, S.vb);
      const MosfetGateCapacitances NOW =
          gateCapacitancesAt(S.at, S.vd, S.vg, S.vs, PHI, DEVICE.oxide);
      EXPECT_EQ(after.gate.toSource, NOW.toSource);
      EXPECT_EQ(after.gate.toDrain, NOW.toDrain);
      EXPECT_EQ(after.gate.toBulk, NOW.toBulk);
      const double DRAIN = depletionCharge(-1.5, DEVICE.drain, DEVICE).coulombs;
      const double SOURCE = depletionCharge(-0.7, DEVICE.source, DEVICE).coulombs;
      EXPECT_EQ(after.bulkDrain, DRAIN);
      EXPECT_EQ(after.bulkSource, SOURCE);
      EXPECT_DOUBLE_EQ(carried.moved.gateSource,
                       (DEVICE.gateSourceOverlap + 0.5 * (4.0e-15 + NOW.toSource)) * SIGN *
                           (2.8 - 1.0));
      EXPECT_DOUBLE_EQ(carried.moved.gateDrain,
                       (DEVICE.gateDrainOverlap + 0.5 * (5.0e-15 + NOW.toDrain)) * SIGN *
                           (2.0 - 0.7));
      EXPECT_DOUBLE_EQ(carried.moved.gateBulk,
                       (DEVICE.gateBulkOverlap + 0.5 * (6.0e-15 + NOW.toBulk)) * SIGN *
                           (3.5 - 1.4));
      EXPECT_DOUBLE_EQ(carried.moved.bulkDrain, SIGN * (DRAIN - 7.0e-15));
      EXPECT_DOUBLE_EQ(carried.moved.bulkSource, SIGN * (SOURCE + 8.0e-15));
      const auto EXPECT_CARRIED = [](double amperes, const MosfetChargeBranch& branch, double volts,
                                     const char* name) {
        const double THROUGH = branch.siemens * volts + branch.amperes;
        EXPECT_NEAR(amperes, THROUGH, 1e-11 * std::abs(THROUGH) + 1e-15) << name;
      };
      EXPECT_CARRIED(carried.amperes.gateSource, STEP.gateSource, S.vg - S.vs, "gate to source");
      EXPECT_CARRIED(carried.amperes.gateDrain, STEP.gateDrain, S.vg - S.vd, "gate to drain");
      EXPECT_CARRIED(carried.amperes.gateBulk, STEP.gateBulk, S.vg - S.vb, "gate to bulk");
      EXPECT_CARRIED(carried.amperes.bulkDrain, STEP.bulkDrain, S.vb - S.vd, "bulk to drain");
      EXPECT_CARRIED(carried.amperes.bulkSource, STEP.bulkSource, S.vb - S.vs, "bulk to source");
    }
  }
}

/**
 * @test Stamped between four held nets, a step's five branches carry their currents
 *       between the terminals: into the gate what its three capacitances take, into the
 *       bulk what its two junctions take less what comes from the gate, and out of each
 *       channel end what arrives there.
 */
TEST(MosfetChargeTest, StampCarriesTheFiveBranchesBetweenTheTerminals) {
  constexpr NetID DRAIN = 1;
  constexpr NetID GATE = 2;
  constexpr NetID SOURCE = 3;
  constexpr NetID BULK = 4;
  const std::array<double, 5> HELD = {0.0, 4.0, 2.8, 0.8, 0.3};
  MosfetChargeStep step;
  step.gateSource = {1.0e-3, 2.0e-4};
  step.gateDrain = {3.0e-3, -5.0e-4};
  step.gateBulk = {7.0e-3, 1.1e-3};
  step.bulkDrain = {1.3e-2, -1.7e-3};
  step.bulkSource = {1.9e-2, 2.3e-3};

  MnaSystemSparse mna(5);
  const MosfetEntries ENTRIES = declareMosfetEntries(mna, DRAIN, GATE, SOURCE, BULK);
  const MosfetGateEntries GATE_ROW = declareMosfetGateEntries(mna, DRAIN, GATE, SOURCE, BULK);
  stampMosfetCharge(mna, ENTRIES, GATE_ROW, DRAIN, GATE, SOURCE, BULK, step);
  for (const NetID NET : {DRAIN, GATE, SOURCE, BULK}) {
    mna.addVoltageSource(NET, 0, HELD[NET]);
  }
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success);
  ASSERT_EQ(RESULT.branchCurrents.size(), 4U);
  // What each source feeds into its terminal of the device.
  const auto INTO = [&RESULT](NetID net) { return -RESULT.branchCurrents[net - 1]; };

  const auto THROUGH = [&HELD](const MosfetChargeBranch& branch, NetID from, NetID to) {
    return branch.siemens * (HELD[from] - HELD[to]) + branch.amperes;
  };
  const double GATE_SOURCE = THROUGH(step.gateSource, GATE, SOURCE);
  const double GATE_DRAIN = THROUGH(step.gateDrain, GATE, DRAIN);
  const double GATE_BULK = THROUGH(step.gateBulk, GATE, BULK);
  const double BULK_DRAIN = THROUGH(step.bulkDrain, BULK, DRAIN);
  const double BULK_SOURCE = THROUGH(step.bulkSource, BULK, SOURCE);
  EXPECT_NEAR(INTO(GATE), GATE_SOURCE + GATE_DRAIN + GATE_BULK, 1e-14);
  EXPECT_NEAR(INTO(BULK), BULK_DRAIN + BULK_SOURCE - GATE_BULK, 1e-14);
  EXPECT_NEAR(INTO(DRAIN), -GATE_DRAIN - BULK_DRAIN, 1e-14);
  EXPECT_NEAR(INTO(SOURCE), -GATE_SOURCE - BULK_SOURCE, 1e-14);
}

/**
 * @test A folded stamp added to a system is the stamps it sums. A device's linearization
 *       with a substrate current and a step's five branches, summed and added through
 *       stampMosfetFolded(), solve to the nets of a system the two were stamped into one
 *       after the other: forward and reversed, of either polarity, on four nets of its
 *       own, with the bulk on the source, with the gate on the drain, and with the source
 *       and the bulk on ground. The device moves a net by a millivolt at least.
 */
TEST(MosfetChargeTest, FoldedStampSolvesLikeTheStampsItSums) {
  struct Wiring {
    const char* name;
    NetID drain;
    NetID gate;
    NetID source;
    NetID bulk;
  };
  constexpr NetID SUPPLY = 5;
  const auto LOAD = [](MnaSystemSparse& mna) {
    mna.addVoltageSource(SUPPLY, 0, 5.0);
    mna.addConductance(SUPPLY, 1, 1.0e-3);
    mna.addConductance(SUPPLY, 2, 2.0e-3);
    mna.addConductance(1, 0, 5.0e-4);
    mna.addConductance(2, 3, 1.0e-3);
    mna.addConductance(3, 0, 2.0e-3);
    mna.addConductance(4, 0, 1.0e-3);
    mna.addConductance(4, SUPPLY, 3.0e-4);
  };
  MosfetChargeStep step;
  step.gateSource = {1.0e-3, 2.0e-4};
  step.gateDrain = {3.0e-3, -5.0e-4};
  step.gateBulk = {7.0e-4, 1.1e-4};
  step.bulkDrain = {1.3e-3, -1.7e-4};
  step.bulkSource = {1.9e-3, 2.3e-4};
  const std::array<double, 4> AT = {1.5, 2.0, 0.2, -0.1}; // Drain, gate, source, bulk.

  for (const Wiring& w :
       {Wiring{"four nets", 1, 2, 3, 4}, Wiring{"bulk on source", 1, 2, 3, 3},
        Wiring{"gate on drain", 1, 1, 3, 4}, Wiring{"source and bulk on ground", 1, 2, 0, 0}}) {
    SCOPED_TRACE(w.name);
    for (const bool REVERSED : {false, true}) {
      for (const double SIGN : {1.0, -1.0}) {
        SCOPED_TRACE(REVERSED ? "reversed" : "forward");
        SCOPED_TRACE(SIGN > 0.0 ? "N-channel" : "P-channel");
        MosfetOperatingPoint at;
        at.channel.id = 2.0e-4;
        at.channel.gm = 3.0e-3;
        at.channel.gds = 5.0e-4;
        at.channel.gmbs = 7.0e-4;
        at.channel.isub = 1.0e-5;
        at.channel.gsubGate = 2.0e-4;
        at.channel.gsubDrain = 3.0e-4;
        at.channel.gsubBulk = 1.0e-4;
        at.reversed = REVERSED;
        at.ibs = -1.0e-6;
        at.gbs = 2.0e-4;
        at.ibd = -3.0e-6;
        at.gbd = 4.0e-4;
        at.sign = SIGN;

        MnaSystemSparse alone(6);
        LOAD(alone);
        ASSERT_TRUE(alone.factorize());
        const auto ALONE = alone.solve();
        ASSERT_TRUE(ALONE.success);

        MnaSystemSparse apart(6);
        const MosfetEntries APART_ENTRIES =
            declareMosfetEntries(apart, w.drain, w.gate, w.source, w.bulk);
        const MosfetGateEntries APART_GATE =
            declareMosfetGateEntries(apart, w.drain, w.gate, w.source, w.bulk);
        LOAD(apart);
        stampMosfetOperatingPoint(apart, APART_ENTRIES, w.drain, w.source, w.bulk, AT[0], AT[1],
                                  AT[2], AT[3], at);
        stampMosfetCharge(apart, APART_ENTRIES, APART_GATE, w.drain, w.gate, w.source, w.bulk,
                          step);
        ASSERT_TRUE(apart.factorize());
        const auto APART = apart.solve();
        ASSERT_TRUE(APART.success);

        MnaSystemSparse summed(6);
        const MosfetEntries ENTRIES =
            declareMosfetEntries(summed, w.drain, w.gate, w.source, w.bulk);
        const MosfetGateEntries GATE_ROW =
            declareMosfetGateEntries(summed, w.drain, w.gate, w.source, w.bulk);
        LOAD(summed);
        MosfetFoldedStamp folded;
        stampMosfetOperatingPoint(folded, ENTRIES.ties, AT[0], AT[1], AT[2], AT[3], at);
        stampMosfetCharge(folded, ENTRIES.ties, step);
        stampMosfetFolded(summed, ENTRIES, GATE_ROW, w.drain, w.gate, w.source, w.bulk, folded);
        ASSERT_TRUE(summed.factorize());
        const auto SUMMED = summed.solve();
        ASSERT_TRUE(SUMMED.success);

        double moved = 0.0;
        for (NetID net = 1; net <= SUPPLY; ++net) {
          EXPECT_NEAR(SUMMED.nodeVoltages[net], APART.nodeVoltages[net],
                      1.0e-12 * std::abs(APART.nodeVoltages[net]) + 1.0e-15)
              << "net " << net;
          moved = std::max(moved, std::abs(APART.nodeVoltages[net] - ALONE.nodeVoltages[net]));
        }
        EXPECT_GT(moved, 1.0e-3);
      }
    }
  }
}

/* ----------------------------- Terminals on one net ----------------------------- */

namespace {

/** @brief A device with two terminals on net 2 and the branch between them. */
struct Tie {
  const char* name;
  std::array<NetID, 4> nets; // Drain, gate, source, bulk.
  MosfetChargeBranch MosfetChargeStep::* between;
};

const std::array<Tie, 5> TIES = {
    Tie{"gate on source", {1, 2, 2, 3}, &MosfetChargeStep::gateSource},
    Tie{"gate on drain", {2, 2, 1, 3}, &MosfetChargeStep::gateDrain},
    Tie{"gate on bulk", {1, 2, 3, 2}, &MosfetChargeStep::gateBulk},
    Tie{"bulk on drain", {2, 1, 3, 2}, &MosfetChargeStep::bulkDrain},
    Tie{"bulk on source", {1, 3, 2, 2}, &MosfetChargeStep::bulkSource}};

enum class Route { NOTHING, DIRECT, FOLDED };

/**
 * @brief Voltages of nets 1 to 3, each with @p load siemens to ground and @p load amperes
 *        into it through the entries the device shares, and a step's branches stamped
 *        by a route.
 */
std::array<double, 3> tiedSolve(const std::array<NetID, 4>& nets, double load,
                                const MosfetChargeStep& step, Route route) {
  MnaSystemSparse mna(4);
  const MosfetEntries ENTRIES = declareMosfetEntries(mna, nets[0], nets[1], nets[2], nets[3]);
  const MosfetGateEntries GATE_ROW =
      declareMosfetGateEntries(mna, nets[0], nets[1], nets[2], nets[3]);
  for (NetID net = 1; net < 4; ++net) {
    mna.addConductance(mna.declareConductance(net, 0), load);
    mna.addCurrentInto(net, load);
  }
  if (route == Route::DIRECT) {
    stampMosfetCharge(mna, ENTRIES, GATE_ROW, nets[0], nets[1], nets[2], nets[3], step);
  } else if (route == Route::FOLDED) {
    MosfetFoldedStamp folded;
    stampMosfetCharge(folded, ENTRIES.ties, step);
    stampMosfetFolded(mna, ENTRIES, GATE_ROW, nets[0], nets[1], nets[2], nets[3], folded);
  }
  if (!mna.factorize()) {
    ADD_FAILURE() << "not factorized";
    return {};
  }
  const auto RESULT = mna.solve();
  if (!RESULT.success || RESULT.nodeVoltages.size() < 4) {
    ADD_FAILURE() << "not solved";
    return {};
  }
  return {RESULT.nodeVoltages[1], RESULT.nodeVoltages[2], RESULT.nodeVoltages[3]};
}

} // namespace

/**
 * @test A branch between two terminals on one net adds nothing to the system. Each of the
 *       five branches, with its ends on a net that has a picosiemens to ground and a
 *       picoampere into it, leaves every net at the volt it has without the device, bit
 *       for bit: stamped through the entries and folded, at 100 S and at 16384 S, with
 *       3 A through it.
 */
TEST(MosfetChargeTest, BranchBetweenTerminalsOnOneNetAddsNothing) {
  constexpr double LOAD = 1.0e-12;
  for (const Tie& tie : TIES) {
    SCOPED_TRACE(tie.name);
    const auto WITHOUT = tiedSolve(tie.nets, LOAD, {}, Route::NOTHING);
    for (const double SIEMENS : {100.0, 16384.0}) {
      MosfetChargeStep step;
      step.*tie.between = {SIEMENS, 3.0};
      for (const Route ROUTE : {Route::DIRECT, Route::FOLDED}) {
        SCOPED_TRACE(ROUTE == Route::DIRECT ? "through the entries" : "folded");
        const auto WITH = tiedSolve(tie.nets, LOAD, step, ROUTE);
        for (std::size_t k = 0; k < 3; ++k) {
          EXPECT_EQ(WITH[k], WITHOUT[k]) << SIEMENS << " S, net " << k + 1;
          EXPECT_DOUBLE_EQ(WITHOUT[k], 1.0);
        }
      }
    }
  }
}

/**
 * @test A branch between two terminals on one net is left out and the other four stay,
 *       conductances and currents. With the tied branch at a million siemens and 5 A
 *       beside millisiemens, the system solves as with that branch zero, bit for bit,
 *       through the entries and folded, and the two routes agree. The four move a net
 *       by a millivolt at least.
 */
TEST(MosfetChargeTest, BranchesBesideATiedOneStay) {
  constexpr double LOAD = 1.0e-6;
  for (const Tie& tie : TIES) {
    SCOPED_TRACE(tie.name);
    MosfetChargeStep others;
    others.gateSource = {1.0e-3, 2.0e-4};
    others.gateDrain = {3.0e-3, -5.0e-4};
    others.gateBulk = {7.0e-4, 1.1e-4};
    others.bulkDrain = {1.3e-3, -1.7e-4};
    others.bulkSource = {1.9e-3, 2.3e-4};
    others.*tie.between = {};
    MosfetChargeStep step = others;
    step.*tie.between = {1.0e6, 5.0};

    const auto WITHOUT = tiedSolve(tie.nets, LOAD, {}, Route::NOTHING);
    const auto EXPECTED = tiedSolve(tie.nets, LOAD, others, Route::DIRECT);
    const auto EXPECTED_FOLDED = tiedSolve(tie.nets, LOAD, others, Route::FOLDED);
    const auto DIRECT = tiedSolve(tie.nets, LOAD, step, Route::DIRECT);
    const auto FOLDED = tiedSolve(tie.nets, LOAD, step, Route::FOLDED);
    double moved = 0.0;
    for (std::size_t k = 0; k < 3; ++k) {
      EXPECT_EQ(DIRECT[k], EXPECTED[k]) << "through the entries, net " << k + 1;
      EXPECT_EQ(FOLDED[k], EXPECTED_FOLDED[k]) << "folded, net " << k + 1;
      EXPECT_NEAR(EXPECTED_FOLDED[k], EXPECTED[k], 1.0e-9 * std::abs(EXPECTED[k]))
          << "net " << k + 1;
      moved = std::max(moved, std::abs(EXPECTED[k] - WITHOUT[k]));
    }
    EXPECT_GT(moved, 1.0e-3);
  }
}

/* ----------------------------- The two levels ----------------------------- */

/**
 * @test A prepared LEVEL=2 device carries its charge part: the oxide capacitance of its
 *       channel L - 2 LD long, the overlaps of its width and that length, and its junctions.
 */
TEST(MosfetChargeTest, Level2DeviceCarriesItsChargePart) {
  MosfetLevel2Model card;
  card.tox = 4e-8;
  card.ld = 0.2e-6;
  card.charge = everyCapacitance();
  MosfetLevel2Device device;
  ASSERT_TRUE(MosfetLevel2::prepare(card, INSTANCE, device));
  const double COX = 3.9 * 8.854214871e-12 / 4e-8;
  EXPECT_NEAR(device.charge.oxide, COX * 1.6e-6 * 10e-6 * 2.0, 1e-6 * device.charge.oxide);
  EXPECT_DOUBLE_EQ(device.charge.gateSourceOverlap, 3e-10 * 10e-6 * 2.0);
  EXPECT_DOUBLE_EQ(device.charge.gateBulkOverlap, 5e-10 * 1.6e-6 * 2.0);
  EXPECT_DOUBLE_EQ(device.charge.potential, 0.8);
  EXPECT_NEAR(device.charge.drain.bottom, 2e-4 * 30e-12 * 2.0, 1e-27);

  card.charge.mj = 1.0;
  EXPECT_FALSE(MosfetLevel2::prepare(card, INSTANCE, device));
}

/**
 * @test A prepared LEVEL=3 device carries its charge part, with the overlaps to source and
 *       drain of its effective width W - 2 WD.
 */
TEST(MosfetChargeTest, Level3DeviceCarriesItsChargePart) {
  MosfetLevel3Model card;
  card.tox = 4e-8;
  card.ld = 0.2e-6;
  card.wd = 0.5e-6;
  card.charge = everyCapacitance();
  MosfetLevel3Device device;
  ASSERT_TRUE(MosfetLevel3::prepare(card, INSTANCE, device));
  const double COX = 3.9 * 8.854214871e-12 / 4e-8;
  EXPECT_NEAR(device.charge.oxide, COX * 1.6e-6 * 9e-6 * 2.0, 1e-6 * device.charge.oxide);
  EXPECT_DOUBLE_EQ(device.charge.gateDrainOverlap, 4e-10 * 9e-6 * 2.0);
  EXPECT_DOUBLE_EQ(device.charge.gateBulkOverlap, 5e-10 * 1.6e-6 * 2.0);
  EXPECT_DOUBLE_EQ(device.charge.potential, 0.8);
  EXPECT_NEAR(device.charge.source.sidewall, 1e-9 * 28e-6 * 2.0, 1e-27);

  card.charge.fc = 1.0;
  EXPECT_FALSE(MosfetLevel3::prepare(card, INSTANCE, device));
}

/**
 * @test A level moves its junctions from the card's TNOM to the device's temperature. A card
 *       measured at 50 C on a device at -20 C: PB = 0.8 V is 0.83402 V at 27 C and 0.90104 V
 *       on the device, and a zero-bias capacitance follows by
 *       1 + M (4e-4 (T - 300.15) - (PB(T) - PB(27 C)) / PB(27 C)) at the device's temperature
 *       over the same at TNOM. The values are that law worked outside the library.
 */
TEST(MosfetChargeTest, LevelsMoveTheirJunctionsFromTnomToTheDevicesTemperature) {
  constexpr double POTENTIAL = 0.9010351450369883;          // V
  constexpr double DRAIN_BOTTOM = 1.1298147331828509e-14;   // F
  constexpr double SOURCE_SIDEWALL = 5.393777037275441e-14; // F
  MosfetSpiceInstance cold = INSTANCE;
  cold.temp = 253.15;

  MosfetLevel2Model card2;
  card2.tox = 4e-8;
  card2.tnom = 323.15;
  card2.charge = everyCapacitance();
  MosfetLevel2Device device2;
  ASSERT_TRUE(MosfetLevel2::prepare(card2, cold, device2));
  EXPECT_NEAR(device2.charge.potential, POTENTIAL, 1e-12);
  EXPECT_NEAR(device2.charge.drain.bottom, DRAIN_BOTTOM, 1e-9 * DRAIN_BOTTOM);
  EXPECT_NEAR(device2.charge.source.sidewall, SOURCE_SIDEWALL, 1e-9 * SOURCE_SIDEWALL);

  MosfetLevel3Model card3;
  card3.tox = 4e-8;
  card3.tnom = 323.15;
  card3.charge = everyCapacitance();
  MosfetLevel3Device device3;
  ASSERT_TRUE(MosfetLevel3::prepare(card3, cold, device3));
  EXPECT_NEAR(device3.charge.potential, POTENTIAL, 1e-12);
  EXPECT_NEAR(device3.charge.drain.bottom, DRAIN_BOTTOM, 1e-9 * DRAIN_BOTTOM);
  EXPECT_NEAR(device3.charge.source.sidewall, SOURCE_SIDEWALL, 1e-9 * SOURCE_SIDEWALL);
}
