/**
 * @file MosfetLevel2Verification_dTest.cpp
 * @brief Development test holding MosfetLevel2 against ngspice's LEVEL=2
 *        device, card by card over a grid of biases. Manual execution only.
 *
 * MosfetLevelVerification.hpp gives the circuit, the grid and what is
 * compared at each point.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/dtst/MosfetLevelVerification.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>

using sim::electronics::algorithms::spice::ngspice::verification::GmbsAllowance;
using sim::electronics::devices::nonlinear::MosfetLevel2;
using sim::electronics::devices::nonlinear::MosfetLevel2Device;
using sim::electronics::devices::nonlinear::MosfetLevel2Instance;
using sim::electronics::devices::nonlinear::MosfetLevel2Model;
using sim::electronics::devices::nonlinear::spiceCardText;

namespace {

/// The one bias at which three of the cards have `gmbs` at the bias's own voltages held
/// to 1e-3 of its value. At vgs = 0.8 V, vds = -2 V, vbs = 0 ngspice holds the drain one
/// unit in the last place above -2 V, which puts the bulk 2.2e-16 V above the channel's
/// drain end, and the bias's own voltages put it at that end exactly. Level 2's
/// body-bias expression is one at zero and below and another above. On the three cards
/// that combine the short-channel and narrow-channel effects the two give `gmbs` up to
/// 1.6e-4 of its value apart; on the others they agree to the ordinary tolerance.
constexpr GmbsAllowance ACROSS_ZERO{.at = {.vgs = 0.8, .vds = -2.0, .vbs = 0.0}, .relative = 1e-3};

/// Hold one card against ngspice over the grid, every quantity to the ordinary tolerance.
void compareCard(const MosfetLevel2Model& card, const MosfetLevel2Instance& instance,
                 const std::optional<GmbsAllowance>& allowance = std::nullopt) {
  sim::electronics::algorithms::spice::ngspice::verification::compareCard<MosfetLevel2,
                                                                          MosfetLevel2Device>(
      card, spiceCardText(card), instance, allowance);
}

constexpr MosfetLevel2Instance WIDE{.w = 10e-6, .l = 2e-6};

/// A card whose threshold is given and whose other parameters come from the
/// process: the base the single-effect cards add to.
MosfetLevel2Model processCardWithThreshold() {
  MosfetLevel2Model card;
  card.vto = 0.8;
  card.tox = 40e-9;
  card.nsub = 2e16;
  return card;
}

/// Short and narrow channel, mobility degradation, weak inversion and a
/// limiting velocity together.
MosfetLevel2Model everyEffectCard() {
  MosfetLevel2Model card;
  card.tox = 35e-9;
  card.nsub = 3e16;
  card.nss = 2e10;
  card.nfs = 2e11;
  card.xj = 0.25e-6;
  card.ld = 0.15e-6;
  card.ucrit = 6e4;
  card.uexp = 0.12;
  card.vmax = 6e4;
  card.delta = 0.8;
  return card;
}

} // namespace

/* ----------------------------- Parameter Sources ----------------------------- */

/** @test Electrical parameters given, nothing derived. */
TEST(MosfetLevel2Verification, ElectricalParameters) {
  MosfetLevel2Model card;
  card.vto = 0.8;
  card.kp = 60e-6;
  card.gamma = 0.5;
  card.phi = 0.65;
  card.lambda = 0.02;
  compareCard(card, WIDE);
}

/** @test No body term and no channel-length modulation: the square law. */
TEST(MosfetLevel2Verification, NoBodyEffect) {
  MosfetLevel2Model card;
  card.vto = 0.7;
  card.kp = 100e-6;
  compareCard(card, WIDE);
}

/** @test Process parameters alone: threshold, gain, body factor and surface potential derived. */
TEST(MosfetLevel2Verification, ProcessParameters) {
  MosfetLevel2Model card;
  card.tox = 40e-9;
  card.nsub = 2e16;
  card.nss = 1e10;
  card.u0 = 550.0;
  compareCard(card, WIDE);
}

/** @test An aluminum gate, and the channel-length modulation computed from the doping. */
TEST(MosfetLevel2Verification, AluminumGateComputedLambda) {
  MosfetLevel2Model card;
  card.vto = 1.0;
  card.tox = 50e-9;
  card.nsub = 5e15;
  card.tpg = 0;
  compareCard(card, WIDE);
}

/* ----------------------------- Single Effects ----------------------------- */

/** @test Short channel: junction depth and lateral diffusion. */
TEST(MosfetLevel2Verification, ShortChannel) {
  MosfetLevel2Model card = processCardWithThreshold();
  card.xj = 0.3e-6;
  card.ld = 0.2e-6;
  compareCard(card, {.w = 10e-6, .l = 1.5e-6});
}

