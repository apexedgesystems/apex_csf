/**
 * @file MosfetLevel3Verification_dTest.cpp
 * @brief Development test holding MosfetLevel3 against ngspice's LEVEL=3
 *        device, card by card over a grid of biases. Manual execution only.
 *
 * MosfetLevelVerification.hpp gives the circuit, the grid and what is
 * compared at each point.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/dtst/MosfetLevelVerification.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <gtest/gtest.h>

#include <string>

using sim::electronics::devices::nonlinear::MosfetLevel3;
using sim::electronics::devices::nonlinear::MosfetLevel3Device;
using sim::electronics::devices::nonlinear::MosfetLevel3Instance;
using sim::electronics::devices::nonlinear::MosfetLevel3Model;
using sim::electronics::devices::nonlinear::spiceCardText;

namespace {

/// Hold one card against ngspice over the grid.
void compareCard(const MosfetLevel3Model& card, const MosfetLevel3Instance& instance) {
  sim::electronics::algorithms::spice::ngspice::verification::compareCard<MosfetLevel3,
                                                                          MosfetLevel3Device>(
      card, spiceCardText(card), instance);
}

constexpr MosfetLevel3Instance WIDE{.w = 10e-6, .l = 2e-6};
constexpr MosfetLevel3Instance SHORT{.w = 10e-6, .l = 1e-6};

/// A card whose threshold is given and whose other parameters come from the
/// process: the base the single-effect cards add to.
MosfetLevel3Model processCardWithThreshold() {
  MosfetLevel3Model card;
  card.vto = 0.8;
  card.tox = 20e-9;
  card.nsub = 5e16;
  return card;
}

/// Short and narrow channel, static feedback, mobility modulation, weak
/// inversion and a limiting velocity together.
MosfetLevel3Model everyEffectCard() {
  MosfetLevel3Model card;
  card.tox = 18e-9;
  card.nsub = 6e16;
  card.nss = 2e10;
  card.nfs = 3e11;
  card.xj = 0.2e-6;
  card.ld = 0.1e-6;
  card.vmax = 1.2e5;
  card.delta = 0.9;
  card.theta = 0.09;
  card.eta = 0.04;
  card.kappa = 0.6;
  return card;
}

} // namespace

/* ----------------------------- Parameter Sources ----------------------------- */

/**
 * @test Electrical parameters given, nothing derived: no doping, so no
 *       channel-length modulation and, with a junction depth, no short-channel
 *       factor either.
 */
TEST(MosfetLevel3Verification, ElectricalParameters) {
  MosfetLevel3Model card;
  card.vto = 0.8;
  card.kp = 110e-6;
  card.gamma = 0.5;
  card.phi = 0.7;
  card.xj = 0.2e-6;
  compareCard(card, WIDE);
}

/** @test Electrical parameters given beside the doping: none of them is derived from it. */
TEST(MosfetLevel3Verification, ElectricalParametersWithDoping) {
  MosfetLevel3Model card;
  card.vto = 0.8;
  card.kp = 110e-6;
  card.gamma = 0.5;
  card.phi = 0.7;
  card.tox = 20e-9;
  card.nsub = 5e16;
  card.xj = 0.2e-6;
  compareCard(card, WIDE);
}

/** @test No body term: the square law. */
TEST(MosfetLevel3Verification, NoBodyEffect) {
  MosfetLevel3Model card;
  card.vto = 0.7;
  card.kp = 100e-6;
  compareCard(card, WIDE);
}

/** @test Process parameters alone: threshold, gain, body factor and surface potential derived. */
TEST(MosfetLevel3Verification, ProcessParameters) {
  MosfetLevel3Model card;
  card.tox = 20e-9;
  card.nsub = 5e16;
  card.nss = 1e10;
  card.u0 = 550.0;
  compareCard(card, WIDE);
}

/** @test An aluminum gate and a larger saturation field factor. */
TEST(MosfetLevel3Verification, AluminumGate) {
  MosfetLevel3Model card;
  card.vto = 1.0;
  card.tox = 50e-9;
  card.nsub = 5e15;
  card.tpg = 0;
  card.kappa = 1.0;
  compareCard(card, WIDE);
}

/* ----------------------------- Single Effects ----------------------------- */

/** @test Short channel: junction depth and lateral diffusion. */
TEST(MosfetLevel3Verification, ShortChannel) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.xj = 0.25e-6;
  card.ld = 0.1e-6;
  compareCard(card, SHORT);
}

/** @test Narrow channel: the width's effect on the threshold, and the width adjustments. */
TEST(MosfetLevel3Verification, NarrowChannel) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.delta = 1.5;
  card.wd = 0.1e-6;
  card.xw = -0.05e-6;
  compareCard(card, {.w = 2e-6, .l = 2e-6});
}