/** @test Narrow channel: the width's effect on the threshold. */
TEST(MosfetLevel2Verification, NarrowChannel) {
  MosfetLevel2Model card = processCardWithThreshold();
  card.delta = 1.5;
  compareCard(card, {.w = 2e-6, .l = 2e-6});
}

/** @test Mobility falling with the gate field. */
TEST(MosfetLevel2Verification, MobilityDegradation) {
  MosfetLevel2Model card = processCardWithThreshold();
  card.ucrit = 5e4;
  card.uexp = 0.15;
  compareCard(card, WIDE);
}

/** @test Weak inversion: current below turn-on. */
TEST(MosfetLevel2Verification, WeakInversion) {
  MosfetLevel2Model card = processCardWithThreshold();
  card.nfs = 1e11;
  compareCard(card, WIDE);
}

/** @test A limiting carrier velocity sets the saturation voltage. */
TEST(MosfetLevel2Verification, VelocitySaturation) {
  MosfetLevel2Model card = processCardWithThreshold();
  card.vmax = 5e4;
  card.neff = 3.0;
  compareCard(card, {.w = 10e-6, .l = 1.5e-6});
}

/* ----------------------------- Combined ----------------------------- */

/** @test Every effect together, on two devices in parallel. */
TEST(MosfetLevel2Verification, EveryEffect) {
  MosfetLevel2Model card = everyEffectCard();
  card.vto = 0.75;
  card.u0 = 580.0;
  card.neff = 2.5;
  compareCard(card, {.w = 8e-6, .l = 1.5e-6, .m = 2.0}, ACROSS_ZERO);
}

/** @test Every effect but the limiting velocity, a given LAMBDA, junctions sized by their areas. */
TEST(MosfetLevel2Verification, GivenLambdaAndJunctionAreas) {
  MosfetLevel2Model card = everyEffectCard();
  card.vto = 0.75;
  card.nss = 0.0;
  card.vmax = 0.0;
  card.lambda = 0.03;
  card.js = 1e-4;
  compareCard(card, {.w = 8e-6, .l = 1.5e-6, .m = 1.0, .ad = 20e-12, .as = 20e-12}, ACROSS_ZERO);
}

/* ----------------------------- P-Channel ----------------------------- */

/** @test A P-channel device from process parameters. */
TEST(MosfetLevel2Verification, PChannelProcessParameters) {
  MosfetLevel2Model card;
  card.pChannel = true;
  card.tox = 40e-9;
  card.nsub = 1e16;
  card.u0 = 250.0;
  card.nfs = 1e11;
  card.xj = 0.3e-6;
  compareCard(card, WIDE);
}

/** @test A P-channel device from electrical parameters. */
TEST(MosfetLevel2Verification, PChannelElectricalParameters) {
  MosfetLevel2Model card;
  card.pChannel = true;
  card.vto = -0.9;
  card.kp = 25e-6;
  card.gamma = 0.6;
  card.lambda = 0.03;
  compareCard(card, WIDE);
}

/* ----------------------------- Temperature ----------------------------- */

/** @test A LAMBDA that shortens the channel past the punch-through width, without doping. */
TEST(MosfetLevel2Verification, PunchThroughHoldElectricalParameters) {
  MosfetLevel2Model card;
  card.vto = 0.8;
  card.kp = 60e-6;
  card.gamma = 0.5;
  card.phi = 0.65;
  card.lambda = 0.45;
  compareCard(card, WIDE);
}

/** @test The same with doping: the hold starts at the junction's built-in depletion width. */
TEST(MosfetLevel2Verification, PunchThroughHoldProcessParameters) {
  MosfetLevel2Model card;
  card.tox = 40e-9;
  card.nsub = 2e16;
  card.nss = 1e10;
  card.u0 = 550.0;
  card.lambda = 0.45;
  compareCard(card, WIDE);
}

/** @test Every effect at 85 C, parameters given at 27 C. */
TEST(MosfetLevel2Verification, EveryEffectHot) {
  MosfetLevel2Instance instance{.w = 8e-6, .l = 1.5e-6};
  instance.temp = 273.15 + 85.0;
  compareCard(everyEffectCard(), instance, ACROSS_ZERO);
}

/** @test Electrical parameters at -40 C, given at 25 C. */
TEST(MosfetLevel2Verification, ElectricalParametersCold) {
  MosfetLevel2Model card;
  card.vto = 0.8;
  card.kp = 60e-6;
  card.gamma = 0.5;
  card.phi = 0.65;
  card.lambda = 0.02;
  card.tnom = 298.15;
  MosfetLevel2Instance instance = WIDE;
  instance.temp = 273.15 - 40.0;
  compareCard(card, instance);
}