/** @test Mobility falling with the gate's drive. */
TEST(MosfetLevel3Verification, MobilityModulation) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.theta = 0.12;
  compareCard(card, WIDE);
}

/** @test Static feedback: the drain voltage lowers the threshold. */
TEST(MosfetLevel3Verification, StaticFeedback) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.eta = 0.08;
  compareCard(card, SHORT);
}

/** @test Weak inversion: current below turn-on. */
TEST(MosfetLevel3Verification, WeakInversion) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.nfs = 2e11;
  compareCard(card, WIDE);
}

/** @test A limiting carrier velocity sets the saturation voltage and the channel's shortening. */
TEST(MosfetLevel3Verification, VelocitySaturation) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.vmax = 1.5e5;
  compareCard(card, SHORT);
}

/** @test A limiting velocity without doping: saturation with no channel-length modulation. */
TEST(MosfetLevel3Verification, VelocitySaturationWithoutDoping) {
  MosfetLevel3Model card;
  card.vto = 0.8;
  card.kp = 110e-6;
  card.gamma = 0.5;
  card.vmax = 1.5e5;
  card.theta = 0.05;
  compareCard(card, SHORT);
}

/** @test A limiting velocity with no saturation field factor: the shortening's root is zero at
 * onset. */
TEST(MosfetLevel3Verification, VelocitySaturationZeroKappa) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.vmax = 1.5e5;
  card.kappa = 0.0;
  compareCard(card, SHORT);
}

/** @test A lightly doped short channel: the shortening passes half the channel. */
TEST(MosfetLevel3Verification, PunchThrough) {
  MosfetLevel3Model card;
  card.vto = 0.7;
  card.tox = 20e-9;
  card.nsub = 1e15;
  card.kappa = 2.0;
  compareCard(card, {.w = 10e-6, .l = 0.6e-6});
}

/* ----------------------------- Combined ----------------------------- */

/** @test Every effect together, on two devices in parallel, with the mask adjustments. */
TEST(MosfetLevel3Verification, EveryEffect) {
  MosfetLevel3Model card = everyEffectCard();
  card.vto = 0.75;
  card.u0 = 580.0;
  card.xl = 0.05e-6;
  card.xw = 0.1e-6;
  card.delvto = 0.02;
  compareCard(card, {.w = 8e-6, .l = 1e-6, .m = 2.0});
}

/** @test Every effect but the limiting velocity, junctions sized by their areas. */
TEST(MosfetLevel3Verification, NoVelocityLimitAndJunctionAreas) {
  MosfetLevel3Model card = everyEffectCard();
  card.vto = 0.75;
  card.nss = 0.0;
  card.vmax = 0.0;
  card.js = 1e-4;
  compareCard(card, {.w = 8e-6, .l = 1e-6, .m = 1.0, .ad = 20e-12, .as = 20e-12});
}

/* ----------------------------- P-Channel ----------------------------- */

/** @test A P-channel device from process parameters. */
TEST(MosfetLevel3Verification, PChannelProcessParameters) {
  MosfetLevel3Model card;
  card.pChannel = true;
  card.tox = 20e-9;
  card.nsub = 3e16;
  card.u0 = 250.0;
  card.nfs = 1e11;
  card.xj = 0.3e-6;
  card.theta = 0.1;
  card.eta = 0.03;
  compareCard(card, WIDE);
}

/**
 * @test A P-channel device from electrical parameters. A saturation current
 *       density with no junction areas leaves the junctions at IS.
 */
TEST(MosfetLevel3Verification, PChannelElectricalParameters) {
  MosfetLevel3Model card;
  card.pChannel = true;
  card.vto = -0.9;
  card.kp = 40e-6;
  card.gamma = 0.6;
  card.theta = 0.1;
  card.js = 1e-4;
  compareCard(card, WIDE);
}

/* ----------------------------- Temperature ----------------------------- */

/** @test Every effect at 85 C, parameters given at 27 C. */
TEST(MosfetLevel3Verification, EveryEffectHot) {
  MosfetLevel3Instance instance{.w = 8e-6, .l = 1e-6};
  instance.temp = 273.15 + 85.0;
  compareCard(everyEffectCard(), instance);
}

/** @test Process parameters at -40 C, given at 25 C. */
TEST(MosfetLevel3Verification, ProcessParametersCold) {
  MosfetLevel3Model card = processCardWithThreshold();
  card.theta = 0.08;
  card.eta = 0.05;
  card.tnom = 298.15;
  MosfetLevel3Instance instance = SHORT;
  instance.temp = 273.15 - 40.0;
  compareCard(card, instance);
}
