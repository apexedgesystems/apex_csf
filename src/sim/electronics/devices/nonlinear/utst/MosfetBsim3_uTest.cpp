/**
 * @file MosfetBsim3_uTest.cpp
 * @brief Unit tests for MosfetBsim3.
 *
 * Two kinds of reference. The tables of currents and derivatives are what
 * ngspice 42 reports for a LEVEL=8 VERSION=3.3.0 device of the same card at
 * the same bias (its `@m1[id]`, `@m1[gm]`, `@m1[gds]`, `@m1[gmbs]`,
 * `@m1[vth]`, `@m1[vdsat]` at an operating point with every terminal held by
 * a source), printed to 13 digits. ngspice does not report the substrate
 * current: the tables have its two junction currents less the current into
 * its bulk terminal, and zero where that difference is below 1e-18 A, the
 * rounding of its solve. The tables of stored charge are its `@m1[qg]`,
 * `@m1[qb]` and `@m1[qd]`, the nine capacitances `@m1[cgg]` to `@m1[cbs]` of
 * the channel and the two junctions' `@m1[capbd]` and `@m1[capbs]`. The other
 * values are computed outside the library from the expressions the comments
 * restate.
 *
 * The cards' values are made up to reach every part of the model; none is a
 * process's.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3.hpp"
#include "src/sim/electronics/devices/nonlinear/utst/StampProbe.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"

using sim::electronics::devices::nonlinear::MnaSystem;
using sim::electronics::devices::nonlinear::MosfetBsim3;
using sim::electronics::devices::nonlinear::MosfetBsim3Body;
using sim::electronics::devices::nonlinear::MosfetBsim3Device;
using sim::electronics::devices::nonlinear::MosfetBsim3Instance;
using sim::electronics::devices::nonlinear::MosfetBsim3Model;
using sim::electronics::devices::nonlinear::MosfetBsim3Stored;
using sim::electronics::devices::nonlinear::NetID;

using sim::electronics::devices::nonlinear::test::expectCurrent;
using sim::electronics::devices::nonlinear::test::pinTerminals;
using sim::electronics::devices::nonlinear::test::terminalNet;

namespace {

/// Relative tolerance against a row printed to 13 digits.
constexpr double ROW_TOL = 1e-9;

/// Relative tolerance against a value computed to full precision.
constexpr double VALUE_TOL = 1e-12;

/// The model's thermal voltage at 300.15 K (V): 8.617087e-5 V/K times it.
constexpr double VTM = 0.0258641866305;

/// The model's surface potential of the default channel doping (V):
/// 2 vtm ln(1.7e17 / ni), ni = 1.45e10 exp(21.5565981 - Eg / (2 vtm)) per
/// cm^3 with Eg = 1.16 - 7.02e-4 T^2 / (T + 1108) = 1.1150877 eV.
constexpr double PHI = 0.8419910154500744;

/// A bias and what ngspice reports for the channel there.
struct Row {
  double vgs;
  double vds;
  double vbs;
  double id;
  double gm;
  double gds;
  double gmbs;
  double vth;
  double vdsat;
  double isub;
};

/// Every effect of the static model on a 0.18 um channel.
MosfetBsim3Model shortChannelCard() {
  MosfetBsim3Model card;
  card.tox = 4.1e-9;
  card.xj = {1.0e-7};
  card.nch.value = 2.35e17;
  card.vth0.value = 0.37;
  card.k1.value = 0.59;
  card.k2.value = 3.2e-3;
  card.k3 = {1.0e-3};
  card.k3b = {0.02};
  card.w0 = {1.0e-7};
  card.nlx = {1.8e-7};
  card.dvt0 = {1.3};
  card.dvt1 = {0.4};
  card.dvt2 = {0.03};
  card.dvt0w = {0.2};
  card.dvt1w = {4.0e6};
  card.dvt2w = {-0.05};
  card.u0.value = 262.0;
  card.ua = {-1.4e-9};
  card.ub = {2.3e-18};
  card.uc.value = 5.2e-11;
  card.vsat = {1.02e5};
  card.a0 = {1.9};
  card.ags = {0.42};
  card.b0 = {1.0e-8};
  card.b1 = {5.0e-7};
  card.keta = {-0.009};
  card.a2 = {0.9};
  card.rdsw = {150.0};
  card.prwg = {0.5};
  card.prwb = {-0.2};
  card.wint = 1.0e-8;
  card.lint = 1.5e-8;
  card.dwg = {-4.0e-9};
  card.dwb = {1.0e-8};
  card.voff = {-0.09};
  card.nfactor = {2.2};
  card.cit = {1.0e-4};
  card.cdscd = {1.0e-5};
  card.cdscb = {-1.0e-5};
  card.eta0 = {3.0e-3};
  card.etab = {1.0e-3};
  card.dsub.value = 0.02;
  card.pclm = {0.73};
  card.pdiblc1 = {0.17};
  card.pdiblc2 = {3.0e-3};
  card.pdiblcb = {-0.1};
  card.drout = {0.76};
  card.pscbe1 = {8.9e9};
  card.pscbe2 = {3.3e-9};
  card.pvag = {4.0e-3};
  card.ngate = {8.0e19};
  card.alpha0 = {2.0e-8};
  card.alpha1 = {0.1};
  card.beta0 = {18.0};
  return card;
}

/// The short-channel card as a P-channel device.
MosfetBsim3Model pChannelCard() {
  MosfetBsim3Model card = shortChannelCard();
  card.pChannel = true;
  card.vth0.value = -0.41;
  card.u0.value = 110.0;
  card.vsat = {9.0e4};
  return card;
}

/// Body coefficients left to the doping profile.
MosfetBsim3Model profileCard() {
  MosfetBsim3Model card;
  card.tox = 9.0e-9;
  card.nch.value = 1.2e17;
  card.nsub = {4.0e16};
  card.xt = {1.8e-7};
  card.vbm = {-4.0};
  card.vth0.value = 0.6;
  return card;
}

/// The short-channel card with every parameter of the charge given: overlaps
/// with a lightly doped region at each end, the charge's own turn-on, depth
/// and size offsets, an even division of the channel's charge, and junction
/// capacitances in three parts with their temperature coefficients.
MosfetBsim3Model chargeCard() {
  MosfetBsim3Model card = shortChannelCard();
  card.xpart = 0.5;
  card.cgso = 2.1e-10;
  card.cgdo = 2.6e-10;
  card.cgbo = 1.3e-10;
  card.cgsl = {1.2e-10};
  card.cgdl = {1.7e-10};
  card.ckappa = {0.45};
  card.cf.value = 9.0e-11;
  card.noff = {1.8};
  card.voffcv = {-0.07};
  card.acde = {0.7};
  card.moin = {9.0};
  card.clc = {2.0e-7};
  card.cle = {0.8};
  card.dlc = 2.2e-8;
  card.dwc = 1.4e-8;
  card.cj = 9.0e-4;
  card.mj = 0.38;
  card.pb = 0.82;
  card.cjsw = 2.4e-10;
  card.mjsw = 0.21;
  card.pbsw = 0.74;
  card.cjswg = 3.3e-10;
  card.mjswg = 0.5;
  card.pbswg = 0.91;
  card.tcj = 1.0e-3;
  card.tcjsw = 6.0e-4;
  card.tcjswg = 8.0e-4;
  card.tpb = 1.6e-3;
  card.tpbsw = 1.1e-3;
  card.tpbswg = 1.3e-3;
  return card;
}

/// A card whose channel stores nothing and whose overlaps and junctions are
/// none until a test gives them.
MosfetBsim3Model bareCard() {
  MosfetBsim3Model card;
  card.xpart = -1.0;
  card.cgso = 0.0;
  card.cgdo = 0.0;
  card.cgbo = 0.0;
  card.cf.value = 0.0;
  card.cj = 0.0;
  card.cjsw = 0.0;
  return card;
}

constexpr MosfetBsim3Instance SQUARE{};

/// The square device with a diffusion of 10 um^2 and 14 um around at each end.
constexpr MosfetBsim3Instance SQUARE_WITH_DIFFUSIONS{
    .ad = 10.0e-12, .as = 10.0e-12, .pd = 14.0e-6, .ps = 14.0e-6};

/// The short device with a drain diffusion whose perimeter is shorter than
/// the channel is wide and a source diffusion whose perimeter is longer.
constexpr MosfetBsim3Instance SHORT_WITH_DIFFUSIONS{
    .w = 1.0e-6, .l = 0.18e-6, .ad = 0.5e-12, .as = 0.8e-12, .pd = 0.6e-6, .ps = 3.6e-6};
constexpr MosfetBsim3Instance SHORT{.w = 1.0e-6, .l = 0.18e-6};
constexpr MosfetBsim3Instance HALF_MICRON{.w = 4.0e-6, .l = 0.5e-6};

/// A device that must prepare.
MosfetBsim3Device prepared(const MosfetBsim3Model& card, const MosfetBsim3Instance& instance) {
  MosfetBsim3Device device;
  EXPECT_TRUE(MosfetBsim3::prepare(card, instance, device));
  return device;
}

void expectNearRelative(double actual, double expected, double tolerance, const char* what) {
  EXPECT_NEAR(actual, expected, tolerance * std::abs(expected) + 1e-20) << what;
}

template <std::size_t N>
void expectRows(const MosfetBsim3Device& device, const std::array<Row, N>& rows) {
  for (const Row& row : rows) {
    SCOPED_TRACE(testing::Message()
                 << "vgs = " << row.vgs << ", vds = " << row.vds << ", vbs = " << row.vbs);
    const auto AT = MosfetBsim3::channel(row.vgs, row.vds, row.vbs, device);
    expectNearRelative(AT.id, row.id, ROW_TOL, "id");
    expectNearRelative(AT.gm, row.gm, ROW_TOL, "gm");
    expectNearRelative(AT.gds, row.gds, ROW_TOL, "gds");
    expectNearRelative(AT.gmbs, row.gmbs, ROW_TOL, "gmbs");
    expectNearRelative(AT.von, row.vth, ROW_TOL, "vth");
    expectNearRelative(AT.vdsat, row.vdsat, ROW_TOL, "vdsat");
    EXPECT_NEAR(AT.isub, row.isub, ROW_TOL * std::abs(row.isub) + 1e-18) << "isub";
  }
}

/// A bias and what ngspice reports the device stores there.
struct ChargeRow {
  double vgs;
  double vds;
  double vbs;
  double qg;
  double qb;
  double qd;
  double cgg;
  double cgd;
  double cgs;
  double cdg;
  double cdd;
  double cds;
  double cbg;
  double cbd;
  double cbs;
  double capbd;
  double capbs;
};

/// The oxide's capacitance under the gate of the M devices (F): what each
/// stored charge per volt and each capacitance is a sum of terms of the order
/// of.
double oxideCapacitance(const MosfetBsim3Device& device) { return device.m * device.cv.coxWL; }

template <std::size_t N>
void expectChargeRows(const MosfetBsim3Device& device, const std::array<ChargeRow, N>& rows) {
  const double SCALE = 1e-12 * oxideCapacitance(device);
  for (const ChargeRow& row : rows) {
    SCOPED_TRACE(testing::Message()
                 << "vgs = " << row.vgs << ", vds = " << row.vds << ", vbs = " << row.vbs);
    const double S = device.sign;
    const auto AT = MosfetBsim3::stored(S * row.vds, S * row.vgs, 0.0, S * row.vbs, device);
    const auto NEAR = [SCALE](double actual, double expected, const char* what) {
      EXPECT_NEAR(actual, expected, ROW_TOL * std::abs(expected) + SCALE) << what;
    };
    NEAR(AT.gate, row.qg, "gate charge");
    NEAR(AT.bulk, row.qb, "bulk charge");
    NEAR(AT.drain, row.qd, "drain charge");
    NEAR(device.m * AT.channel.cgg, row.cgg, "cgg");
    NEAR(device.m * AT.channel.cgd, row.cgd, "cgd");
    NEAR(device.m * AT.channel.cgs, row.cgs, "cgs");
    NEAR(device.m * AT.channel.cdg, row.cdg, "cdg");
    NEAR(device.m * AT.channel.cdd, row.cdd, "cdd");
    NEAR(device.m * AT.channel.cds, row.cds, "cds");
    NEAR(device.m * AT.channel.cbg, row.cbg, "cbg");
    NEAR(device.m * AT.channel.cbd, row.cbd, "cbd");
    NEAR(device.m * AT.channel.cbs, row.cbs, "cbs");
    NEAR(AT.capbd, row.capbd, "capbd");
    NEAR(AT.capbs, row.capbs, "capbs");
    EXPECT_EQ(AT.reversed, row.vds < 0.0);
  }
}

/// The charge on the gate (`which` 0), bulk (1) or drain (2) terminal.
double terminalCharge(const MosfetBsim3Stored& at, int which) {
  return which == 0 ? at.gate : (which == 1 ? at.bulk : at.drain);
}

/// Slope of a terminal's stored charge in the voltage of the drain (`of` 0),
/// gate (1), source (2) or bulk (3) terminal, by central differences at two
/// steps, extrapolated.
double chargeSlope(const MosfetBsim3Device& device, const std::array<double, 4>& v, int which,
                   int of) {
  const auto DIFFERENCE = [&](double h) {
    std::array<double, 4> up = v;
    std::array<double, 4> down = v;
    up[static_cast<std::size_t>(of)] += h;
    down[static_cast<std::size_t>(of)] -= h;
    const auto UP = MosfetBsim3::stored(up[0], up[1], up[2], up[3], device);
    const auto DOWN = MosfetBsim3::stored(down[0], down[1], down[2], down[3], device);
    return (terminalCharge(UP, which) - terminalCharge(DOWN, which)) / (2.0 * h);
  };
  constexpr double H = 2e-4;
  return (4.0 * DIFFERENCE(H / 2.0) - DIFFERENCE(H)) / 3.0;
}

/// Slope of the channel current (`substrate` false) or of the substrate
/// current in one of the three voltages, by central differences at two
/// steps, extrapolated.
double slope(const MosfetBsim3Device& device, double vgs, double vds, double vbs, int which,
             bool substrate) {
  const auto DIFFERENCE = [&](double h) {
    std::array<double, 3> up = {vgs, vds, vbs};
    std::array<double, 3> down = {vgs, vds, vbs};
    up[static_cast<std::size_t>(which)] += h;
    down[static_cast<std::size_t>(which)] -= h;
    const auto UP = MosfetBsim3::channel(up[0], up[1], up[2], device);
    const auto DOWN = MosfetBsim3::channel(down[0], down[1], down[2], device);
    return ((substrate ? UP.isub : UP.id) - (substrate ? DOWN.isub : DOWN.id)) / (2.0 * h);
  };
  constexpr double H = 2e-4;
  return (4.0 * DIFFERENCE(H / 2.0) - DIFFERENCE(H)) / 3.0;
}

} // namespace

/* ----------------------------- Against ngspice ----------------------------- */

/** @test A card with nothing given gives ngspice's currents and derivatives. */
TEST(MosfetBsim3Test, DefaultCardMatchesNgspice) {
  // .model NMOS (LEVEL=8 VERSION=3.3.0), W=5u L=5u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 3.074834613237e-23, 7.609605221191e-22, 1.301433632721e-24, 7.585652018404e-22,
          1.758846659194e+00, 2.587145917984e-02, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 5.556396729253e-19, 1.375095370781e-17, 1.908166833271e-19,
          1.252743679370e-17, 1.758846659205e+00, 2.587145918006e-02, 0.000000000000e+00},
      Row{0.7, 2, -1, 1.816438778795e-26, 5.088460917386e-25, 7.022331859802e-28,
          2.448817121127e-25, 2.267203585661e+00, 3.242274029502e-02, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 2.088844755725e-10, 5.004077783787e-09, 1.616301974921e-11,
          3.705415067575e-09, 1.758846659205e+00, 2.595233596529e-02, 0.000000000000e+00},
      Row{1.5, 3, 0, 2.363652484926e-10, 5.662142530365e-09, 9.638766983780e-12, 4.196300322176e-09,
          1.758846659188e+00, 2.595233596532e-02, 0.000000000000e+00},
      Row{3, 0.5, -2, 5.923699144845e-06, 2.481195140848e-05, 3.352503821559e-07,
          5.544906479154e-06, 2.563707701226e+00, 3.426541267560e-01, 0.000000000000e+00},
      Row{3, 5, -2, 6.507128905786e-06, 2.682088733178e-05, 1.763099503790e-07, 5.995629590867e-06,
          2.563707701153e+00, 3.426541268066e-01, 0.000000000000e+00},
      Row{2, 1, 0.3, 4.149578409943e-06, 1.911607065228e-05, 9.731743882804e-08, 6.996744535932e-06,
          1.593200491887e+00, 2.041554887578e-01, 0.000000000000e+00},
      Row{5, 0.05, 0, 1.144344459141e-05, 2.614098769464e-06, 2.248778490397e-04,
          3.286900017922e-06, 1.758846659205e+00, 1.548897670226e+00, 0.000000000000e+00},
  }};
  expectRows(prepared({}, SQUARE), ROWS);
}

/** @test Every effect together on a 0.18 um channel, the substrate current included. */
TEST(MosfetBsim3Test, ShortChannelCardMatchesNgspice) {
  // The short-channel card, W=1u L=0.18u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.2, 1, 0, 7.746632401909e-10, 2.045123791228e-08, 4.834174143336e-10, 6.288129388357e-09,
          5.017043673009e-01, 3.829443076717e-02, 1.303340777661e-18},
      Row{0.5, 0.05, 0, 5.722983723900e-07, 1.230771785941e-05, 4.075320664424e-06,
          3.306115431458e-06, 5.095523208897e-01, 4.847819002516e-02, 0.000000000000e+00},
      Row{0.5, 1.5, -1, 3.858405208180e-09, 1.085702863147e-07, 1.952228663467e-09,
          2.345221055462e-08, 7.315484346670e-01, 4.209264679866e-02, 5.718118847261e-15},
      Row{0.9, 0.1, 0, 4.405919938037e-05, 1.287812842706e-04, 3.269069877566e-04,
          3.536916928716e-05, 5.091392707009e-01, 2.353545866799e-01, 0.000000000000e+00},
      Row{0.9, 1.8, 0, 1.011309144855e-04, 3.754575203504e-04, 1.327736374035e-05,
          9.706506826513e-05, 4.950955642788e-01, 2.415637046979e-01, 3.587630217610e-10},
      Row{1.8, 0.3, -1.5, 2.107996523916e-04, 1.773418247320e-04, 4.421716871298e-04,
          4.601374266842e-05, 8.331001819622e-01, 4.830997574774e-01, 0.000000000000e+00},
      Row{1.8, 1.8, -1.5, 3.211211212056e-04, 3.932922072618e-04, 2.096844516858e-05,
          8.631836475548e-05, 8.269042117421e-01, 4.849489251369e-01, 1.166165461914e-10},
      Row{1.2, 1, 0.3, 2.310391158141e-04, 4.050102377927e-04, 2.284690925485e-05,
          6.763714844997e-05, 4.313168280827e-01, 3.660512332992e-01, 2.065768353592e-17},
      Row{1.8, 3, 0, 4.950353577552e-04, 4.027686983549e-04, 2.177072881253e-05, 1.094548863232e-04,
          4.851823597455e-01, 5.603517236686e-01, 1.774483707797e-07},
  }};
  expectRows(prepared(shortChannelCard(), SHORT), ROWS);
}

/** @test A P-channel card, at the voltages of its N-channel image. */
TEST(MosfetBsim3Test, PChannelCardMatchesNgspice) {
  // The short-channel card as PMOS with VTH0=-0.41 U0=110 VSAT=9e4, W=1u L=0.18u, 27 C.
  // ngspice was given every voltage negated and reports the device as N-channel.
  const std::array<Row, 9> ROWS = {{
      Row{0.2, 1, 0, 9.934832585948e-11, 2.638113005348e-09, 5.333661302877e-11, 8.276578056691e-10,
          5.417043673009e-01, 3.922082005032e-02, 0.000000000000e+00},
      Row{0.5, 0.05, 0, 1.007205960900e-07, 2.303840040338e-06, 6.091048001312e-07,
          6.291274928743e-07, 5.495523208897e-01, 4.411023673837e-02, 0.000000000000e+00},
      Row{0.5, 1.5, -1, 4.342554764714e-10, 1.234464139276e-08, 1.912857358361e-10,
          2.696013243699e-09, 7.715484346670e-01, 4.324102307146e-02, 6.368765860692e-16},
      Row{0.9, 0.1, 0, 1.791015536651e-05, 6.424777166001e-05, 1.344457102339e-04,
          1.772527766461e-05, 5.491392707009e-01, 2.496261719172e-01, 0.000000000000e+00},
      Row{0.9, 1.8, 0, 4.199005059672e-05, 1.970358231999e-04, 6.158444508219e-06,
          5.135943201877e-05, 5.350955642788e-01, 2.580658216617e-01, 1.304098862540e-10},
      Row{1.8, 0.3, -1.5, 1.016930772165e-04, 9.894662268393e-05, 2.302570806607e-04,
          2.678949543248e-05, 8.731001819622e-01, 5.859300075570e-01, 0.000000000000e+00},
      Row{1.8, 1.8, -1.5, 1.698436614211e-04, 2.476449841871e-04, 1.276588930135e-05,
          5.725839073533e-05, 8.669042117421e-01, 5.887327787753e-01, 1.797413386458e-11},
      Row{1.2, 1, 0.3, 1.172876515431e-04, 2.486741819402e-04, 1.428802974466e-05,
          4.206997594952e-05, 4.713168280827e-01, 4.275900508703e-01, 0.000000000000e+00},
      Row{1.8, 3, 0, 2.921152845681e-04, 2.830757861246e-04, 1.474718579580e-05, 8.323965869776e-05,
          5.251823597455e-01, 6.841137034691e-01, 6.723008375193e-08},
  }};
  expectRows(prepared(pChannelCard(), SHORT), ROWS);
}

/** @test Body coefficients derived from the doping profile. */
TEST(MosfetBsim3Test, ProfileCardMatchesNgspice) {
  // .model NMOS (LEVEL=8 VERSION=3.3.0 TOX=9n NCH=1.2e17 NSUB=4e16 XT=0.18u VBM=-4 VTH0=0.6),
  // W=4u L=0.5u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 4.143160123325e-12, 1.239085003458e-10, 1.643320659914e-12, 4.055443549603e-11,
          7.623763547635e-01, 3.912620010451e-02, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 1.787134702711e-07, 4.603970448522e-06, 1.918882808766e-07,
          1.321978146514e-06, 7.730286454294e-01, 4.325349041387e-02, 0.000000000000e+00},
      Row{0.7, 2, -1, 1.141194785324e-09, 3.615426635618e-08, 6.359000092689e-10,
          5.483882357330e-09, 9.610105159570e-01, 4.468111091073e-02, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 1.375628096225e-04, 2.059565436811e-04, 4.863932524026e-04,
          6.656329712815e-05, 7.724679985522e-01, 4.590343892521e-01, 0.000000000000e+00},
      Row{1.5, 3, 0, 2.782487674591e-04, 5.491938697389e-04, 2.063772375928e-05, 1.328021377112e-04,
          7.567698859920e-01, 4.657206306651e-01, 0.000000000000e+00},
      Row{3, 0.5, -2, 6.436020741658e-04, 3.128032295863e-04, 8.890832420240e-04,
          4.420689337822e-05, 1.098948525761e+00, 1.090916095571e+00, 0.000000000000e+00},
      Row{3, 5, -2, 1.305443416092e-03, 7.737625450463e-04, 2.339644436285e-04, 4.687108354511e-05,
          1.029573536722e+00, 1.108339924176e+00, 0.000000000000e+00},
      Row{2, 1, 0.3, 5.451853966354e-04, 5.995895089170e-04, 6.405177273677e-05, 6.093699497552e-05,
          7.010886281200e-01, 6.657575845231e-01, 0.000000000000e+00},
      Row{5, 0.05, 0, 1.572253027922e-04, 1.840815289674e-05, 3.072683838574e-03,
          1.775315312008e-05, 7.733089688679e-01, 1.629450235012e+00, 0.000000000000e+00},
  }};
  expectRows(prepared(profileCard(), HALF_MICRON), ROWS);
}

/** @test MOBMOD=2: mobility by the gate drive alone. */
TEST(MosfetBsim3Test, SecondMobilityFormMatchesNgspice) {
  // The short-channel card with MOBMOD=2, W=1u L=0.18u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.2, 1, 0, 5.934714727833e-10, 1.566798446447e-08, 3.569452138374e-10, 4.861019614885e-09,
          5.017043673009e-01, 3.865525283560e-02, 0.000000000000e+00},
      Row{0.5, 0.05, 0, 4.594146458442e-07, 9.934684104650e-06, 3.259454437185e-06,
          2.693552812292e-06, 5.095523208897e-01, 4.905215522960e-02, 0.000000000000e+00},
      Row{0.5, 1.5, -1, 2.828829907982e-09, 7.960572207025e-08, 1.372567665287e-09,
          1.720353628679e-08, 7.315484346670e-01, 4.258665455378e-02, 4.173515095527e-15},
      Row{0.9, 0.1, 0, 3.970744245919e-05, 1.275444769764e-04, 2.975294060813e-04,
          3.491068100712e-05, 5.091392707009e-01, 2.425387775034e-01, 0.000000000000e+00},
      Row{0.9, 1.8, 0, 9.286493717901e-05, 3.720950146510e-04, 1.242699322278e-05,
          9.637792891477e-05, 4.950955642788e-01, 2.488956116718e-01, 3.106391622865e-10},
      Row{1.8, 0.3, -1.5, 2.404813235994e-04, 2.663675985855e-04, 4.854809011720e-04,
          4.804489188867e-05, 8.331001819622e-01, 4.494939161200e-01, 0.000000000000e+00},
      Row{1.8, 1.8, -1.5, 3.519888945918e-04, 4.834614262827e-04, 2.215016355425e-05,
          8.738115727781e-05, 8.269042117421e-01, 4.513680639736e-01, 1.833189536543e-10},
      Row{1.2, 1, 0.3, 2.282832040701e-04, 4.345738502372e-04, 2.277136322945e-05,
          6.996398295301e-05, 4.313168280827e-01, 3.686139976701e-01, 1.820451626802e-17},
      Row{1.8, 3, 0, 5.212968819714e-04, 4.605121541097e-04, 2.207413387721e-05, 9.910827112995e-05,
          4.851823597455e-01, 5.347902156707e-01, 2.037142551619e-07},
  }};
  MosfetBsim3Model card = shortChannelCard();
  card.mobMod = 2;
  expectRows(prepared(card, SHORT), ROWS);
}

/** @test MOBMOD=3: the body bias as a factor, UC left to that form's default. */
TEST(MosfetBsim3Test, ThirdMobilityFormMatchesNgspice) {
  // The short-channel card with MOBMOD=3 and no UC, W=1u L=0.18u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.2, 1, 0, 7.746632401909e-10, 2.045123791228e-08, 4.834174143336e-10, 6.291722284749e-09,
          5.017043673009e-01, 3.829443076717e-02, 1.303340777661e-18},
      Row{0.5, 0.05, 0, 5.722983723900e-07, 1.230771785941e-05, 4.075320664424e-06,
          3.308550178885e-06, 5.095523208897e-01, 4.847819002516e-02, 0.000000000000e+00},
      Row{0.5, 1.5, -1, 3.805509550719e-09, 1.070820332469e-07, 1.923268633946e-09,
          2.322013869746e-08, 7.315484346670e-01, 4.211738938075e-02, 5.638460113074e-15},
      Row{0.9, 0.1, 0, 4.405919938037e-05, 1.287812842706e-04, 3.269069877566e-04,
          3.572031288721e-05, 5.091392707009e-01, 2.353545866799e-01, 0.000000000000e+00},
      Row{0.9, 1.8, 0, 1.011309144855e-04, 3.754575203504e-04, 1.327736374035e-05,
          9.771816551542e-05, 4.950955642788e-01, 2.415637046979e-01, 3.587630217610e-10},
      Row{1.8, 0.3, -1.5, 2.038246768240e-04, 1.689843618175e-04, 4.311203862053e-04,
          5.028887277818e-05, 8.331001819622e-01, 4.914039511609e-01, 0.000000000000e+00},
      Row{1.8, 1.8, -1.5, 3.133972020015e-04, 3.834027317856e-04, 2.064422427655e-05,
          9.133602765590e-05, 8.269042117421e-01, 4.932736572597e-01, 1.037993946577e-10},
      Row{1.2, 1, 0.3, 2.315294421273e-04, 4.062083269117e-04, 2.286347341210e-05,
          6.921613613726e-05, 4.313168280827e-01, 3.655949274708e-01, 2.112568702366e-17},
      Row{1.8, 3, 0, 4.950353577552e-04, 4.027686983549e-04, 2.177072881253e-05, 1.142990852813e-04,
          4.851823597455e-01, 5.603517236686e-01, 1.774483707797e-07},
  }};
  MosfetBsim3Model card = shortChannelCard();
  card.mobMod = 3;
  card.uc.value.reset();
  expectRows(prepared(card, SHORT), ROWS);
}

/** @test A device at 125 C of a card measured at 27 C. */
TEST(MosfetBsim3Test, CardAtAnotherTemperatureMatchesNgspice) {
  // The short-channel card, W=1u L=0.18u, 125 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.2, 1, 0, 5.281363146989e-09, 1.033878054927e-07, 2.514121628028e-09, 3.041941134217e-08,
          4.657889916554e-01, 5.140954511194e-02, 6.787907496999e-18},
      Row{0.5, 0.05, 0, 6.226262120726e-07, 9.799144926504e-06, 6.219687134745e-06,
          2.507733885278e-06, 4.736369452442e-01, 6.835868477344e-02, 0.000000000000e+00},
      Row{0.5, 1.5, -1, 2.224180780687e-08, 4.591130058096e-07, 8.742185656950e-09,
          9.374693254669e-08, 6.884502315758e-01, 5.681387425235e-02, 2.879766690509e-14},
      Row{0.9, 0.1, 0, 2.728461899725e-05, 8.294884714004e-05, 2.147562015057e-04,
          2.077010184791e-05, 4.732238950553e-01, 2.845317240574e-01, 0.000000000000e+00},
      Row{0.9, 1.8, 0, 6.906096350861e-05, 2.784379963740e-04, 8.799732279356e-06,
          6.568860923115e-05, 4.591801886332e-01, 2.924282344396e-01, 1.611734681173e-10},
      Row{1.8, 0.3, -1.5, 1.706465148664e-04, 1.822092136404e-04, 3.796830190115e-04,
          2.739835377628e-05, 7.864105716657e-01, 5.455942392188e-01, 0.000000000000e+00},
      Row{1.8, 1.8, -1.5, 2.763928214402e-04, 3.879612085337e-04, 1.758396370663e-05,
          6.146320011228e-05, 7.802146014456e-01, 5.480315933620e-01, 4.853977107739e-11},
      Row{1.2, 1, 0.3, 1.670584165638e-04, 3.215271116579e-04, 1.844121538338e-05,
          4.558062333852e-05, 3.975563749759e-01, 4.403086060375e-01, 0.000000000000e+00},
      Row{1.8, 3, 0, 4.024034786582e-04, 3.958516432520e-04, 1.746919178509e-05, 7.643980064178e-05,
          4.492669841000e-01, 6.405062075999e-01, 1.087964841275e-07},
  }};
  MosfetBsim3Instance instance = SHORT;
  instance.temp = 273.15 + 125.0;
  expectRows(prepared(shortChannelCard(), instance), ROWS);
}

/* ----------------------------- Preparation ----------------------------- */

/** @test What a card leaves out is derived from its process parameters. */
TEST(MosfetBsim3Test, PrepareDerivesWhatTheCardLeavesOut) {
  // The defaults: TOX = 15 nm, NCH = 1.7e17 and NSUB = 6e16 per cm^3, XT = 0.155 um, VBM = -3 V,
  // XJ = 0.15 um, U0 = 670 cm^2/V/s, VSAT = 8e4 m/s, on W = L = 5 um at 300.15 K. With the
  // model's constants (eps_ox = 3.453133e-11 and eps_si = 1.03594e-10 F/m, q = 1.60219e-19 C):
  //   cox    = eps_ox / TOX                               = 2.3020887e-3 F/m^2
  //   gamma1 = 5.753e-12 sqrt(NCH) / cox                  = 1.0303785 V^0.5
  //   gamma2 = 5.753e-12 sqrt(NSUB) / cox                 = 0.61213604 V^0.5
  //   vbx    = -(phi - 7.7348e-4 NCH XT^2)                = -2.3170947 V
  //   K2     = (gamma1 - gamma2) (sqrt(phi - vbx) - sqrt(phi))
  //            / (2 (sqrt(phi (phi - VBM)) - phi) + VBM)  = -0.33087551
  //   K1     = gamma2 - 2 K2 sqrt(phi - VBM)              = 1.9092340 V^0.5
  //   vbsc   = 0.9 (phi - (K1 / 2 K2)^2)                  = -6.7337569 V
  //   VFB    = -1 V, so VTH0 - K1 sqrt(phi) = VFB + phi   = -0.15800898 V
  //   xdep0  = sqrt(2 eps_si / (q NCH 1e6)) sqrt(phi)     = 8.0030321e-8 m
  //   vbi    = vtm ln(1e20 NCH / ni^2)                    = phi + 0.16493920 V
  //   cdep0  = sqrt(q eps_si NCH 1e6 / (2 phi))
  //   lt     = sqrt(eps_si / eps_ox TOX xdep0)            = 6.0011372e-8 m
  //   f      = exp(-DROUT L / (2 lt)), DSUB being DROUT   = e^-23.33
  const MosfetBsim3Device DEVICE = prepared({}, SQUARE);
  EXPECT_DOUBLE_EQ(DEVICE.sign, 1.0);
  EXPECT_DOUBLE_EQ(DEVICE.leff, 5.0e-6);
  EXPECT_DOUBLE_EQ(DEVICE.weff, 5.0e-6);
  expectNearRelative(DEVICE.vtm, VTM, VALUE_TOL, "vtm");
  expectNearRelative(DEVICE.cox, 0.002302088666666667, VALUE_TOL, "cox");
  expectNearRelative(DEVICE.factor1, 0.0002121320445945905, VALUE_TOL, "sqrt(eps_si/eps_ox TOX)");
  expectNearRelative(DEVICE.phi, PHI, VALUE_TOL, "phi");
  expectNearRelative(DEVICE.k1ox, 1.9092340365544513, VALUE_TOL, "K1");
  expectNearRelative(DEVICE.k2ox, -0.33087550650020475, VALUE_TOL, "K2");
  expectNearRelative(DEVICE.vbsc, -6.733756940570364, VALUE_TOL, "vbsc");
  expectNearRelative(DEVICE.vthBase, -0.15800898454992562, VALUE_TOL, "VTH0 - K1 sqrt(phi)");
  expectNearRelative(DEVICE.xdepSlope, 8.7216936904204e-08, VALUE_TOL, "xdep0 / sqrt(phi)");
  expectNearRelative(DEVICE.vbiLessPhi, 0.1649392036165277, VALUE_TOL, "vbi - phi");
  expectNearRelative(DEVICE.weakScale, 0.014543094375322625, VALUE_TOL, "vtm cdep0 / cox");
  expectNearRelative(DEVICE.pclmLitl, 1.0680589871350739e-07, VALUE_TOL, "PCLM sqrt(3 XJ TOX)");
  expectNearRelative(DEVICE.theta0vb0, 7.385542455700228e-11, VALUE_TOL, "f + 2 f^2");
  expectNearRelative(DEVICE.thetaRout, 0.008600000028803616, VALUE_TOL,
                     "PDIBLC1 (f + 2 f^2) + PDIBLC2");
  expectNearRelative(DEVICE.u0temp, 0.067, VALUE_TOL, "U0 in m^2/V/s");
  expectNearRelative(DEVICE.vsatCox, 184.16709333333336, VALUE_TOL, "VSAT cox");
  expectNearRelative(DEVICE.esatLScale, 11.940298507462687, VALUE_TOL, "2 VSAT Leff / U0");
}

/** @test Body coefficients, threshold and flat band a card gives are taken as given. */
TEST(MosfetBsim3Test, PrepareTakesGivenThresholdParameters) {
  // One of K1 and K2 given: the other takes its fixed value and the profile is not used.
  MosfetBsim3Model card;
  card.k1.value = 0.62;
  MosfetBsim3Device device = prepared(card, SQUARE);
  EXPECT_DOUBLE_EQ(device.k1ox, 0.62);
  EXPECT_DOUBLE_EQ(device.k2ox, -0.0186);
  // 0.9 (phi - (K1 / 2 K2)^2) = -249 V is held at -30 V.
  EXPECT_DOUBLE_EQ(device.vbsc, -30.0);

  // VTH0 given: the gate depletes from VFB + phi = VTH0 - K1 sqrt(phi) = 0.063671637 V.
  card = {};
  card.k2.value = -0.03;
  card.vth0.value = 0.55;
  device = prepared(card, SQUARE);
  EXPECT_DOUBLE_EQ(device.k1ox, 0.53);
  EXPECT_DOUBLE_EQ(device.k2ox, -0.03);
  expectNearRelative(device.vthBase, 0.06367163743009407, VALUE_TOL, "VTH0 - K1 sqrt(phi)");
  expectNearRelative(device.polyOnset, 0.06367163743009407, VALUE_TOL, "VFB + phi");

  // VFB given and not VTH0: VTH0 = VFB + phi + K1 sqrt(phi).
  card = {};
  card.k1.value = 0.6;
  card.k2.value = 0.0;
  card.vfb.value = -0.9;
  device = prepared(card, SQUARE);
  expectNearRelative(device.vthBase, PHI - 0.9, VALUE_TOL, "VFB + phi");
  // No negative K2: the body bias is bounded by VBM or -30 V, whichever is lower.
  EXPECT_DOUBLE_EQ(device.vbsc, -30.0);

  // The card extracted at another oxide thickness: K1 and K2 scale by TOX / TOXM.
  card.tox = 9.0e-9;
  card.toxm = 8.5e-9;
  card.k2.value = 0.01;
  device = prepared(card, SQUARE);
  expectNearRelative(device.k1ox, 0.6 * 9.0 / 8.5, VALUE_TOL, "K1 TOX / TOXM");
  expectNearRelative(device.k2ox, 0.01 * 9.0 / 8.5, VALUE_TOL, "K2 TOX / TOXM");

  // A transistor's own shift moves VTH0 as written on the card: up for an
  // N-channel device, toward zero for a P-channel one.
  MosfetBsim3Instance shifted = SHORT;
  shifted.delvto = 0.02;
  const double N_SHIFT =
      prepared(shortChannelCard(), shifted).vthBase - prepared(shortChannelCard(), SHORT).vthBase;
  const double P_SHIFT =
      prepared(pChannelCard(), shifted).vthBase - prepared(pChannelCard(), SHORT).vthBase;
  EXPECT_NEAR(N_SHIFT, 0.02, 1e-15);
  EXPECT_NEAR(P_SHIFT, -0.02, 1e-15);
}

/** @test The channel is the drawn size less offsets that themselves depend on the size. */
TEST(MosfetBsim3Test, PrepareAppliesSizeOffsets) {
  // W = 1 um, L = 0.5 um.
  //   dL = LINT + LL / L^LLN + LW / W^LWN + LWL / (L^LLN W^LWN)
  //      = 2e-8 + 1e-15 / 5e-7 + 2e-15 / 1e-6 + 1e-21 / 5e-13          = 2.6e-8 m
  //   dW = WINT + WL / L^WLN + WW / W^WWN + WWL / (L^WLN W^WWN), WLN = 2
  //      = 1e-8 + 1e-21 / 2.5e-13 + 3e-15 / 1e-6 + 5e-28 / 2.5e-19     = 1.9e-8 m
  //   Leff = L + XL - 2 dL = 5e-7 - 1e-8 - 5.2e-8                      = 4.38e-7 m
  //   Weff = W + XW - 2 dW = 1e-6 + 2e-8 - 3.8e-8                      = 9.82e-7 m
  MosfetBsim3Model card;
  card.lint = 2.0e-8;
  card.ll = 1.0e-15;
  card.lw = 2.0e-15;
  card.lwl = 1.0e-21;
  card.xl = -1.0e-8;
  card.wint = 1.0e-8;
  card.wl = 1.0e-21;
  card.wln = 2.0;
  card.ww = 3.0e-15;
  card.wwl = 5.0e-28;
  card.xw = 2.0e-8;
  const MosfetBsim3Device DEVICE = prepared(card, {.w = 1.0e-6, .l = 0.5e-6});
  expectNearRelative(DEVICE.leff, 4.38e-7, VALUE_TOL, "leff");
  expectNearRelative(DEVICE.weff, 9.82e-7, VALUE_TOL, "weff");
}

/** @test A binned parameter is X + LX / Leff + WX / Weff + PX / (Leff Weff), in the card's unit. */
TEST(MosfetBsim3Test, PrepareScalesParametersWithTheChannelSize) {
  // Leff = 0.5 um, Weff = 2 um; sizes in micrometres:
  //   ETA0 = 0.08 + 0.01 / 0.5 - 0.02 / 2 + 0.003 / (0.5 * 2) = 0.093
  //   UC   = -4.65e-11 (its default) + 1e-11 / 0.5            = -2.65e-11 m/V^2
  const MosfetBsim3Instance INSTANCE{.w = 2.0e-6, .l = 0.5e-6};
  MosfetBsim3Model card;
  card.eta0 = {0.08, 0.01, -0.02, 0.003};
  card.uc.l = 1.0e-11;
  MosfetBsim3Device device = prepared(card, INSTANCE);
  expectNearRelative(device.eta0, 0.093, VALUE_TOL, "ETA0, micrometres");
  expectNearRelative(device.uc, -2.65e-11, VALUE_TOL, "UC, micrometres");

  // The same coefficients for sizes in metres.
  card.binUnit = 2;
  card.eta0 = {0.08, 0.01e-6, -0.02e-6, 0.003e-12};
  card.uc.l = 1.0e-17;
  device = prepared(card, INSTANCE);
  expectNearRelative(device.eta0, 0.093, VALUE_TOL, "ETA0, metres");
  expectNearRelative(device.uc, -2.65e-11, VALUE_TOL, "UC, metres");
}

/** @test The charge's binned parameters scale with the channel's size likewise. */
TEST(MosfetBsim3Test, PrepareScalesTheChargesParametersWithTheChannelSize) {
  // Leff = 0.5 um, Weff = 2 um, for the current and the charge alike; sizes in micrometres:
  //   NOFF   = 1.5 + 0.1 / 0.5 + 0.2 / 2 + 0.05 / 1      = 1.85
  //   VOFFCV = -0.05 + 0.01 / 0.5 - 0.02 / 2 + 0.004 / 1 = -0.036 V
  //   ACDE   = 0.8 + 0.1 / 0.5 = 1, times (NCH / 2e16)^-0.25 = 0.58565960 m/V
  //   MOIN   = 10 + 1 / 0.5 + 2 / 2 = 13, so MOIN vtm K1^2 = 1.2256332 V^2
  //   CLC    = 0.1 um + 0.05 um / 0.5 = 0.2 um and CLE = 0.6 + 0.1 / 0.5 + 0.2 / 2 = 0.9, so
  //            1 + (CLC / L)^CLE = 1 + 0.4^0.9 = 1.4383833
  //   CGSL   = 1e-10 + 2e-11 / 0.5 = 1.4e-10 F/m, 0.28 fF on the width
  //   CGDL   = 2e-10 + 4e-11 / 2 = 2.2e-10 F/m, 0.44 fF on the width
  //   CKAPPA = 0.5 + 0.05 / 0.5 + 0.01 / 1 = 0.61 V
  //   CF     = 1e-10 + 1e-11 / 0.5 = 1.2e-10 F/m, with 0.6 XJ cox = 2.0718798e-10 F/m
  //            an overlap of 0.65437596 fF at each end
  const MosfetBsim3Instance INSTANCE{.w = 2.0e-6, .l = 0.5e-6};
  MosfetBsim3Model card;
  card.noff = {1.5, 0.1, 0.2, 0.05};
  card.voffcv = {-0.05, 0.01, -0.02, 0.004};
  card.acde = {0.8, 0.1, 0.0, 0.0};
  card.moin = {10.0, 1.0, 2.0, 0.0};
  card.clc = {1.0e-7, 0.5e-7, 0.0, 0.0};
  card.cle = {0.6, 0.1, 0.2, 0.0};
  card.cgsl = {1.0e-10, 2.0e-11, 0.0, 0.0};
  card.cgdl = {2.0e-10, 0.0, 4.0e-11, 0.0};
  card.ckappa = {0.5, 0.05, 0.0, 0.01};
  card.cf.value = 1.0e-10;
  card.cf.l = 1.0e-11;
  const MosfetBsim3Device DEVICE = prepared(card, INSTANCE);
  const auto& c = DEVICE.cv;
  expectNearRelative(c.noff, 1.85, VALUE_TOL, "NOFF");
  expectNearRelative(c.voffcv, -0.036, VALUE_TOL, "VOFFCV");
  expectNearRelative(c.acde, 0.5856596027429395, VALUE_TOL, "ACDE");
  expectNearRelative(c.surfaceScale, 1.2256331921481116, VALUE_TOL, "MOIN vtm K1^2");
  expectNearRelative(c.abulkFactor, 1.438383290554087, VALUE_TOL, "1 + (CLC / L)^CLE");
  expectNearRelative(c.cgsl, 2.8e-16, VALUE_TOL, "CGSL");
  expectNearRelative(c.cgdl, 4.4e-16, VALUE_TOL, "CGDL");
  expectNearRelative(c.ckappa, 0.61, VALUE_TOL, "CKAPPA");
  expectNearRelative(c.cgso, 6.5437596e-16, VALUE_TOL, "overlap with CF");
  expectNearRelative(c.cgdo, 6.5437596e-16, VALUE_TOL, "overlap with CF");
}

/** @test Mobility, velocity, resistance and thermal voltage move from TNOM to the device's
 *        temperature; the surface potential stays at TNOM's. */
TEST(MosfetBsim3Test, PrepareMovesParametersToTheDeviceTemperature) {
  // The defaults with RDSW = 200, PRT = 50, WR = 0.9 at 400.15 K, measured at 300.15 K:
  // r = 400.15 / 300.15 - 1 = 0.33316675.
  //   UA   = 2.25e-9 + 4.31e-9 r        = 3.6859487e-9 m/V
  //   UB   = 5.87e-19 - 7.61e-18 r      = -1.9483990e-18 m^2/V^2
  //   UC   = -4.65e-11 - 5.6e-11 r      = -6.5157338e-11 m/V^2
  //   U0   = 0.067 (1 + r)^-1.5         = 0.043525933 m^2/V/s
  //   VSAT = 8e4 - 3.3e4 r, times cox   = 158.85677 F/m/s
  //   Rds  = (RDSW + PRT r) / (Weff 1e6)^WR = 216.65834 / 5^0.9 = 50.898197 ohm
  //   vtm  = 8.617087e-5 * 400.15       = 0.034481274 V
  MosfetBsim3Model card;
  card.rdsw = {200.0};
  card.prt = {50.0};
  card.wr = {0.9};
  MosfetBsim3Instance hot = SQUARE;
  hot.temp = 400.15;
  const MosfetBsim3Device DEVICE = prepared(card, hot);
  expectNearRelative(DEVICE.ua, 3.6859486923205066e-09, VALUE_TOL, "ua");
  expectNearRelative(DEVICE.ub, -1.948398967183075e-18, VALUE_TOL, "ub");
  expectNearRelative(DEVICE.uc, -6.515733799766783e-11, VALUE_TOL, "uc");
  expectNearRelative(DEVICE.u0temp, 0.043525933319363205, VALUE_TOL, "u0temp");
  expectNearRelative(DEVICE.vsatCox, 158.85677316008665, VALUE_TOL, "vsat cox");
  expectNearRelative(DEVICE.rds0, 50.89819748060228, VALUE_TOL, "rds0");
  expectNearRelative(DEVICE.vtm, 0.0344812736305, VALUE_TOL, "vtm");
  expectNearRelative(DEVICE.tempRatio, 0.33316674995835416, VALUE_TOL, "T / TNOM - 1");
  expectNearRelative(DEVICE.kt2Temp, 0.007329668499083791, VALUE_TOL, "KT2 (T / TNOM - 1)");
  EXPECT_DOUBLE_EQ(DEVICE.phi, prepared(card, SQUARE).phi);

  // A transistor's own mobility multiplier.
  hot.mulu0 = 0.9;
  expectNearRelative(prepared(card, hot).u0temp, 0.9 * 0.043525933319363205, VALUE_TOL,
                     "MULU0 u0temp");
}

/** @test Dopings are taken per cubic centimetre or per cubic metre, mobility in cm^2 or m^2. */
TEST(MosfetBsim3Test, PrepareTakesDopingsAndMobilityInEitherUnit) {
  MosfetBsim3Model centimetres;
  centimetres.nch.value = 2.0e17;
  centimetres.ngate = {8.0e19};
  centimetres.u0.value = 450.0;
  MosfetBsim3Model metres;
  metres.nch.value = 2.0e23;
  metres.ngate = {8.0e25};
  metres.u0.value = 0.045;
  const MosfetBsim3Device A = prepared(centimetres, SQUARE);
  const MosfetBsim3Device B = prepared(metres, SQUARE);
  EXPECT_TRUE(A.polyDepletion);
  EXPECT_TRUE(B.polyDepletion);
  expectNearRelative(B.phi, A.phi, VALUE_TOL, "phi");
  expectNearRelative(B.polyScale, A.polyScale, VALUE_TOL, "q eps_si NGATE / cox^2");
  expectNearRelative(B.u0temp, A.u0temp, VALUE_TOL, "u0temp");
  expectNearRelative(A.u0temp, 0.045, VALUE_TOL, "u0temp");

  // A gate doped at or below 1e18 per cm^3 is not depleted.
  centimetres.ngate = {1.0e18};
  EXPECT_FALSE(prepared(centimetres, SQUARE).polyDepletion);
}

/** @test A junction's saturation current is JS times its area plus JSW times its perimeter, moved
 *        to the device's temperature, and 1e-14 A where neither is given. */
TEST(MosfetBsim3Test, PrepareTakesJunctionCurrentsFromAreaAndPerimeter) {
  MosfetBsim3Model card;
  card.js = 2.0e-3;
  card.jsw = 1.0e-9;
  card.nj = 1.2;
  card.xti = 2.5;
  card.ijth = 1.0e-6;
  MosfetBsim3Instance instance{
      .w = 1.0e-6, .l = 0.5e-6, .m = 4.0, .ad = 0.5e-12, .as = 0.8e-12, .pd = 3.0e-6, .ps = 3.6e-6};

  // At TNOM, of one of the four devices in parallel:
  //   drain  0.5e-12 * 2e-3 + 3.0e-6 * 1e-9 = 4.0e-15 A
  //   source 0.8e-12 * 2e-3 + 3.6e-6 * 1e-9 = 5.2e-15 A
  MosfetBsim3Device device = prepared(card, instance);
  expectNearRelative(device.isDrain, 4.0e-15, VALUE_TOL, "isDrain");
  expectNearRelative(device.isSource, 5.2e-15, VALUE_TOL, "isSource");
  expectNearRelative(device.nvtm, 1.2 * VTM, VALUE_TOL, "NJ vtm");

  // At 85 C both densities are multiplied by
  //   exp((Eg(TNOM) / vtm(TNOM) - Eg(T) / vtm(T) + XTI ln(T / TNOM)) / NJ) = 758.97212,
  // Eg(358.15 K) = 1.0985852 eV, and a junction carries IJTH at NJ vtm ln(IJTH / Is + 1).
  instance.temp = 273.15 + 85.0;
  device = prepared(card, instance);
  expectNearRelative(device.isDrain, 3.03588846204606e-12, 1e-10, "isDrain at 85 C");
  expectNearRelative(device.isSource, 3.946655000659877e-12, 1e-10, "isSource at 85 C");
  expectNearRelative(device.nvtm, 0.0370345165086, VALUE_TOL, "NJ vtm at 85 C");
  expectNearRelative(device.vjdm, 0.4705238830862597, 1e-10, "vjdm");
  expectNearRelative(device.vjsm, 0.4608073831322524, 1e-10, "vjsm");

  // Neither area nor perimeter: 1e-14 A, whatever the densities.
  device = prepared(card, {.w = 1.0e-6, .l = 0.5e-6});
  EXPECT_DOUBLE_EQ(device.isDrain, 1.0e-14);
  EXPECT_DOUBLE_EQ(device.isSource, 1.0e-14);
}

/**
 * @test A device temperature or a TNOM that is not a finite number of kelvins above zero
 *       is refused, each by itself, and the device left alone; a cold device is taken.
 */
TEST(MosfetBsim3Test, PrepareRefusesATemperatureNotAboveZero) {
  const double INFINITE = std::numeric_limits<double>::infinity();
  const double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();
  for (const double KELVIN : {0.0, -1.0, INFINITE, -INFINITE, NOT_A_NUMBER}) {
    for (const bool NOMINAL : {false, true}) {
      for (const bool SHORT_CHANNEL : {false, true}) {
        MosfetBsim3Model card = SHORT_CHANNEL ? shortChannelCard() : MosfetBsim3Model{};
        MosfetBsim3Instance instance = SHORT_CHANNEL ? SHORT : SQUARE;
        (NOMINAL ? card.tnom : instance.temp) = KELVIN;
        MosfetBsim3Device device;
        device.leff = -1.0;
        EXPECT_FALSE(MosfetBsim3::prepare(card, instance, device))
            << KELVIN << " K as " << (NOMINAL ? "TNOM" : "the device's");
        EXPECT_EQ(device.leff, -1.0) << KELVIN << " K as " << (NOMINAL ? "TNOM" : "the device's");
      }
    }
  }

  // -55 degrees Celsius.
  MosfetBsim3Instance cold = SQUARE;
  cold.temp = 218.15;
  MosfetBsim3Device device;
  ASSERT_TRUE(MosfetBsim3::prepare({}, cold, device));
  const auto AT = MosfetBsim3::evaluate(1.0, 2.0, 0.0, 0.0, device);
  EXPECT_GT(AT.channel.id, 0.0);
  for (const double VALUE : {AT.channel.id, AT.channel.gm, AT.channel.gds, AT.channel.gmbs, AT.ibd,
                             AT.ibs, AT.gbd, AT.gbs}) {
    EXPECT_TRUE(std::isfinite(VALUE));
  }
}

/**
 * @test A device is given out only when every quantity of it is a finite number: a card and
 *       temperatures that pass each test by themselves and leave the range of a double in
 *       what is derived from them are refused and the device left alone. Beside each, a
 *       card or a temperature near it is taken and its currents and derivatives are finite.
 */
TEST(MosfetBsim3Test, PrepareRefusesADeviceWithAQuantityThatIsNotFinite) {
  const auto REFUSED = [](const MosfetBsim3Model& card, const MosfetBsim3Instance& instance) {
    MosfetBsim3Device device;
    device.leff = -1.0;
    const bool TAKEN = MosfetBsim3::prepare(card, instance, device);
    return !TAKEN && device.leff == -1.0;
  };
  const auto FINITE = [](const MosfetBsim3Model& card, const MosfetBsim3Instance& instance) {
    MosfetBsim3Device device;
    if (!MosfetBsim3::prepare(card, instance, device)) {
      return false;
    }
    const auto AT = MosfetBsim3::evaluate(1.0, 1.0, 0.0, 0.0, device);
    bool finite = true;
    for (const double VALUE : {AT.channel.id, AT.channel.gm, AT.channel.gds, AT.channel.gmbs,
                               AT.ibd, AT.ibs, AT.gbd, AT.gbs}) {
      finite = finite && std::isfinite(VALUE);
    }
    return finite;
  };
  const auto AT_KELVIN = [](MosfetBsim3Model card, MosfetBsim3Instance instance, double kelvin) {
    card.tnom = kelvin;
    instance.temp = kelvin;
    return std::pair{card, instance};
  };

  // TNOM and the device at one cold temperature. At 4.2 K the intrinsic concentration is
  // zero in a double; at 15 K it is not, and its square is. Liquid nitrogen is a device.
  for (const bool SHORT_CHANNEL : {false, true}) {
    const MosfetBsim3Model CARD = SHORT_CHANNEL ? shortChannelCard() : MosfetBsim3Model{};
    const MosfetBsim3Instance INSTANCE = SHORT_CHANNEL ? SHORT : SQUARE;
    for (const double KELVIN : {4.2, 15.0}) {
      const auto [card, instance] = AT_KELVIN(CARD, INSTANCE, KELVIN);
      EXPECT_TRUE(REFUSED(card, instance)) << KELVIN << " K, short channel " << SHORT_CHANNEL;
    }
    for (const double KELVIN : {77.0, 300.15}) {
      const auto [card, instance] = AT_KELVIN(CARD, INSTANCE, KELVIN);
      EXPECT_TRUE(FINITE(card, instance)) << KELVIN << " K, short channel " << SHORT_CHANNEL;
    }
  }

  // A junction's current is its density times its area.
  MosfetBsim3Model card;
  MosfetBsim3Instance instance = SQUARE;
  card.js = 1e300;
  instance.ad = 1e10;
  instance.as = 20e-12;
  EXPECT_TRUE(REFUSED(card, instance)) << "JS times the drain's area not finite";
  instance.ad = 20e-12;
  instance.as = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "JS times the source's area not finite";
  card.js = 1e-4;
  instance.as = 20e-12;
  EXPECT_TRUE(FINITE(card, instance)) << "JS = 1e-4 A/m^2 on 20 um^2";

  // A junction's capacitance is the card's per area times its area. With no current
  // density the junction's current is nothing whatever the area.
  card = MosfetBsim3Model{};
  card.js = 0.0;
  card.jsw = 0.0;
  card.cj = std::numeric_limits<double>::max();
  instance = SQUARE;
  instance.ad = 10.0;
  instance.as = 20e-12;
  EXPECT_TRUE(REFUSED(card, instance)) << "CJ times the drain's area not finite";
  instance.ad = 20e-12;
  instance.as = 10.0;
  EXPECT_TRUE(REFUSED(card, instance)) << "CJ times the source's area not finite";
  card.cj = 5.0e-4;
  instance.as = 20e-12;
  EXPECT_TRUE(FINITE(card, instance)) << "CJ = 0.5 mF/m^2 on 20 um^2";

  // A value of the card that is not finite, or not a number.
  card = chargeCard();
  card.cgdo = std::numeric_limits<double>::infinity();
  EXPECT_TRUE(REFUSED(card, SHORT)) << "CGDO not finite";
  card.cgdo = 2.6e-10;
  EXPECT_TRUE(FINITE(card, SHORT)) << "CGDO = 0.26 nF/m";
  card = shortChannelCard();
  card.keta = {std::numeric_limits<double>::quiet_NaN()};
  EXPECT_TRUE(REFUSED(card, SHORT)) << "KETA not a number";
  card = shortChannelCard();
  card.ijth = std::numeric_limits<double>::quiet_NaN();
  EXPECT_TRUE(REFUSED(card, SHORT)) << "IJTH not a number";

  // A junction with no IJTH has no voltage at which it carries it, and a card with no
  // substrate current no voltage at which that sets in: such a device is taken.
  card = shortChannelCard();
  card.ijth = 0.0;
  EXPECT_TRUE(FINITE(card, SHORT)) << "IJTH = 0";
}

/**
 * @test A card value that a comparison or a clamp would turn into a finite setting is
 *       refused while it still shows that it is not a finite number, and the device is
 *       left alone: XPART, which selects how the channel's charge divides; the three
 *       junction capacitances and their temperature coefficients, which a fall past
 *       nothing takes to zero; the junction potentials and their falls, which are held at
 *       0.01 V from below; CLC and CLE, whose power is one at an exponent of zero; VBM,
 *       which bounds the body bias of the threshold's fit; and JS and JSW, which are
 *       taken as zero when negative, where a junction takes them. Beside each, finite
 *       values on the two sides of the selection are taken and give the model's setting
 *       for them.
 */
TEST(MosfetBsim3Test, PrepareRefusesAnInputASelectionWouldHide) {
  const double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();
  const double INFINITE = std::numeric_limits<double>::infinity();
  const auto REFUSED = [](const MosfetBsim3Model& card, const MosfetBsim3Instance& instance) {
    MosfetBsim3Device device;
    device.leff = -1.0;
    const bool TAKEN = MosfetBsim3::prepare(card, instance, device);
    return !TAKEN && device.leff == -1.0;
  };
  // A drain diffusion all along the gate and a source diffusion that goes round, at the
  // card's nominal temperature and 49.85 K above it.
  const MosfetBsim3Instance COOL = SHORT_WITH_DIFFUSIONS;
  MosfetBsim3Instance warm = SHORT_WITH_DIFFUSIONS;
  warm.temp = 350.0;
  const double WARMER = 350.0 - chargeCard().tnom;

  // How the channel's charge divides.
  for (const double XPART : {NOT_A_NUMBER, INFINITE, -INFINITE}) {
    MosfetBsim3Model card = chargeCard();
    card.xpart = XPART;
    EXPECT_TRUE(REFUSED(card, COOL)) << "XPART " << XPART;
  }
  struct Division {
    double xpart;
    bool channel;
    int partition;
  };
  for (const Division& at : {Division{-1.0, false, 0}, Division{0.0, true, 0},
                             Division{std::nextafter(0.5, 0.0), true, 0}, Division{0.5, true, 1},
                             Division{std::nextafter(0.5, 1.0), true, 2}, Division{1.0, true, 2}}) {
    MosfetBsim3Model card = chargeCard();
    card.xpart = at.xpart;
    const MosfetBsim3Device DEVICE = prepared(card, COOL);
    EXPECT_EQ(DEVICE.cv.channel, at.channel) << at.xpart;
    EXPECT_EQ(DEVICE.cv.partition, at.partition) << at.xpart;
  }

  // The junction capacitances, their potentials, and what moves each with temperature.
  for (const double BAD : {NOT_A_NUMBER, INFINITE, -INFINITE}) {
    for (double MosfetBsim3Model::* const FIELD :
         {&MosfetBsim3Model::cj, &MosfetBsim3Model::cjsw, &MosfetBsim3Model::tcj,
          &MosfetBsim3Model::tcjsw, &MosfetBsim3Model::tcjswg, &MosfetBsim3Model::pb,
          &MosfetBsim3Model::pbsw, &MosfetBsim3Model::tpb, &MosfetBsim3Model::tpbsw,
          &MosfetBsim3Model::tpbswg}) {
      MosfetBsim3Model card = chargeCard();
      card.*FIELD = BAD;
      EXPECT_TRUE(REFUSED(card, COOL)) << BAD << " at TNOM";
      EXPECT_TRUE(REFUSED(card, warm)) << BAD << " at 350 K";
    }
    for (std::optional<double> MosfetBsim3Model::* const FIELD :
         {&MosfetBsim3Model::cjswg, &MosfetBsim3Model::pbswg}) {
      MosfetBsim3Model card = chargeCard();
      card.*FIELD = BAD;
      EXPECT_TRUE(REFUSED(card, COOL)) << BAD << " at TNOM";
      EXPECT_TRUE(REFUSED(card, warm)) << BAD << " at 350 K";
    }
  }
  // A capacitance that is not a number under a coefficient that takes it to nothing.
  MosfetBsim3Model card = chargeCard();
  card.cj = NOT_A_NUMBER;
  card.tcj = -0.03;
  EXPECT_TRUE(REFUSED(card, warm)) << "CJ not a number, fallen to nothing";
  card = chargeCard();
  card.cjsw = NOT_A_NUMBER;
  card.tcjsw = -0.03;
  EXPECT_TRUE(REFUSED(card, warm)) << "CJSW not a number, fallen to nothing";
  card = chargeCard();
  card.cjswg = NOT_A_NUMBER;
  card.tcjswg = -0.03;
  EXPECT_TRUE(REFUSED(card, warm)) << "CJSWG not a number, fallen to nothing";

  // Finite coefficients on the two sides of that: the capacitance less a half, and none.
  card = chargeCard();
  card.tcj = 0.0;
  card.tcjsw = 0.0;
  card.tcjswg = 0.0;
  const MosfetBsim3Device PLAIN = prepared(card, warm);
  EXPECT_GT(PLAIN.cv.drain.bottom, 0.0);
  EXPECT_GT(PLAIN.cv.source.sidewall, 0.0);
  EXPECT_GT(PLAIN.cv.drain.gateSidewall, 0.0);
  EXPECT_EQ(PLAIN.cv.drain.sidewall, 0.0);
  card.tcj = -0.01;
  card.tcjsw = -0.01;
  card.tcjswg = -0.01;
  const MosfetBsim3Device LESS = prepared(card, warm);
  const double KEPT = 1.0 - 0.01 * WARMER;
  EXPECT_NEAR(LESS.cv.drain.bottom, KEPT * PLAIN.cv.drain.bottom, 1e-12 * PLAIN.cv.drain.bottom);
  EXPECT_NEAR(LESS.cv.source.sidewall, KEPT * PLAIN.cv.source.sidewall,
              1e-12 * PLAIN.cv.source.sidewall);
  EXPECT_NEAR(LESS.cv.drain.gateSidewall, KEPT * PLAIN.cv.drain.gateSidewall,
              1e-12 * PLAIN.cv.drain.gateSidewall);
  card.tcj = -0.03;
  card.tcjsw = -0.03;
  card.tcjswg = -0.03;
  const MosfetBsim3Device NONE = prepared(card, warm);
  for (const double FARADS :
       {NONE.cv.drain.bottom, NONE.cv.drain.gateSidewall, NONE.cv.source.bottom,
        NONE.cv.source.sidewall, NONE.cv.source.gateSidewall}) {
    EXPECT_EQ(FARADS, 0.0);
  }

  // A potential that has fallen with temperature, and one held at 0.01 V.
  card = chargeCard();
  card.pb = 1.0;
  card.tpb = 0.01;
  card.tpbsw = 1.0;
  const MosfetBsim3Device FALLEN = prepared(card, warm);
  EXPECT_NEAR(FALLEN.cv.pb, 1.0 - 0.01 * WARMER, 1e-12);
  EXPECT_EQ(FALLEN.cv.pbsw, 0.01);

  // The bulk charge factor's length and exponent.
  struct Power {
    double clc;
    double cle;
  };
  for (const Power& at :
       {Power{NOT_A_NUMBER, 0.0}, Power{INFINITE, -1.0}, Power{INFINITE, 0.0},
        Power{0.1e-6, NOT_A_NUMBER}, Power{0.1e-6, INFINITE}, Power{0.1e-6, -INFINITE}}) {
    card = chargeCard();
    card.clc = {at.clc};
    card.cle = {at.cle};
    EXPECT_TRUE(REFUSED(card, COOL)) << "CLC " << at.clc << ", CLE " << at.cle;
  }
  card = chargeCard();
  card.cle = {0.0};
  EXPECT_EQ(prepared(card, COOL).cv.abulkFactor, 2.0);

  // The bound of the threshold's fit, with both body coefficients on the card.
  for (const double VBM : {NOT_A_NUMBER, INFINITE, -INFINITE}) {
    card = chargeCard();
    card.k1.value = 0.5;
    card.k2.value = -0.02;
    card.vbm = {VBM};
    EXPECT_TRUE(REFUSED(card, COOL)) << "VBM " << VBM;
  }
  card = chargeCard();
  card.k1.value = 0.5;
  card.k2.value = -0.02;
  EXPECT_EQ(prepared(card, COOL).vbsc, -30.0);
  card.vbm = {-40.0};
  EXPECT_EQ(prepared(card, COOL).vbsc, -40.0);

  // The current densities of a junction that has an area or a perimeter. A junction
  // without either carries the model's own current, and does not take them.
  for (double MosfetBsim3Model::* const FIELD : {&MosfetBsim3Model::js, &MosfetBsim3Model::jsw}) {
    for (const double BAD : {NOT_A_NUMBER, INFINITE, -INFINITE}) {
      card = chargeCard();
      card.*FIELD = BAD;
      EXPECT_TRUE(REFUSED(card, COOL)) << "a current density " << BAD;
      const MosfetBsim3Device BARE = prepared(card, SHORT);
      EXPECT_EQ(BARE.isDrain, 1.0e-14) << BAD;
      EXPECT_EQ(BARE.isSource, 1.0e-14) << BAD;
    }
  }
  card = chargeCard();
  card.js = -1.0e-4;
  card.jsw = -1.0e-10;
  const MosfetBsim3Device NEGATIVE = prepared(card, COOL);
  EXPECT_EQ(NEGATIVE.isDrain, 0.0);
  EXPECT_EQ(NEGATIVE.isSource, 0.0);
}

/**
 * @test At any temperature a card is refused or gives a device whose currents and
 *       derivatives are finite: TNOM and the device together from 4.2 K, where the
 *       temperature laws are far outside what they were fitted to, to 1e8 K, and one of
 *       the two at room temperature with the other at either end.
 */
TEST(MosfetBsim3Test, DeviceAtAnyTemperatureIsRefusedOrFinite) {
  struct Kelvins {
    double nominal;
    double device;
  };
  std::vector<Kelvins> temperatures;
  for (const double KELVIN : {4.2, 15.0, 77.0, 218.15, 300.15, 450.0, 1000.0, 1.0e8}) {
    temperatures.push_back({KELVIN, KELVIN});
  }
  for (const double KELVIN : {4.2, 15.0, 1000.0, 1.0e8}) {
    temperatures.push_back({300.15, KELVIN});
    temperatures.push_back({KELVIN, 300.15});
  }
  for (const Kelvins& AT_T : temperatures) {
    int which = 0;
    for (MosfetBsim3Model model :
         {MosfetBsim3Model{}, shortChannelCard(), chargeCard(), profileCard(), pChannelCard()}) {
      model.tnom = AT_T.nominal;
      MosfetBsim3Instance instance = SHORT_WITH_DIFFUSIONS;
      instance.temp = AT_T.device;
      MosfetBsim3Device device;
      device.leff = -1.0;
      if (!MosfetBsim3::prepare(model, instance, device)) {
        EXPECT_EQ(device.leff, -1.0) << AT_T.nominal << " K, " << AT_T.device << " K, " << which;
      } else {
        for (const double GATE : {0.0, 1.0, 3.0}) {
          const auto AT = MosfetBsim3::evaluate(1.0, GATE, 0.0, 0.0, device);
          for (const double VALUE : {AT.channel.id, AT.channel.gm, AT.channel.gds, AT.channel.gmbs,
                                     AT.ibd, AT.ibs, AT.gbd, AT.gbs}) {
            EXPECT_TRUE(std::isfinite(VALUE)) << AT_T.nominal << " K, " << AT_T.device
                                              << " K, card " << which << ", gate " << GATE;
          }
        }
      }
      ++which;
    }
  }
}

/** @test A card or a geometry that cannot be a device is refused and the device left alone. */
TEST(MosfetBsim3Test, PrepareRefusesWhatCannotBeADevice) {
  const auto REFUSED = [](const MosfetBsim3Model& card, const MosfetBsim3Instance& instance) {
    MosfetBsim3Device device;
    device.leff = -1.0;
    const bool TAKEN = MosfetBsim3::prepare(card, instance, device);
    return !TAKEN && device.leff == -1.0;
  };
  const auto REFUSED_WITH = [&REFUSED](void (*change)(MosfetBsim3Model&)) {
    MosfetBsim3Model card;
    change(card);
    return REFUSED(card, SQUARE);
  };

  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.tox = 0.0; })) << "TOX not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.toxm = 0.0; })) << "TOXM not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.mobMod = 0; })) << "MOBMOD below 1";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.mobMod = 4; })) << "MOBMOD above 3";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.nj = 0.0; })) << "NJ not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.ijth = -1.0e-3; })) << "IJTH negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.lint = 2.5e-6; })) << "no length left";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.wint = 2.5e-6; })) << "no width left";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.nlx = {-6.0e-6}; })) << "NLX below -Leff";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.nch.value = 0.0; })) << "NCH not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.nsub = {0.0}; })) << "NSUB not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.ngate = {-1.0}; })) << "NGATE negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.xj = {0.0}; })) << "XJ not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.dvt1 = {-0.1}; })) << "DVT1 negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.dvt1w = {-1.0}; })) << "DVT1W negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.w0 = {-5.0e-6}; })) << "W0 = -Weff";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.dsub.value = -0.1; })) << "DSUB negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.b1 = {-5.0e-6}; })) << "B1 = -Weff";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.u0.value = 0.0; })) << "no mobility";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.delta = {-0.01}; })) << "DELTA negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.vsat = {0.0}; })) << "VSAT not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.pclm = {0.0}; })) << "PCLM not positive";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.drout = {-0.1}; })) << "DROUT negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.pscbe1 = {-1.0}; }))
      << "PSCBE1 negative with PSCBE2 positive";

  // A gate doping above 1e25 after the scaling with size: 1e21 / 5e-6 m.
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) {
    c.binUnit = 2;
    c.ngate = {8.0e19, 1.0e21};
  })) << "NGATE above 1e25";

  // The intrinsic concentration at 300.15 K is 1.45e10 per cm^3 in the model.
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.nch.value = 1.44e10; }))
      << "no surface potential";
  MosfetBsim3Model card;
  card.nch.value = 1.46e10;
  MosfetBsim3Device device;
  EXPECT_TRUE(MosfetBsim3::prepare(card, SQUARE, device)) << "NCH just above intrinsic";

  // A saturation velocity that falls to nothing at the device's temperature:
  // 1e4 - 3.3e4 (400.15 / 300.15 - 1) = -995 m/s.
  card = {};
  card.vsat = {1.0e4};
  EXPECT_TRUE(MosfetBsim3::prepare(card, SQUARE, device));
  MosfetBsim3Instance hot = SQUARE;
  hot.temp = 400.15;
  EXPECT_TRUE(REFUSED(card, hot)) << "VSAT not positive at temperature";

  EXPECT_TRUE(REFUSED({}, {.w = 0.0, .l = 5.0e-6})) << "W not positive";
  EXPECT_TRUE(REFUSED({}, {.w = 5.0e-6, .l = 0.0})) << "L not positive";
  EXPECT_TRUE(REFUSED({}, {.w = 5.0e-6, .l = 5.0e-6, .m = 0.0})) << "M not positive";
  MosfetBsim3Instance still = SQUARE;
  still.mulu0 = 0.0;
  EXPECT_TRUE(REFUSED({}, still)) << "MULU0 not positive";

  // The charge: a form of it that is not built, and no size left for it.
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.capMod = 2; })) << "CAPMOD 2";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.capMod = 4; })) << "CAPMOD 4";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.clc = {-1.0e-9}; })) << "CLC negative";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.dlc = 2.5e-6; })) << "no length of charge";
  EXPECT_TRUE(REFUSED_WITH([](MosfetBsim3Model& c) { c.dwc = 2.5e-6; })) << "no width of charge";
  card = {};
  card.clc = {0.0};
  card.dlc = 2.4e-6;
  card.dwc = 2.4e-6;
  EXPECT_TRUE(MosfetBsim3::prepare(card, SQUARE, device)) << "CLC zero, some size left";
}

/* ----------------------------- Channel ----------------------------- */

/** @test The channel from a body state is the channel at that state's body bias, and the device
 *        carries the state of a bulk tied to the source. */
TEST(MosfetBsim3Test, ChannelFromABodyStateIsTheChannelAtThatBodyBias) {
  const MosfetBsim3Device DEVICE = prepared(shortChannelCard(), SHORT);
  for (const double VBS : {-1.5, -0.2, 0.0, 0.3}) {
    SCOPED_TRACE(testing::Message() << "vbs = " << VBS);
    const MosfetBsim3Body BODY = MosfetBsim3::body(VBS, DEVICE);
    const auto BY_STATE = MosfetBsim3::channel(1.2, 1.5, BODY, DEVICE);
    const auto BY_BIAS = MosfetBsim3::channel(1.2, 1.5, VBS, DEVICE);
    EXPECT_GT(BY_BIAS.id, 1e-5);
    EXPECT_DOUBLE_EQ(BY_STATE.id, BY_BIAS.id);
    EXPECT_DOUBLE_EQ(BY_STATE.gm, BY_BIAS.gm);
    EXPECT_DOUBLE_EQ(BY_STATE.gds, BY_BIAS.gds);
    EXPECT_DOUBLE_EQ(BY_STATE.gmbs, BY_BIAS.gmbs);
    EXPECT_DOUBLE_EQ(BY_STATE.von, BY_BIAS.von);
    EXPECT_DOUBLE_EQ(BY_STATE.vdsat, BY_BIAS.vdsat);
    EXPECT_DOUBLE_EQ(BY_STATE.isub, BY_BIAS.isub);
    EXPECT_DOUBLE_EQ(BY_STATE.gsubBulk, BY_BIAS.gsubBulk);

    // With no drain voltage the threshold is the state's; the drain lowers it in proportion.
    EXPECT_DOUBLE_EQ(MosfetBsim3::channel(1.2, 0.0, BODY, DEVICE).von, BODY.vth);
    EXPECT_NEAR(BY_STATE.von, BODY.vth - BODY.dibl * 1.5, 1e-15);
    EXPECT_GT(BODY.dibl, 0.0);
  }

  const MosfetBsim3Body AT_ZERO = MosfetBsim3::body(0.0, DEVICE);
  EXPECT_NEAR(AT_ZERO.vbseff, 0.0, 1e-15);
  EXPECT_DOUBLE_EQ(DEVICE.atZeroBody.vth, AT_ZERO.vth);
  EXPECT_DOUBLE_EQ(DEVICE.atZeroBody.abulk0, AT_ZERO.abulk0);

  // A reverse body bias raises the threshold. Far below the card's bound,
  // -30 V here, the effective bias is within 0.001 * 30 / (bound - vbs) of
  // the bound and the threshold all but stops moving.
  EXPECT_GT(MosfetBsim3::body(-1.5, DEVICE).vth, AT_ZERO.vth + 0.1);
  EXPECT_DOUBLE_EQ(DEVICE.vbsc, -30.0);
  EXPECT_NEAR(MosfetBsim3::body(-60.0, DEVICE).vbseff, -30.0 + 1.0e-3, 1e-6);
  EXPECT_NEAR(MosfetBsim3::body(-60.0, DEVICE).vth, MosfetBsim3::body(-90.0, DEVICE).vth, 1e-4);
}

/**
 * @test The six derivatives are the slopes of the two currents.
 *
 * Under reverse body bias. Under forward body bias the model takes the body
 * bias itself as the effective one and keeps the derivative of the join it
 * uses below, so its body derivatives are a few parts in ten thousand under
 * the slopes there; the rows from ngspice at vbs = 0.3 V hold those.
 */
TEST(MosfetBsim3Test, DerivativesAreTheSlopesOfTheCurrents) {
  struct Bias {
    double vgs;
    double vds;
    double vbs;
  };
  struct Case {
    const char* name;
    MosfetBsim3Device device;
    std::array<Bias, 5> biases;
  };
  MosfetBsim3Instance hot = SHORT;
  hot.temp = 273.15 + 125.0;
  // Weak inversion, the linear region, saturation, and a drain voltage at
  // which the short-channel cards carry a substrate current.
  const std::array<Bias, 5> LOW = {Bias{0.3, 1.0, -0.05}, Bias{1.5, 0.1, -0.5},
                                   Bias{1.2, 1.5, -1.0}, Bias{1.8, 1.8, -0.05},
                                   Bias{1.8, 3.0, -0.2}};
  const std::array<Bias, 5> MIDDLE = {Bias{0.5, 1.0, -0.05}, Bias{3.0, 0.5, -1.0},
                                      Bias{3.0, 5.0, -2.0}, Bias{2.0, 3.0, -0.05},
                                      Bias{5.0, 0.05, -0.2}};
  const std::array<Bias, 5> HIGH = {Bias{1.5, 1.0, -0.05}, Bias{3.0, 0.5, -1.0},
                                    Bias{3.0, 5.0, -2.0}, Bias{2.5, 3.0, -0.05},
                                    Bias{5.0, 0.05, -0.2}};
  int withSubstrate = 0;
  for (const Case& c : {Case{"defaults", prepared({}, SQUARE), HIGH},
                        Case{"profile", prepared(profileCard(), HALF_MICRON), MIDDLE},
                        Case{"short channel", prepared(shortChannelCard(), SHORT), LOW},
                        Case{"P-channel", prepared(pChannelCard(), SHORT), LOW},
                        Case{"hot", prepared(shortChannelCard(), hot), LOW}}) {
    for (const Bias& bias : c.biases) {
      SCOPED_TRACE(testing::Message() << c.name << ", vgs = " << bias.vgs << ", vds = " << bias.vds
                                      << ", vbs = " << bias.vbs);
      const auto AT = MosfetBsim3::channel(bias.vgs, bias.vds, bias.vbs, c.device);
      ASSERT_GT(AT.id, 1e-13);
      // Against the largest of a current's three derivatives: one of them
      // may pass through zero.
      const double SCALE = std::max({std::abs(AT.gm), std::abs(AT.gds), std::abs(AT.gmbs)});
      const auto SLOPE = [&](int which, bool substrate) {
        return slope(c.device, bias.vgs, bias.vds, bias.vbs, which, substrate);
      };
      EXPECT_NEAR(AT.gm, SLOPE(0, false), 1e-8 * SCALE) << "gm";
      EXPECT_NEAR(AT.gds, SLOPE(1, false), 1e-8 * SCALE) << "gds";
      EXPECT_NEAR(AT.gmbs, SLOPE(2, false), 1e-8 * SCALE) << "gmbs";
      if (AT.isub > 1e-15) {
        ++withSubstrate;
        const double SUB_SCALE =
            std::max({std::abs(AT.gsubGate), std::abs(AT.gsubDrain), std::abs(AT.gsubBulk)});
        EXPECT_NEAR(AT.gsubGate, SLOPE(0, true), 1e-8 * SUB_SCALE) << "gsubGate";
        EXPECT_NEAR(AT.gsubDrain, SLOPE(1, true), 1e-8 * SUB_SCALE) << "gsubDrain";
        EXPECT_NEAR(AT.gsubBulk, SLOPE(2, true), 1e-8 * SUB_SCALE) << "gsubBulk";
      }
    }
  }
  EXPECT_GE(withSubstrate, 6);
}

/** @test Deep below threshold the current rises by e per n thermal voltages of gate voltage. */
TEST(MosfetBsim3Test, SubthresholdCurrentIsExponentialInTheGateVoltage) {
  // The defaults at no body bias: n = 1 + (NFACTOR eps_si / xdep0 + CDSC theta0) / cox
  //   = 1 + (1.03594e-10 / 8.0030321e-8 + 2.4e-4 * 2.6e-10) / 2.3020887e-3 = 1.5622869,
  // n vtm = 40.407281 mV, 93.0 mV a decade. The threshold is 1.594 V.
  const MosfetBsim3Device DEVICE = prepared({}, SQUARE);
  constexpr double N_VTM = 0.04040728100651755;
  const double LOW = MosfetBsim3::channel(0.6, 1.0, 0.0, DEVICE).id;
  const double HIGH = MosfetBsim3::channel(0.7, 1.0, 0.0, DEVICE).id;
  ASSERT_GT(LOW, 0.0);
  EXPECT_NEAR(std::log(HIGH / LOW), 0.1 / N_VTM, 1e-4 * 0.1 / N_VTM);
}

/** @test There is a substrate current only with impact ionization coefficients, and it grows with
 *        the drain voltage past saturation. */
TEST(MosfetBsim3Test, SubstrateCurrentNeedsImpactIonizationCoefficients) {
  const MosfetBsim3Device WITH = prepared(shortChannelCard(), SHORT);
  const auto AT = MosfetBsim3::channel(1.8, 3.0, 0.0, WITH);
  EXPECT_GT(AT.isub, 1e-8);
  EXPECT_GT(AT.gsubDrain, 0.0);
  EXPECT_GT(AT.isub, 100.0 * MosfetBsim3::channel(1.8, 1.8, 0.0, WITH).isub);

  MosfetBsim3Model noCoefficient = shortChannelCard();
  noCoefficient.alpha0 = {0.0};
  noCoefficient.alpha1 = {0.0};
  MosfetBsim3Model noExponent = shortChannelCard();
  noExponent.beta0 = {0.0};
  for (const MosfetBsim3Model& without : {noCoefficient, noExponent}) {
    const auto NONE = MosfetBsim3::channel(1.8, 3.0, 0.0, prepared(without, SHORT));
    EXPECT_DOUBLE_EQ(NONE.isub, 0.0);
    EXPECT_DOUBLE_EQ(NONE.gsubGate, 0.0);
    EXPECT_DOUBLE_EQ(NONE.gsubDrain, 0.0);
    EXPECT_DOUBLE_EQ(NONE.gsubBulk, 0.0);
    // The channel itself is the same without it.
    EXPECT_GT(NONE.id, 1e-4);
  }
}

/** @test A depleted polysilicon gate lowers the current above its onset and not below. */
TEST(MosfetBsim3Test, GateDepletionActsAboveItsOnsetOnly) {
  MosfetBsim3Model metal = shortChannelCard();
  metal.ngate = {0.0};
  const MosfetBsim3Device WITH = prepared(shortChannelCard(), SHORT);
  const MosfetBsim3Device WITHOUT = prepared(metal, SHORT);
  ASSERT_TRUE(WITH.polyDepletion);
  ASSERT_FALSE(WITHOUT.polyDepletion);

  // The onset, VFB + phi, is under the threshold: the device is in weak inversion there.
  const double BELOW = WITH.polyOnset - 0.05;
  const double WEAK = MosfetBsim3::channel(BELOW, 1.0, 0.0, WITH).id;
  EXPECT_GT(WEAK, 0.0);
  EXPECT_DOUBLE_EQ(WEAK, MosfetBsim3::channel(BELOW, 1.0, 0.0, WITHOUT).id);
  const auto DEPLETED = MosfetBsim3::channel(1.8, 1.0, 0.0, WITH);
  const auto FULL = MosfetBsim3::channel(1.8, 1.0, 0.0, WITHOUT);
  EXPECT_LT(DEPLETED.id, 0.99 * FULL.id);
  EXPECT_LT(DEPLETED.gm, FULL.gm);
}

/* ----------------------------- Device ----------------------------- */

/** @test A channel with its drain below its source is the same channel with the ends exchanged. */
TEST(MosfetBsim3Test, EvaluateExchangesTheEndsOfAReversedChannel) {
  const MosfetBsim3Device DEVICE = prepared(shortChannelCard(), SHORT);

  // Drain 0.2 V, gate 2.0 V, source 3.2 V, bulk 0 V: the drain terminal is the lower end,
  // 3 V under the other, so there is a substrate current as well.
  const auto AT = MosfetBsim3::evaluate(0.2, 2.0, 3.2, 0.0, DEVICE);
  EXPECT_TRUE(AT.reversed);
  const auto SWAPPED = MosfetBsim3::channel(2.0 - 0.2, 3.2 - 0.2, 0.0 - 0.2, DEVICE);
  EXPECT_DOUBLE_EQ(AT.channel.id, SWAPPED.id);
  EXPECT_DOUBLE_EQ(AT.channel.gm, SWAPPED.gm);
  EXPECT_DOUBLE_EQ(AT.channel.gds, SWAPPED.gds);
  EXPECT_DOUBLE_EQ(AT.channel.gmbs, SWAPPED.gmbs);
  EXPECT_DOUBLE_EQ(AT.channel.isub, SWAPPED.isub);
  EXPECT_GT(AT.channel.id, 1e-5);
  EXPECT_GT(AT.channel.isub, 1e-9);
  // The channel's current leaves the drain terminal; the substrate current
  // is drawn at the other end, the acting drain.
  EXPECT_DOUBLE_EQ(AT.drainCurrent(), -AT.channel.id - AT.ibd);
  EXPECT_DOUBLE_EQ(AT.bulkCurrent(), AT.ibs + AT.ibd - AT.channel.isub);

  // The same device with the two channel terminals exchanged carries the
  // opposite channel current, and the substrate current at its drain.
  const auto FORWARD = MosfetBsim3::evaluate(3.2, 2.0, 0.2, 0.0, DEVICE);
  EXPECT_FALSE(FORWARD.reversed);
  EXPECT_DOUBLE_EQ(FORWARD.channel.id, AT.channel.id);
  EXPECT_DOUBLE_EQ(FORWARD.channel.isub, AT.channel.isub);
  EXPECT_DOUBLE_EQ(FORWARD.drainCurrent(), FORWARD.channel.id + FORWARD.channel.isub - FORWARD.ibd);
  EXPECT_DOUBLE_EQ(FORWARD.bulkCurrent(), FORWARD.ibs + FORWARD.ibd - FORWARD.channel.isub);
}

/** @test A P-channel device is the N-channel one with every voltage and current reversed. */
TEST(MosfetBsim3Test, PChannelIsTheNChannelWithVoltagesReversed) {
  MosfetBsim3Model nCard = pChannelCard();
  nCard.pChannel = false;
  nCard.vth0.value = 0.41;
  const MosfetBsim3Device N_DEVICE = prepared(nCard, SHORT);
  const MosfetBsim3Device P_DEVICE = prepared(pChannelCard(), SHORT);
  EXPECT_DOUBLE_EQ(P_DEVICE.sign, -1.0);

  const auto N_AT = MosfetBsim3::evaluate(3.0, 1.8, 0.2, -0.5, N_DEVICE);
  const auto P_AT = MosfetBsim3::evaluate(-3.0, -1.8, -0.2, 0.5, P_DEVICE);
  EXPECT_GT(N_AT.channel.id, 1e-6);
  EXPECT_GT(N_AT.channel.isub, 1e-10);
  EXPECT_DOUBLE_EQ(P_AT.channel.id, N_AT.channel.id);
  EXPECT_DOUBLE_EQ(P_AT.channel.gm, N_AT.channel.gm);
  EXPECT_DOUBLE_EQ(P_AT.channel.gds, N_AT.channel.gds);
  EXPECT_DOUBLE_EQ(P_AT.channel.gmbs, N_AT.channel.gmbs);
  EXPECT_DOUBLE_EQ(P_AT.channel.isub, N_AT.channel.isub);
  EXPECT_DOUBLE_EQ(P_AT.ibd, N_AT.ibd);
  EXPECT_DOUBLE_EQ(P_AT.drainCurrent(), -N_AT.drainCurrent());
  EXPECT_DOUBLE_EQ(P_AT.bulkCurrent(), -N_AT.bulkCurrent());
}

/** @test M devices in parallel carry M times every current and conductance of one. */
TEST(MosfetBsim3Test, ParallelDevicesCarryMTimesEverything) {
  MosfetBsim3Instance three = SHORT;
  three.m = 3.0;
  const auto ONE = MosfetBsim3::evaluate(3.2, 1.8, 0.2, 0.5, prepared(shortChannelCard(), SHORT));
  const auto THREE = MosfetBsim3::evaluate(3.2, 1.8, 0.2, 0.5, prepared(shortChannelCard(), three));
  EXPECT_GT(ONE.channel.isub, 1e-10);
  EXPECT_GT(ONE.ibs, 1e-12);
  expectNearRelative(THREE.channel.id, 3.0 * ONE.channel.id, VALUE_TOL, "id");
  expectNearRelative(THREE.channel.gm, 3.0 * ONE.channel.gm, VALUE_TOL, "gm");
  expectNearRelative(THREE.channel.gds, 3.0 * ONE.channel.gds, VALUE_TOL, "gds");
  expectNearRelative(THREE.channel.gmbs, 3.0 * ONE.channel.gmbs, VALUE_TOL, "gmbs");
  expectNearRelative(THREE.channel.isub, 3.0 * ONE.channel.isub, VALUE_TOL, "isub");
  expectNearRelative(THREE.channel.gsubGate, 3.0 * ONE.channel.gsubGate, VALUE_TOL, "gsubGate");
  expectNearRelative(THREE.channel.gsubDrain, 3.0 * ONE.channel.gsubDrain, VALUE_TOL, "gsubDrain");
  expectNearRelative(THREE.channel.gsubBulk, 3.0 * ONE.channel.gsubBulk, VALUE_TOL, "gsubBulk");
  expectNearRelative(THREE.ibs, 3.0 * ONE.ibs, VALUE_TOL, "ibs");
  expectNearRelative(THREE.gbs, 3.0 * ONE.gbs, VALUE_TOL, "gbs");
  expectNearRelative(THREE.ibd, 3.0 * ONE.ibd, VALUE_TOL, "ibd");
  expectNearRelative(THREE.gbd, 3.0 * ONE.gbd, VALUE_TOL, "gbd");
  // The voltages are one device's.
  EXPECT_DOUBLE_EQ(THREE.channel.von, ONE.channel.von);
  EXPECT_DOUBLE_EQ(THREE.channel.vdsat, ONE.channel.vdsat);
}

/** @test Each bulk junction is a diode with gmin across it, a straight line above IJTH. */
TEST(MosfetBsim3Test, BulkJunctionsAreDiodesWithGminAcross) {
  // Is = 1e-14 A, gmin = 1e-12 S, vtm = 25.8642 mV: i = Is (exp(v / vtm) - 1) + gmin v,
  // g = Is exp(v / vtm) / vtm + gmin.
  const MosfetBsim3Device DEVICE = prepared({}, SQUARE);

  // Drain 5 V above the bulk and source; the source junction has no voltage.
  const auto REVERSE = MosfetBsim3::evaluate(5.0, 0.0, 0.0, 0.0, DEVICE);
  expectNearRelative(REVERSE.ibd, -5.01e-12, VALUE_TOL, "ibd");
  expectNearRelative(REVERSE.gbd, 1.0e-12, VALUE_TOL, "gbd");
  EXPECT_DOUBLE_EQ(REVERSE.ibs, 0.0);
  expectNearRelative(REVERSE.gbs, 1.3866350078145366e-12, VALUE_TOL, "gbs");
  // No channel to speak of: the drain terminal carries what the junction takes from it.
  EXPECT_NEAR(REVERSE.drainCurrent(), 5.01e-12, 1e-15);

  // Bulk 0.3 V above the source.
  const auto FORWARD = MosfetBsim3::evaluate(5.0, 0.0, 0.0, 0.3, DEVICE);
  expectNearRelative(FORWARD.ibs, 1.090232311341701e-09, 1e-10, "ibs");
  expectNearRelative(FORWARD.gbs, 4.214198540629926e-08, 1e-10, "gbs");

  // A gmin of the caller's.
  const auto OTHER = MosfetBsim3::evaluate(5.0, 0.0, 0.0, 0.0, DEVICE, 1e-9);
  expectNearRelative(OTHER.ibd, -5.00001e-09, VALUE_TOL, "ibd at gmin 1e-9");

  // IJTH = 1 uA: the junction carries it at vtm ln(IJTH / Is + 1) = 0.47643592 V and is the
  // tangent from there, i = IJTH + (IJTH + Is) (v - 0.47643592) / vtm + gmin v. At 0.6 V:
  MosfetBsim3Model card;
  card.ijth = 1.0e-6;
  const MosfetBsim3Device LIMITED = prepared(card, SQUARE);
  expectNearRelative(LIMITED.vjsm, 0.4764359248810834, VALUE_TOL, "vjsm");
  const auto ON_THE_LINE = MosfetBsim3::evaluate(0.0, 0.0, 0.0, 0.6, LIMITED);
  expectNearRelative(ON_THE_LINE.ibs, 5.7774203626940265e-06, 1e-10, "ibs on the line");
  expectNearRelative(ON_THE_LINE.gbs, 3.8663502168088666e-05, 1e-10, "gbs on the line");
  expectNearRelative(ON_THE_LINE.ibd, ON_THE_LINE.ibs, VALUE_TOL, "ibd on the line");
  // The line meets the exponential at the knee in value and in slope.
  const auto UNDER = MosfetBsim3::evaluate(0.0, 0.0, 0.0, LIMITED.vjsm - 1e-9, LIMITED, 0.0);
  const auto OVER = MosfetBsim3::evaluate(0.0, 0.0, 0.0, LIMITED.vjsm + 1e-9, LIMITED, 0.0);
  expectNearRelative(UNDER.ibs, 1.0e-6, 1e-7, "ibs under the knee");
  expectNearRelative(OVER.ibs, 1.0e-6, 1e-7, "ibs over the knee");
  expectNearRelative(OVER.gbs, UNDER.gbs, 1e-7, "gbs across the knee");

  // IJTH = 0: the exponential all the way.
  card.ijth = 0.0;
  const auto UNLIMITED = MosfetBsim3::evaluate(0.0, 0.0, 0.0, 0.6, prepared(card, SQUARE));
  expectNearRelative(UNLIMITED.ibs, 0.0001187974247952889, 1e-10, "ibs without IJTH");
  expectNearRelative(UNLIMITED.gbs, 0.00459312430459587, 1e-10, "gbs without IJTH");

  // An area given and no saturation current density: gmin alone.
  card.js = 0.0;
  const auto OPEN = MosfetBsim3::evaluate(
      0.0, 0.0, 0.0, 0.6, prepared(card, {.w = 5.0e-6, .l = 5.0e-6, .ad = 1e-12, .as = 1e-12}));
  EXPECT_DOUBLE_EQ(OPEN.ibs, 0.6e-12);
  EXPECT_DOUBLE_EQ(OPEN.gbs, 1.0e-12);
  EXPECT_DOUBLE_EQ(OPEN.ibd, 0.6e-12);
}

/* ----------------------------- Stamping ----------------------------- */

/** @test The stamp is the device's linearization: exact where evaluated, first order around it. */
TEST(MosfetBsim3Test, StampIsTheLinearizationAtTheOperatingPoint) {
  struct Case {
    const char* name;
    MosfetBsim3Device device;
    double vd;
    double vg;
    double vs;
    double vb;
    bool impact;
  };
  struct Step {
    double drain;
    double gate;
    double source;
    double bulk;
  };
  constexpr double DV = 0.05;

  // Every terminal off ground, so every stamped entry takes part. The bulk is
  // forward of the source in one case, so both junctions carry current, and
  // the channel has 3 V across it in others, so the substrate current and
  // its three derivatives take part.
  const MosfetBsim3Device N_DEVICE = prepared(shortChannelCard(), SHORT);
  const MosfetBsim3Device P_DEVICE = prepared(pChannelCard(), SHORT);
  for (const Case& c : {Case{"saturation", N_DEVICE, 3.3, 1.9, 0.3, 0.1, true},
                        Case{"linear, forward bulk", N_DEVICE, 0.5, 2.1, 0.3, 0.7, false},
                        Case{"reversed", N_DEVICE, 0.3, 1.9, 3.3, 0.1, true},
                        Case{"weak inversion", N_DEVICE, 1.5, 0.6, 0.3, 0.2, false},
                        Case{"defaults", prepared({}, SQUARE), 4.0, 3.3, 0.8, 0.3, false},
                        Case{"P-channel", P_DEVICE, 0.2, 1.6, 3.4, 3.5, true},
                        Case{"P-channel reversed", P_DEVICE, 3.4, 1.6, 0.2, 3.5, true}}) {
    SCOPED_TRACE(c.name);
    const auto AT = MosfetBsim3::evaluate(c.vd, c.vg, c.vs, c.vb, c.device);
    ASSERT_GT(AT.channel.id, 1e-9);
    if (c.impact) {
      ASSERT_GT(AT.channel.isub, 1e-10);
    }
    const auto STAMP = [&](MnaSystem& mna) {
      MosfetBsim3::stamp(mna, terminalNet(0), terminalNet(1), terminalNet(2), terminalNet(3), c.vd,
                         c.vg, c.vs, c.vb, AT);
    };

    // The channel runs from its acting drain to its acting source, the
    // substrate current from the acting drain to the bulk, and the
    // controlling voltages of both are taken from the acting source.
    const double S = AT.sign;
    const double DIRECTION = AT.reversed ? -1.0 : 1.0;
    for (const Step& step :
         {Step{0.0, 0.0, 0.0, 0.0}, Step{DV, 0.0, 0.0, 0.0}, Step{0.0, DV, 0.0, 0.0},
          Step{0.0, 0.0, DV, 0.0}, Step{0.0, 0.0, 0.0, DV}}) {
      const auto PINNED = pinTerminals(
          {c.vd + step.drain, c.vg + step.gate, c.vs + step.source, c.vb + step.bulk}, STAMP);
      ASSERT_TRUE(PINNED.solved);

      const double LOW = AT.reversed ? step.drain : step.source;
      const double HIGH = AT.reversed ? step.source : step.drain;
      const double CHANNEL = S * AT.channel.id + AT.channel.gm * (step.gate - LOW) +
                             AT.channel.gds * (HIGH - LOW) + AT.channel.gmbs * (step.bulk - LOW);
      const double SUBSTRATE = S * AT.channel.isub + AT.channel.gsubGate * (step.gate - LOW) +
                               AT.channel.gsubDrain * (HIGH - LOW) +
                               AT.channel.gsubBulk * (step.bulk - LOW);
      const double BULK_SOURCE = S * AT.ibs + AT.gbs * (step.bulk - step.source);
      const double BULK_DRAIN = S * AT.ibd + AT.gbd * (step.bulk - step.drain);
      const double INTO_DRAIN = DIRECTION * CHANNEL - BULK_DRAIN + (AT.reversed ? 0.0 : SUBSTRATE);
      const double INTO_SOURCE =
          -DIRECTION * CHANNEL - BULK_SOURCE + (AT.reversed ? SUBSTRATE : 0.0);
      expectCurrent(PINNED.into[0], INTO_DRAIN, "drain");
      expectCurrent(PINNED.into[1], 0.0, "gate");
      expectCurrent(PINNED.into[2], INTO_SOURCE, "source");
      expectCurrent(PINNED.into[3], BULK_SOURCE + BULK_DRAIN - SUBSTRATE, "bulk");
    }

    // At the point itself the drain and the bulk carry the model's currents.
    const auto AT_POINT = pinTerminals({c.vd, c.vg, c.vs, c.vb}, STAMP);
    ASSERT_TRUE(AT_POINT.solved);
    expectCurrent(AT_POINT.into[0], AT.drainCurrent(), "drain current");
    expectCurrent(AT_POINT.into[3], AT.bulkCurrent(), "bulk current");
  }
}

/* ----------------------------- Stored charge ----------------------------- */

/** @test A card with nothing given stores ngspice's charges, from accumulation to saturation,
 *  with the channel either way round, a junction forward, the bulk at the voltage of a
 *  reversed channel's acting source, and no drain voltage just under the charge's turn-on. */
TEST(MosfetBsim3Test, DefaultCardStoresNgspicesCharge) {
  // .model NMOS (LEVEL=8 VERSION=3.3.0), W=5u L=5u AD=AS=10p PD=PS=14u, 27 C.
  const std::array<ChargeRow, 12> ROWS = {{
      ChargeRow{-2, 0, 0, -6.969642660133e-14, 6.409287367494e-14, 2.801776463192e-15,
                5.609816893656e-14, -4.650774785706e-29, -8.329650116746e-18, 0.0,
                6.782254214107e-29, -6.748519910881e-29, -5.609816893656e-14, -5.523314700050e-29,
                8.329650116847e-18, 1.200000000000e-14, 1.200000000000e-14},
      ChargeRow{-1, 1, -1, 3.308694261242e-14, -6.629182824703e-14, 2.148647256649e-14,
                3.883584612512e-14, -1.019202370877e-33, -7.952364845475e-18, 0.0,
                1.400435822456e-33, -1.059002278249e-31, -3.883584612512e-14, -7.596106370805e-34,
                7.952364845475e-18, 7.758086672115e-15, 9.104289292217e-15},
      ChargeRow{0.3, 2, 0, 4.652189380541e-14, -6.716783343295e-14, 2.106620609701e-14,
                3.586190482507e-14, -1.210582674917e-34, -5.324899642492e-18, 0.0,
                2.078451881370e-34, -3.434803868938e-31, -3.586190482507e-14, -1.437702186631e-34,
                5.324899642492e-18, 7.758086672115e-15, 1.200000000000e-14},
      ChargeRow{1.5, 0.2, 0, 9.047768148663e-14, -8.886459062676e-14, 4.897520327015e-16,
                2.847664918181e-14, -7.577513917643e-20, -6.118565095343e-17, -2.510775938931e-17,
                1.285287001880e-19, 4.440258722208e-17, -2.841432904187e-14, -8.999144435283e-20,
                -4.916778342614e-17, 1.115561139170e-14, 1.200000000000e-14},
      ChargeRow{3, 0.5, -2, 1.855828913052e-13, -2.031694228025e-13, 1.257668464270e-14,
                4.326136705126e-14, -3.503643187894e-16, -2.844548835852e-14, -1.500697413165e-14,
                4.197473235978e-16, 1.811759429258e-14, -6.221375806347e-15, -1.881012226213e-16,
                -1.676750735753e-14, 7.302341578314e-15, 7.758086672115e-15},
      ChargeRow{3, 5, -2, 1.792265243477e-13, -2.306700952773e-13, 4.641651138885e-14,
                4.293655339249e-14, -7.600949048283e-20, -2.839867393873e-14, -1.461660404837e-14,
                9.330695459622e-20, 1.805333781056e-14, -6.395759563759e-15, -4.080742944270e-20,
                -1.673384700889e-14, 5.292111378165e-15, 7.758086672115e-15},
      ChargeRow{2, 1, 0.3, 1.060404825329e-13, -9.087385797193e-14, 2.363552352409e-16,
                4.714065481369e-14, -7.225719910949e-18, -3.990934906059e-14, -1.457948608103e-14,
                1.387382110925e-17, 2.066173788657e-14, -1.071748011189e-14, -1.026443373390e-17,
                -1.172199127132e-14, 9.710393473019e-15, 1.344300000000e-14},
      ChargeRow{3, -2, 0, 2.586425227744e-13, -8.293046859619e-14, -1.191398671580e-13,
                5.152798412518e-14, -1.723901564735e-17, -5.059706308861e-14, -1.504807566655e-14,
                5.319933935469e-17, 1.330661637264e-14, -1.393549714973e-14, -4.968955518186e-17,
                1.729359726808e-14, 2.162000000000e-14, 1.200000000000e-14},
      ChargeRow{5, 0.05, 0, 2.865068809593e-13, -9.610264956333e-14, -9.435927554443e-14,
                5.631652896775e-14, -2.767892878739e-14, -2.156827536471e-14, -2.814418798362e-14,
                4.048416463532e-14, 6.778090048510e-15, -2.285828445272e-17, -3.287182056699e-14,
                -1.276466963267e-14, 1.176769755553e-14, 1.200000000000e-14},
      ChargeRow{3, -1, -1, 2.092435237947e-13, -1.259037346535e-13, -5.544436542325e-14,
                4.928066874108e-14, -3.789776587598e-15, -3.914199045211e-14, -1.787635582041e-14,
                6.350969377334e-15, 2.284518200921e-14, -8.092749408870e-15, -4.500783138477e-15,
                -2.111993607818e-14, 1.200000000000e-14, 9.104289292217e-15},
      ChargeRow{1.75, 0, 0, 9.905291699480e-14, -9.287985495598e-14, -3.086531019409e-15,
                3.898547532812e-14, -9.599147159343e-15, -1.018994578411e-14, -1.185655403358e-14,
                1.399947129762e-14, 6.423861258215e-15, -1.527236726096e-14, -1.140005978706e-14,
                -9.657512381163e-15, 1.200000000000e-14, 1.200000000000e-14},
      ChargeRow{2.25, 0, -1, 1.377956395833e-13, -1.512095260409e-13, 6.706943228818e-15,
                3.454250318333e-14, -8.982198728627e-15, -6.979535452668e-15, -1.017117339996e-14,
                1.045108239927e-14, 3.555186428587e-15, -1.420015638342e-14, -6.694424870216e-15,
                -5.356378604196e-15, 9.104289292217e-15, 9.104289292217e-15},
  }};
  expectChargeRows(prepared({}, SQUARE_WITH_DIFFUSIONS), ROWS);
}

/** @test Every parameter of the charge together, on two devices in parallel at 85 C. */
TEST(MosfetBsim3Test, ChargeCardStoresNgspicesCharge) {
  // The charge card, W=1u L=0.18u M=2 AD=0.5p AS=0.8p PD=0.6u PS=3.6u, 85 C.
  const std::array<ChargeRow, 9> ROWS = {{
      ChargeRow{-1.5, 0, 0, -3.451374415180e-15, 1.199849019934e-15, 1.229363162731e-15,
                2.083281789892e-15, -3.939160939630e-26, -6.944038420181e-20, -3.040064034787e-26,
                5.979465043483e-26, -1.175024787201e-26, -2.083281789831e-15, -8.019769147337e-26,
                6.944040770237e-20, 1.366574400000e-15, 3.501696000000e-15},
      ChargeRow{-0.5, 1, -1, -5.922798259035e-16, -5.978489735939e-15, 3.230151332559e-15,
                4.460188732651e-16, 1.337454245315e-24, -1.617806428734e-20, -1.045372772546e-22,
                -6.569993845252e-25, 1.324037708953e-22, -4.460186641905e-16, -2.345547626510e-26,
                1.591325674549e-20, 8.010610561488e-16, 2.628681487834e-15},
      ChargeRow{0.2, 1, 0, 3.311721179974e-16, -1.967838604437e-15, 1.804525165902e-15,
                5.438713993775e-16, 4.197065381623e-19, -5.652236158431e-17, -2.967613272190e-17,
                -2.515127235804e-19, 3.953167080405e-17, -4.845191339337e-16, 8.331890899844e-20,
                -2.254098002379e-17, 9.649221428691e-16, 3.501696000000e-15},
      ChargeRow{0.6, 0.1, 0, 2.223599454571e-15, -1.153961830231e-15, -4.762186843337e-16,
                1.479945110113e-15, -4.610411608607e-17, -1.274881332175e-15, -5.622516681832e-16,
                7.885638677298e-17, 6.437159892534e-16, -3.554417737465e-16, -1.116086574599e-16,
                -1.255064633161e-17, 1.298280998120e-15, 3.501696000000e-15},
      ChargeRow{1.2, 0.05, -0.5, 4.511475883904e-15, -3.607398636586e-15, -1.007820798322e-15,
                1.870987238359e-15, -8.088644338819e-16, -1.040198358758e-15, -9.199970713443e-16,
                1.165492213309e-15, -3.449546873122e-17, -3.099309567041e-17, -1.522119992736e-15,
                1.109189296220e-15, 1.090451832640e-15, 2.942554130602e-15},
      ChargeRow{1.8, 1.8, -1, 4.831975442877e-15, -7.546726304958e-15, 1.901177093293e-15,
                1.661212154878e-15, 7.882537599209e-18, -1.643996531104e-15, -6.293843990051e-16,
                -3.552455975719e-18, 7.679842077927e-16, -4.024433568683e-16, -7.776256477706e-19,
                1.080281155187e-16, 7.211219540839e-16, 2.628681487834e-15},
      ChargeRow{1, 0.5, 0.3, 3.190006351618e-15, -2.313606700788e-16, -6.327414464287e-16,
                1.704703360602e-15, 7.715524509298e-18, -1.696342869306e-15, -6.337597046487e-16,
                -1.597004143358e-20, 7.609922429178e-16, -4.371839513044e-16, -7.683584426431e-18,
                1.743583834709e-16, 1.240395784467e-15, 3.983417960460e-15},
      ChargeRow{1.5, -1, 0, 8.250417053863e-15, 5.246568319103e-17, -5.672404440750e-15,
                1.707277573978e-15, 8.953218958404e-18, -1.779318023081e-15, -6.284791958384e-16,
                8.560245043872e-19, 6.983819717317e-16, -4.503191823010e-16, -1.066526796718e-17,
                3.825540796178e-16, 2.112395961524e-15, 3.501696000000e-15},
      ChargeRow{0.9, -0.3, -0.5, 4.206349745498e-15, -3.235765095421e-15, -1.391755532146e-15,
                1.703238684052e-15, -4.381466519363e-17, -1.599913846616e-15, -6.616469897163e-16,
                7.497815011858e-17, 7.587746667662e-16, -3.799447046195e-16, -1.061416350435e-16,
                8.236451308400e-17, 1.240395784467e-15, 2.942554130602e-15},
  }};
  MosfetBsim3Instance instance = SHORT_WITH_DIFFUSIONS;
  instance.m = 2.0;
  instance.temp = 273.15 + 85.0;
  expectChargeRows(prepared(chargeCard(), instance), ROWS);
}

/** @test A P-channel device, its channel's charge all at the source in saturation. */
TEST(MosfetBsim3Test, PChannelCardStoresNgspicesCharge) {
  // The charge card as PMOS with VTH0 = -0.41 and XPART = 1, the same device, M=1, 27 C. The
  // rows' voltages are those of the device with its type taken out.
  const std::array<ChargeRow, 9> ROWS = {{
      ChargeRow{-1.5, 0, 0, -1.789766619851e-15, 6.640039222258e-16, 6.146815813667e-16,
                1.053072365182e-15, -6.011879525011e-29, -3.510124208831e-20, -5.527826419859e-29,
                2.745161053550e-28, -1.864530043329e-28, -1.053072365181e-15, -1.222069339359e-28,
                3.510124209442e-20, 6.480000000000e-16, 1.672200000000e-15},
      ChargeRow{-0.5, 1, -1, -3.093522218512e-16, -2.895127005844e-15, 1.583613377706e-15,
                2.276189240299e-16, 1.086818512968e-26, -8.121450341844e-21, -9.601597682632e-28,
                1.069826804194e-28, 1.116955040730e-27, -2.276189223317e-16, -1.141084151798e-28,
                8.119287283171e-21, 3.921512728575e-16, 1.280488720269e-15},
      ChargeRow{0.2, 1, 0, 1.491619288936e-16, -9.485296564267e-16, 8.825950811226e-16,
                2.609836442315e-16, 6.129407732013e-20, -5.361224519029e-18, -4.671696110843e-21,
                6.389320400682e-22, 5.716529363478e-21, -2.527300081304e-16, 8.840552350174e-21,
                -5.724947902251e-18, 4.690485653562e-16, 1.672200000000e-15},
      ChargeRow{0.6, 0.1, 0, 1.066868993690e-15, -5.636420409214e-16, -1.933987945766e-16,
                6.932011252370e-16, -9.930137817609e-18, -5.916504330517e-16, -3.738619687845e-17,
                6.340190923486e-17, -1.434219548706e-17, -1.859525335249e-16, -2.821879360112e-17,
                -2.448448471133e-17, 6.186897272640e-16, 1.672200000000e-15},
      ChargeRow{1.2, 0.05, -0.5, 2.203884802307e-15, -1.759820085896e-15, -4.291750146058e-16,
                9.402750041354e-16, -3.902668855760e-16, -5.436180474051e-16, -4.354644993453e-16,
                1.694456065780e-15, -1.161479868741e-15, -1.836970300790e-17, -7.347985033812e-16,
                5.311214534324e-16, 5.265791622295e-16, 1.424853291157e-15},
      ChargeRow{1.8, 1.8, -1, 2.371274195794e-15, -3.676435918114e-15, 1.262158414684e-15,
                8.357605732245e-16, 3.973424497250e-18, -8.310565603465e-16, -2.439427567803e-19,
                2.348433163548e-19, 7.949478889859e-20, -2.024463920180e-16, -3.869699983833e-19,
                5.549460322991e-17, 3.540100502329e-16, 1.280488720269e-15},
      ChargeRow{1, 0.5, 0.3, 1.550367966091e-15, -1.268803832417e-16, -1.306991995999e-16,
                8.581000521439e-16, 4.231457647237e-18, -8.570143973460e-16, -4.537648225810e-18,
                7.321773910615e-18, -1.552111457365e-18, -2.203156032529e-16, -3.136900921133e-18,
                8.740704359894e-17, 5.934613021949e-16, 1.879138226256e-15},
      ChargeRow{1.5, -1, 0, 4.089582725189e-15, -2.667742583467e-17, -3.447384995851e-15,
                8.575184552942e-16, 4.647865841448e-18, -8.957805250837e-16, -4.121858438498e-18,
                1.157593774143e-17, -6.935754961658e-18, -2.262793071816e-16, -4.936949770427e-18,
                1.909803621487e-16, 9.653277941571e-16, 1.672200000000e-15},
      ChargeRow{0.9, -0.3, -0.5, 2.057628434378e-15, -1.572122437285e-15, -8.768421490766e-16,
                8.552920127403e-16, -1.541781022948e-17, -8.133034459939e-16, -3.806230120983e-17,
                9.153543943349e-17, -4.312706579457e-17, -1.953432838376e-16, -4.047788192964e-17,
                3.462077069867e-17, 5.934613021949e-16, 1.424853291157e-15},
  }};
  MosfetBsim3Model card = chargeCard();
  card.pChannel = true;
  card.vth0.value = -0.41;
  card.xpart = 1.0;
  expectChargeRows(prepared(card, SHORT_WITH_DIFFUSIONS), ROWS);
}

/** @test A flat-band voltage above zero, and a depth of the charge that reaches both bounds of
 *  its exponential. */
TEST(MosfetBsim3Test, PositiveFlatBandCardStoresNgspicesCharge) {
  // .model NMOS (LEVEL=8 VERSION=3.3.0 acde=60 vth0=2.5), W=5u L=5u, 27 C.
  const std::array<ChargeRow, 6> ROWS = {{
      ChargeRow{-1, 0, 0, -6.444225583109e-14, 6.164047936789e-14, 1.400888231596e-15,
                5.755221666795e-14, -4.650774785706e-29, -8.545552152142e-18, 0.0,
                6.782254214107e-29, -6.748519910881e-29, -5.755221666795e-14, -5.523314700050e-29,
                8.545552152243e-18, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{0, 0, 0, -4.032474985455e-15, 4.032474985455e-15, -1.910053515991e-30,
                5.805427970302e-14, -4.650774785706e-29, -8.620100207777e-18, 0.0,
                6.782254214107e-29, -6.748519910881e-29, -5.805427970302e-14, -5.523314700050e-29,
                8.620100207878e-18, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{1, 1, 0, 4.252027881351e-14, -4.111939058191e-14, 1.627173347781e-30,
                3.773754768784e-14, -9.174161536190e-34, -5.603401580916e-18, 0.0,
                1.581652677751e-33, -3.432562447819e-31, -3.773754768784e-14, -1.089534187382e-33,
                5.603401580916e-18, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{3, 2, -1, 1.330785677712e-13, -1.274646673122e-13, -1.405027644476e-15,
                2.343281198899e-14, -5.670814983142e-22, -2.366413639114e-16, -1.142595440202e-16,
                7.888763763132e-22, 1.585976401987e-16, -2.314719072360e-14, -4.226454046163e-22,
                -1.598151060691e-16, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{5, 1, 0, 2.167715774964e-13, -1.163972146243e-13, -4.132787170476e-14,
                4.975132057574e-14, -4.885324609370e-15, -3.832854071233e-14, -1.863973894067e-14,
                8.145018508908e-15, 2.112859366937e-14, -7.536231793472e-15, -5.801868822493e-15,
                -1.967110927893e-14, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{-2.5, 0, 0, -1.549732455259e-13, 1.479688043680e-13, 3.502220578990e-15,
                5.755221666667e-14, -4.650774785706e-29, -8.545552151952e-18, 0.0,
                6.782254214107e-29, -6.748519910881e-29, -5.755221666667e-14, -5.523314700050e-29,
                8.545552152053e-18, 0.000000000000e+00, 0.000000000000e+00},
  }};
  MosfetBsim3Model card;
  card.vth0.value = 2.5;
  card.acde = {60.0};
  const MosfetBsim3Device DEVICE = prepared(card, SQUARE);
  EXPECT_GT(DEVICE.cv.vfbzb, 0.05);
  expectChargeRows(DEVICE, ROWS);
}

/** @test A bulk charge factor below 0.1 at no gate drive, from a negative A0: the charge takes
 *  it through the continuation the current's has. */
TEST(MosfetBsim3Test, CardWithBulkChargeFactorAtItsFloorStoresNgspicesCharge) {
  // The short-channel card with A0 = -6, W=1u L=0.18u, 27 C.
  const std::array<ChargeRow, 3> ROWS = {{
      ChargeRow{1.5, 0.3, 0, 3.027723009229e-15, -4.369214725270e-16, -1.201254088034e-15,
                1.060044835366e-15, -5.710143910250e-16, -4.699214530567e-16, -5.304254571018e-16,
                6.134453970586e-17, 7.364456258447e-16, 9.196754634709e-19, 4.818170343747e-16,
                -9.790056215122e-16, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{1.2, 1.5, -1, 1.649714936447e-15, -8.150572477781e-16, 5.822030046113e-17,
                6.058064160256e-16, 2.274737366130e-18, -4.398461548918e-16, -2.788683819609e-16,
                -1.465773198705e-18, 3.402006560640e-16, 9.090524470765e-17, 1.583671808476e-18,
                -4.103397668099e-16, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{0.3, 0.5, 0, 5.524032936443e-16, -4.928999749889e-16, 1.187897643400e-16,
                2.598541960515e-16, -3.855142172720e-20, 1.340169074474e-17, -9.398515184875e-19,
                -7.675748522375e-21, 1.248287357114e-18, -2.575078589831e-16, 5.818598752017e-20,
                -1.651991718624e-17, 0.000000000000e+00, 0.000000000000e+00},
  }};
  MosfetBsim3Model card = shortChannelCard();
  card.a0 = {-6.0};
  const MosfetBsim3Device DEVICE = prepared(card, SHORT);
  EXPECT_LT(DEVICE.atZeroBody.abulk0, 0.1);
  expectChargeRows(DEVICE, ROWS);
}

/** @test Strong inversion with a turn-on of the charge that VOFFCV shifts: the gate drive of the
 *  charge is vgs less the threshold and the shift, and follows the threshold's fall with the
 *  drain voltage. */
TEST(MosfetBsim3Test, ShortChannelCardWithShiftedTurnOnStoresNgspicesCharge) {
  // The short-channel card with VOFFCV = -0.07, W=1u L=0.18u, 27 C.
  const std::array<ChargeRow, 3> ROWS = {{
      ChargeRow{2.5, 0.3, 0, 5.378965322052e-15, -7.989868960159e-16, -2.135593770883e-15,
                1.034691526986e-15, -4.598671287638e-16, -5.697353940996e-16, -5.058129809118e-16,
                7.401561078094e-16, -1.194908746992e-16, -1.727093009073e-17, -6.054871177456e-16,
                3.660616439561e-16, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{2.5, 2, -0.5, 4.239563144666e-15, -1.106667922930e-15, -8.374027190489e-16,
                8.848073375470e-16, 4.965078486357e-18, -8.852339412658e-16, -2.789656988699e-16,
                -1.670676765305e-18, 3.514211301736e-16, -1.877778284283e-16, -2.603130804749e-19,
                6.660941137878e-18, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{2, 1, 0, 3.758073663176e-15, -8.841373047401e-16, -1.031556714327e-15,
                9.075118481487e-16, 2.255747017014e-18, -8.987822857803e-16, -2.854312471912e-16,
                4.158694995662e-18, 3.656936965153e-16, -1.982494615532e-16, -4.474325231803e-18,
                -1.814263583927e-17, 0.000000000000e+00, 0.000000000000e+00},
  }};
  MosfetBsim3Model card = shortChannelCard();
  card.voffcv = {-0.07};
  expectChargeRows(prepared(card, SHORT), ROWS);
}

/** @test No first body coefficient: no depletion charge under the gate, from deep accumulation
 *  up, and a threshold at or below the flat band plus the surface potential. */
TEST(MosfetBsim3Test, CardWithoutBodyCoefficientStoresNgspicesCharge) {
  // .model NMOS (LEVEL=8 VERSION=3.3.0 k1=0 k2=-0.01), W=5u L=5u, 27 C.
  const std::array<ChargeRow, 4> ROWS = {{
      ChargeRow{1, 1, -1, 3.775121274783e-14, -4.545171805186e-16, -1.448194709579e-14,
                3.906078023450e-14, -2.029365338472e-15, -3.723180799712e-14, -1.607815377771e-14,
                1.641912229815e-15, 1.423661291511e-14, -8.208546442551e-16, -9.431572079937e-17,
                1.548078063614e-15, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{2, 0.5, 0, 9.921710025279e-14, -9.295715226487e-16, -4.628150854600e-14,
                5.486733678006e-14, -2.424649050491e-14, -3.001637808986e-14, -2.729585079610e-14,
                1.821346293888e-14, 8.388347743267e-15, -1.709863614647e-16, -2.318819180581e-15,
                3.046421314878e-15, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{-1, 0.5, 0, -1.434181353217e-14, 1.083959295323e-14, 2.101332347375e-15,
                3.794904137251e-14, -2.321529903578e-28, -1.264546677957e-17, -4.695615114411e-25,
                2.006755671151e-28, 5.667051685358e-25, -3.794904137134e-14, -2.220201025842e-29,
                1.264546536453e-17, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{-3, 0.5, 0, -1.275309117593e-13, 1.184251382540e-13, 4.903108810586e-15,
                5.698300879182e-14, -1.303314992712e-32, -1.898800692830e-17, 0.0,
                1.122201302220e-32, -3.359239261303e-31, -5.698300879182e-14, -1.246428551294e-33,
                1.898800692830e-17, 0.000000000000e+00, 0.000000000000e+00},
  }};
  MosfetBsim3Model card;
  card.k1.value = 0.0;
  card.k2.value = -0.01;
  expectChargeRows(prepared(card, SQUARE), ROWS);
}

/** @test A negative first body coefficient: the surface potential's rise takes its fixed scale. */
TEST(MosfetBsim3Test, CardWithNegativeBodyCoefficientStoresNgspicesCharge) {
  // .model NMOS (LEVEL=8 VERSION=3.3.0 k1=-0.05 k2=-0.01), W=5u L=5u, 27 C.
  const std::array<ChargeRow, 3> ROWS = {{
      ChargeRow{2, 1, -1, 8.796729820065e-14, 3.183336461201e-15, -4.026426059067e-14,
                5.297835855641e-14, -1.986753438749e-14, -3.272209962400e-14, -2.617911075283e-14,
                1.444733151894e-14, 1.042297062636e-14, -1.337282137827e-16, -5.595114712765e-16,
                2.604805349907e-15, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{-1, 0.5, 0, -1.508099183070e-14, 1.157877125186e-14, 2.101332347334e-15,
                3.632409934580e-14, -7.566253712490e-28, -7.461497857054e-18, -1.490436581714e-24,
                6.369642779470e-28, 1.743377907687e-24, -3.632409934208e-14, -5.072266464720e-29,
                7.461493503911e-18, 0.000000000000e+00, 0.000000000000e+00},
      ChargeRow{0.5, 0.2, 0.3, 2.139825779533e-14, 2.565354389651e-15, -1.091951177249e-14,
                5.159830999121e-14, -2.022396527261e-14, -3.041580865795e-14, -2.514171134644e-14,
                1.516450066796e-14, 9.143831553198e-15, -8.297460621114e-16, -1.557602968003e-15,
                3.059996514135e-15, 0.000000000000e+00, 0.000000000000e+00},
  }};
  MosfetBsim3Model card;
  card.k1.value = -0.05;
  card.k2.value = -0.01;
  expectChargeRows(prepared(card, SQUARE), ROWS);
}

/** @test Each capacitance with the gate voltage and with the voltage of the channel's acting
 *  drain is the slope of its terminal's charge. Those with the bulk voltage and, being minus the
 *  other three's sum, with the acting source's are the slopes while the drain voltage is under
 *  the charge's saturation voltage and the bulk is not above the acting source. */
TEST(MosfetBsim3Test, CapacitancesAreTheSlopesOfTheStoredCharges) {
  // The model's derivatives with the body bias are not the slopes everywhere. Past the
  // saturation voltage its expression for the drain voltage the charge sees leaves a term out
  // of that derivative. With the bulk above the source the effective body bias is the body bias
  // itself while its derivative stays that of the smooth bound it replaced. The tables above
  // hold the capacitances there to ngspice's values.
  struct Bias {
    std::array<double, 4> v; // Drain, gate, source and bulk voltages of an N-channel device.
    bool bodySlopes;         // The derivatives with the body bias are the slopes here.
  };
  struct Case {
    const char* name;
    MosfetBsim3Device device;
    std::array<Bias, 8> biases;
  };
  MosfetBsim3Instance hot = SHORT_WITH_DIFFUSIONS;
  hot.temp = 273.15 + 85.0;
  hot.m = 2.0;
  MosfetBsim3Model pCard = chargeCard();
  pCard.pChannel = true;
  pCard.vth0.value = -0.41;
  pCard.xpart = 1.0;
  MosfetBsim3Model uneven = chargeCard();
  uneven.xpart = 0.0;
  // Accumulation and the linear region either way round; then the linear region with a
  // junction forward, depletion, weak inversion and saturation either way round.
  const std::array<Bias, 8> LOW = {
      Bias{{1.0, -1.2, 0.2, 0.0}, true},  Bias{{0.15, 1.7, 0.05, -0.5}, true},
      Bias{{0.1, 1.8, 0.2, -0.2}, true},  Bias{{0.2, 1.9, 0.1, 0.35}, false},
      Bias{{1.1, 0.3, 0.1, -0.4}, false}, Bias{{0.9, 0.55, 0.0, -0.2}, false},
      Bias{{1.8, 1.4, 0.1, -0.3}, false}, Bias{{0.2, 1.5, 1.3, -0.1}, false}};
  const std::array<Bias, 8> HIGH = {
      Bias{{1.0, -2.0, 0.2, 0.0}, true},  Bias{{0.4, 4.6, 0.1, -0.5}, true},
      Bias{{0.1, 4.8, 0.4, -0.2}, true},  Bias{{0.4, 4.5, 0.1, 0.35}, false},
      Bias{{1.1, 0.6, 0.1, -0.4}, false}, Bias{{0.9, 1.7, 0.0, -0.2}, false},
      Bias{{4.0, 3.2, 0.1, -0.3}, false}, Bias{{0.2, 3.5, 3.3, -0.1}, false}};
  for (const Case& c : {Case{"defaults", prepared({}, SQUARE_WITH_DIFFUSIONS), HIGH},
                        Case{"charge card", prepared(chargeCard(), hot), LOW},
                        Case{"40/60", prepared(uneven, SHORT_WITH_DIFFUSIONS), LOW},
                        Case{"P-channel", prepared(pCard, SHORT_WITH_DIFFUSIONS), LOW}}) {
    const double TOLERANCE = 1e-7 * oxideCapacitance(c.device);
    for (const Bias& bias : c.biases) {
      std::array<double, 4> v = bias.v;
      for (double& each : v) {
        each *= c.device.sign;
      }
      SCOPED_TRACE(testing::Message() << c.name << ", vd = " << v[0] << ", vg = " << v[1]
                                      << ", vs = " << v[2] << ", vb = " << v[3]);
      const auto AT = MosfetBsim3::stored(v[0], v[1], v[2], v[3], c.device);
      // In an N-channel device's frame the voltages are reversed, and so the slopes.
      const auto SLOPE = [&](int which, int of) {
        return c.device.sign * chargeSlope(c.device, v, which, of);
      };
      EXPECT_NEAR(AT.cgg, SLOPE(0, 1), TOLERANCE) << "cgg";
      EXPECT_NEAR(AT.cbg, SLOPE(1, 1), TOLERANCE) << "cbg";
      EXPECT_NEAR(AT.cdg, SLOPE(2, 1), TOLERANCE) << "cdg";
      // The acting drain is the source terminal of a reversed channel.
      const int ACTING_DRAIN = AT.reversed ? 2 : 0;
      const std::array<double, 3> BY_DRAIN =
          AT.reversed ? std::array{AT.cgs, AT.cbs, AT.cds} : std::array{AT.cgd, AT.cbd, AT.cdd};
      const std::array<double, 3> BY_SOURCE =
          AT.reversed ? std::array{AT.cgd, AT.cbd, AT.cdd} : std::array{AT.cgs, AT.cbs, AT.cds};
      const std::array<double, 3> BY_BULK = {
          -(AT.cgg + AT.cgd + AT.cgs), -(AT.cbg + AT.cbd + AT.cbs), -(AT.cdg + AT.cdd + AT.cds)};
      for (int which = 0; which < 3; ++which) {
        const auto Q = static_cast<std::size_t>(which);
        EXPECT_NEAR(BY_DRAIN[Q], SLOPE(which, ACTING_DRAIN), TOLERANCE)
            << "charge " << which << " by the acting drain";
        if (bias.bodySlopes) {
          EXPECT_NEAR(BY_SOURCE[Q], SLOPE(which, 2 - ACTING_DRAIN), TOLERANCE)
              << "charge " << which << " by the acting source";
          EXPECT_NEAR(BY_BULK[Q], SLOPE(which, 3), TOLERANCE) << "charge " << which << " by bulk";
        }
      }
    }
  }
}

/** @test XPART divides the channel's charge between drain and source in saturation, 40/60, 50/50
 *  or 0/100; with no drain voltage each end holds half whatever XPART is. */
TEST(MosfetBsim3Test, XpartDividesTheChannelsChargeInSaturation) {
  const auto DRAIN_SHARE = [](double xpart, double vds) {
    MosfetBsim3Model card;
    card.xpart = xpart;
    const auto AT = MosfetBsim3::stored(vds, 3.0, 0.0, 0.0, prepared(card, SQUARE)).channel;
    // The gate and bulk hold the opposite of the channel's charge.
    const double CHANNEL = -(AT.gate + AT.bulk);
    EXPECT_LT(CHANNEL, -1e-14);
    return AT.drain / CHANNEL;
  };
  // 5 V is 3.6 V past the saturation voltage, joined over 20 mV.
  EXPECT_NEAR(DRAIN_SHARE(0.0, 5.0), 0.4, 1e-4);
  EXPECT_NEAR(DRAIN_SHARE(0.4, 5.0), 0.4, 1e-4);
  EXPECT_NEAR(DRAIN_SHARE(0.5, 5.0), 0.5, 1e-12);
  EXPECT_NEAR(DRAIN_SHARE(0.6, 5.0), 0.0, 1e-4);
  EXPECT_NEAR(DRAIN_SHARE(1.0, 5.0), 0.0, 1e-4);
  EXPECT_NEAR(DRAIN_SHARE(0.0, 0.0), 0.5, 1e-12);
  EXPECT_NEAR(DRAIN_SHARE(0.5, 0.0), 0.5, 1e-12);
  EXPECT_NEAR(DRAIN_SHARE(1.0, 0.0), 0.5, 1e-12);
}

/** @test A negative XPART leaves the channel no charge: every charge and capacitance of it is
 *  zero, at any bias. */
TEST(MosfetBsim3Test, NegativeXpartStoresNothingInTheChannel) {
  MosfetBsim3Model card = chargeCard();
  card.xpart = -0.5;
  const MosfetBsim3Device DEVICE = prepared(card, SHORT_WITH_DIFFUSIONS);
  EXPECT_FALSE(DEVICE.cv.channel);
  for (const double VDS : {-1.0, 0.0, 1.5}) {
    const auto AT = MosfetBsim3::stored(VDS, 1.5, 0.0, -0.5, DEVICE);
    const auto& q = AT.channel;
    for (const double EACH :
         {q.gate, q.bulk, q.drain, q.cgg, q.cgd, q.cgs, q.cbg, q.cbd, q.cbs, q.cdg, q.cdd, q.cds}) {
      EXPECT_EQ(EACH, 0.0);
    }
    // The overlaps and junctions store theirs.
    EXPECT_GT(AT.gate, 1e-16);
    EXPECT_GT(AT.cgg, 1e-16);
    EXPECT_LT(AT.bulk, -1e-16);
  }
}

/** @test With its drain and source exchanged a device of equal ends stores the same charge on
 *  gate and bulk and the drain's and source's exchanged, capacitances likewise. */
TEST(MosfetBsim3Test, StoredExchangesTheEndsOfAReversedChannel) {
  const MosfetBsim3Device DEVICE = prepared(
      shortChannelCard(),
      {.w = 1.0e-6, .l = 0.18e-6, .ad = 0.6e-12, .as = 0.6e-12, .pd = 3.2e-6, .ps = 3.2e-6});
  const auto A = MosfetBsim3::stored(1.2, 2.0, 0.2, -0.3, DEVICE);
  const auto B = MosfetBsim3::stored(0.2, 2.0, 1.2, -0.3, DEVICE);
  EXPECT_FALSE(A.reversed);
  EXPECT_TRUE(B.reversed);
  const double CHARGE = 1e-12 * oxideCapacitance(DEVICE);
  const double A_SOURCE = -(A.gate + A.bulk + A.drain);
  EXPECT_GT(std::abs(A.drain - A_SOURCE), 1e3 * CHARGE);
  EXPECT_NEAR(B.gate, A.gate, CHARGE);
  EXPECT_NEAR(B.bulk, A.bulk, CHARGE);
  EXPECT_NEAR(B.drain, A_SOURCE, CHARGE);
  // The source's capacitances are minus the other three terminals' sums.
  EXPECT_NEAR(B.cgg, A.cgg, CHARGE);
  EXPECT_NEAR(B.cgd, A.cgs, CHARGE);
  EXPECT_NEAR(B.cgs, A.cgd, CHARGE);
  EXPECT_NEAR(B.cbg, A.cbg, CHARGE);
  EXPECT_NEAR(B.cbd, A.cbs, CHARGE);
  EXPECT_NEAR(B.cbs, A.cbd, CHARGE);
  EXPECT_NEAR(B.cdg, -(A.cgg + A.cbg + A.cdg), CHARGE);
  EXPECT_NEAR(B.cdd, -(A.cgs + A.cbs + A.cds), CHARGE);
  EXPECT_NEAR(B.cds, -(A.cgd + A.cbd + A.cdd), CHARGE);
  EXPECT_DOUBLE_EQ(B.capbd, A.capbs);
  EXPECT_DOUBLE_EQ(B.capbs, A.capbd);
  // The channel's part is in the frame of its acting ends, the same for both.
  EXPECT_DOUBLE_EQ(B.channel.gate, A.channel.gate);
  EXPECT_DOUBLE_EQ(B.channel.drain, A.channel.drain);
  EXPECT_DOUBLE_EQ(B.channel.cdd, A.channel.cdd);
}

/** @test A P-channel device stores what the N-channel one does with every voltage reversed, in
 *  the N-channel device's frame. */
TEST(MosfetBsim3Test, PChannelStoresTheNChannelsChargeAtReversedVoltages) {
  MosfetBsim3Model nCard = chargeCard();
  nCard.vth0.value = 0.41;
  MosfetBsim3Model pCard = nCard;
  pCard.pChannel = true;
  pCard.vth0.value = -0.41;
  const auto N_AT =
      MosfetBsim3::stored(1.5, 1.2, 0.2, -0.5, prepared(nCard, SHORT_WITH_DIFFUSIONS));
  const auto P_AT =
      MosfetBsim3::stored(-1.5, -1.2, -0.2, 0.5, prepared(pCard, SHORT_WITH_DIFFUSIONS));
  EXPECT_GT(N_AT.gate, 1e-16);
  EXPECT_DOUBLE_EQ(P_AT.gate, N_AT.gate);
  EXPECT_DOUBLE_EQ(P_AT.bulk, N_AT.bulk);
  EXPECT_DOUBLE_EQ(P_AT.drain, N_AT.drain);
  EXPECT_DOUBLE_EQ(P_AT.cgg, N_AT.cgg);
  EXPECT_DOUBLE_EQ(P_AT.cdd, N_AT.cdd);
  EXPECT_DOUBLE_EQ(P_AT.cbs, N_AT.cbs);
  EXPECT_DOUBLE_EQ(P_AT.capbd, N_AT.capbd);
}

/** @test M devices in parallel store M times every charge and capacitance of one; the channel's
 *  part is one device's. */
TEST(MosfetBsim3Test, ParallelDevicesStoreMTimesEverything) {
  MosfetBsim3Instance three = SHORT_WITH_DIFFUSIONS;
  three.m = 3.0;
  const auto ONE =
      MosfetBsim3::stored(1.5, 1.2, 0.2, -0.5, prepared(chargeCard(), SHORT_WITH_DIFFUSIONS));
  const auto THREE = MosfetBsim3::stored(1.5, 1.2, 0.2, -0.5, prepared(chargeCard(), three));
  expectNearRelative(THREE.gate, 3.0 * ONE.gate, VALUE_TOL, "gate");
  expectNearRelative(THREE.bulk, 3.0 * ONE.bulk, VALUE_TOL, "bulk");
  expectNearRelative(THREE.drain, 3.0 * ONE.drain, VALUE_TOL, "drain");
  expectNearRelative(THREE.cgg, 3.0 * ONE.cgg, VALUE_TOL, "cgg");
  expectNearRelative(THREE.cgd, 3.0 * ONE.cgd, VALUE_TOL, "cgd");
  expectNearRelative(THREE.cgs, 3.0 * ONE.cgs, VALUE_TOL, "cgs");
  expectNearRelative(THREE.cbg, 3.0 * ONE.cbg, VALUE_TOL, "cbg");
  expectNearRelative(THREE.cbd, 3.0 * ONE.cbd, VALUE_TOL, "cbd");
  expectNearRelative(THREE.cbs, 3.0 * ONE.cbs, VALUE_TOL, "cbs");
  expectNearRelative(THREE.cdg, 3.0 * ONE.cdg, VALUE_TOL, "cdg");
  expectNearRelative(THREE.cdd, 3.0 * ONE.cdd, VALUE_TOL, "cdd");
  expectNearRelative(THREE.cds, 3.0 * ONE.cds, VALUE_TOL, "cds");
  expectNearRelative(THREE.capbd, 3.0 * ONE.capbd, VALUE_TOL, "capbd");
  expectNearRelative(THREE.capbs, 3.0 * ONE.capbs, VALUE_TOL, "capbs");
  EXPECT_DOUBLE_EQ(THREE.channel.gate, ONE.channel.gate);
  EXPECT_DOUBLE_EQ(THREE.channel.cgg, ONE.channel.cgg);
}

/** @test An overlap holds its capacitance times the voltage from the gate to its diffusion; the
 *  part over the lightly doped region falls as that voltage goes negative. */
TEST(MosfetBsim3Test, OverlapsHoldLessOverADepletedLightlyDopedRegion) {
  // Per metre of width: CGSO = 2e-10 and CGDO = 3e-10 F/m heavy, CGSL = 1e-10 and CGDL = 1.5e-10
  // F/m light, CKAPPA = 0.5 V, no fringe; CGBO = 1e-10 F/m of length; W = L = 5 um. With
  //   n = (v + 0.02 - sqrt((v + 0.02)^2 + 0.08)) / 2,   the voltage's negative part,
  //   r = sqrt(1 - 4 n / CKAPPA),
  // an overlap's charge is (heavy + light) v - light (n + CKAPPA (r - 1) / 2) and its
  // capacitance heavy + light - light (1 - 1 / r) (1 - (v + 0.02) / sqrt((v + 0.02)^2 + 0.08)) / 2.
  MosfetBsim3Model card = bareCard();
  card.cgso = 2.0e-10;
  card.cgdo = 3.0e-10;
  card.cgbo = 1.0e-10;
  card.cgsl = {1.0e-10};
  card.cgdl = {1.5e-10};
  card.ckappa = {0.5};
  const MosfetBsim3Device DEVICE = prepared(card, SQUARE);

  // Drain 1 V, gate 2.5 V, source 0 V, bulk -0.5 V: both overlaps at a positive voltage hold
  // nearly heavy + light, 2.25 fF at the drain and 1.5 fF at the source.
  const auto ON = MosfetBsim3::stored(1.0, 2.5, 0.0, -0.5, DEVICE);
  expectNearRelative(ON.gate, 8.625303470741501e-15, VALUE_TOL, "gate");
  expectNearRelative(ON.bulk, -1.5e-15, VALUE_TOL, "bulk: minus CGBO L vgb");
  expectNearRelative(ON.drain, -3.3752427820988736e-15, VALUE_TOL, "drain");
  expectNearRelative(ON.cgd, -2.2496935450010518e-15, VALUE_TOL, "cgd");
  expectNearRelative(ON.cgs, -1.4999528581886806e-15, VALUE_TOL, "cgs");
  expectNearRelative(ON.cgg, 4.249646403189733e-15, VALUE_TOL, "cgg");
  expectNearRelative(ON.cdg, -2.2496935450010518e-15, VALUE_TOL, "cdg");
  expectNearRelative(ON.cdd, 2.2496935450010518e-15, VALUE_TOL, "cdd");
  expectNearRelative(ON.cbg, -5.0e-16, VALUE_TOL, "cbg");
  EXPECT_EQ(ON.cds, 0.0);
  EXPECT_EQ(ON.cbd, 0.0);
  EXPECT_EQ(ON.cbs, 0.0);

  // Drain 3 V, gate 0.5 V, source 2 V, bulk 0 V: 2.5 V and 1.5 V under their diffusions, the
  // light parts hold 0.17 and 0.14 fF of their 0.75 and 0.5 fF.
  const auto DEPLETED = MosfetBsim3::stored(3.0, 0.5, 2.0, 0.0, DEVICE);
  expectNearRelative(DEPLETED.gate, -6.006824688245761e-15, VALUE_TOL, "gate");
  expectNearRelative(DEPLETED.bulk, -2.5e-16, VALUE_TOL, "bulk");
  expectNearRelative(DEPLETED.drain, 4.428744195474724e-15, VALUE_TOL, "drain");
  expectNearRelative(DEPLETED.cgd, -1.665924641364589e-15, VALUE_TOL, "cgd");
  expectNearRelative(DEPLETED.cgs, -1.1421668050184952e-15, VALUE_TOL, "cgs");
  expectNearRelative(DEPLETED.cgg, 3.308091446383084e-15, VALUE_TOL, "cgg");
}

/** @test A reverse-biased junction stores the depletion charge of its bottom and its two
 *  sidewalls; forward, its capacitance goes on along the straight line it has at no bias. */
TEST(MosfetBsim3Test, JunctionsStoreDepletionCharge) {
  // CJ = 8e-4 F/m^2 with MJ = 0.4 and PB = 0.9 V; CJSW = 3e-10 F/m with MJSW = 0.25 and
  // PBSW = 0.8 V; CJSWG = 5e-10 F/m with MJSWG = 0.5 and PBSWG = 0.7 V; the channel 5 um wide.
  //   drain,  AD = 6e-12 m^2, PD = 3 um, all along the gate:  4.8 fF bottom, 1.5 fF at the gate
  //   source, AS = 8e-12 m^2, PS = 12 um, 5 um along the gate: 6.4 fF bottom, 2.1 fF sidewall,
  //                                                            2.5 fF at the gate
  // Reverse, each part stores PB C (1 - (1 - v / PB)^(1 - MJ)) / (1 - MJ) and has the
  // capacitance C (1 - v / PB)^-MJ. Forward, the junction stores v (C0 + v S / 2) and has the
  // capacitance C0 + v S, with C0 the three parts' sum and S the sum of their C MJ / PB.
  MosfetBsim3Model card = bareCard();
  card.cj = 8.0e-4;
  card.mj = 0.4;
  card.pb = 0.9;
  card.cjsw = 3.0e-10;
  card.mjsw = 0.25;
  card.pbsw = 0.8;
  card.cjswg = 5.0e-10;
  card.mjswg = 0.5;
  card.pbswg = 0.7;
  MosfetBsim3Instance instance = SQUARE;
  instance.ad = 6.0e-12;
  instance.pd = 3.0e-6;
  instance.as = 8.0e-12;
  instance.ps = 12.0e-6;
  const MosfetBsim3Device DEVICE = prepared(card, instance);
  expectNearRelative(DEVICE.cv.drain.bottom, 4.8e-15, VALUE_TOL, "drain bottom");
  EXPECT_EQ(DEVICE.cv.drain.sidewall, 0.0);
  expectNearRelative(DEVICE.cv.drain.gateSidewall, 1.5e-15, VALUE_TOL, "drain gate sidewall");
  expectNearRelative(DEVICE.cv.source.bottom, 6.4e-15, VALUE_TOL, "source bottom");
  expectNearRelative(DEVICE.cv.source.sidewall, 2.1e-15, VALUE_TOL, "source sidewall");
  expectNearRelative(DEVICE.cv.source.gateSidewall, 2.5e-15, VALUE_TOL, "source gate sidewall");

  // Drain 1.5 V, source 0 V, bulk -0.5 V: 2 V and 0.5 V of reverse bias.
  const auto REVERSE = MosfetBsim3::stored(1.5, 0.0, 0.0, -0.5, DEVICE);
  const double QBD = -9.352985785984414e-15;
  const double QBS = -4.980708159757996e-15;
  expectNearRelative(REVERSE.capbd, 3.769693855934419e-15, VALUE_TOL, "capbd");
  expectNearRelative(REVERSE.capbs, 9.13259846846225e-15, VALUE_TOL, "capbs");
  expectNearRelative(REVERSE.bulk, QBD + QBS, VALUE_TOL, "bulk");
  expectNearRelative(REVERSE.drain, -QBD, VALUE_TOL, "drain");
  EXPECT_EQ(REVERSE.gate, 0.0);
  expectNearRelative(REVERSE.cdd, 3.769693855934419e-15, VALUE_TOL, "cdd");
  expectNearRelative(REVERSE.cbd, -3.769693855934419e-15, VALUE_TOL, "cbd");
  expectNearRelative(REVERSE.cbs, -9.13259846846225e-15, VALUE_TOL, "cbs");

  // Bulk 0.3 V above both ends.
  const auto FORWARD = MosfetBsim3::stored(0.0, 0.0, 0.0, 0.3, DEVICE);
  expectNearRelative(FORWARD.capbd, 7.26142857142857e-15, VALUE_TOL, "capbd");
  expectNearRelative(FORWARD.capbs, 1.258592261904762e-14, VALUE_TOL, "capbs");
  expectNearRelative(FORWARD.bulk, 2.0342142857142855e-15 + 3.537888392857143e-15, VALUE_TOL,
                     "bulk");
  expectNearRelative(FORWARD.drain, -2.0342142857142855e-15, VALUE_TOL, "drain");

  // At no bias: no charge, and the three parts' sum.
  const auto REST = MosfetBsim3::stored(0.0, 0.0, 0.0, 0.0, DEVICE);
  EXPECT_EQ(REST.bulk, 0.0);
  expectNearRelative(REST.capbd, 6.3e-15, VALUE_TOL, "capbd");
  expectNearRelative(REST.capbs, 1.1e-14, VALUE_TOL, "capbs");
}

/** @test Junction capacitances rise and built-in potentials fall in a straight line with
 *  temperature; a capacitance that would go negative is none and a potential stays at 10 mV. */
TEST(MosfetBsim3Test, PrepareMovesJunctionCapacitancesToTheDeviceTemperature) {
  // The junctions of the test above at 85 C, 58 K over TNOM, with TCJ = 1e-3, TCJSW = 6e-4 and
  // TCJSWG = 8e-4 per K and TPB = 1.6, TPBSW = 1.1 and TPBSWG = 1.3 mV/K:
  //   bottom of the drain  8e-4 (1 + 0.058) 6e-12   = 5.0784 fF
  //   its gate sidewall    5e-10 (1 + 0.0464) 3e-6  = 1.5696 fF
  //   sidewall of the source 3e-10 (1 + 0.0348) 7e-6 = 2.17308 fF
  //   PB = 0.9 - 0.0928 = 0.8072 V, PBSW = 0.8 - 0.0638 = 0.7362 V, PBSWG = 0.7 - 0.0754 = 0.6246 V
  MosfetBsim3Model card = bareCard();
  card.cj = 8.0e-4;
  card.pb = 0.9;
  card.cjsw = 3.0e-10;
  card.pbsw = 0.8;
  card.cjswg = 5.0e-10;
  card.pbswg = 0.7;
  card.tcj = 1.0e-3;
  card.tcjsw = 6.0e-4;
  card.tcjswg = 8.0e-4;
  card.tpb = 1.6e-3;
  card.tpbsw = 1.1e-3;
  card.tpbswg = 1.3e-3;
  MosfetBsim3Instance hot = SQUARE;
  hot.ad = 6.0e-12;
  hot.pd = 3.0e-6;
  hot.as = 8.0e-12;
  hot.ps = 12.0e-6;
  hot.temp = 273.15 + 85.0;
  const MosfetBsim3Device DEVICE = prepared(card, hot);
  expectNearRelative(DEVICE.cv.drain.bottom, 5.0784e-15, VALUE_TOL, "drain bottom");
  expectNearRelative(DEVICE.cv.drain.gateSidewall, 1.5696e-15, VALUE_TOL, "drain gate sidewall");
  expectNearRelative(DEVICE.cv.source.sidewall, 2.17308e-15, VALUE_TOL, "source sidewall");
  expectNearRelative(DEVICE.cv.pb, 0.8072, VALUE_TOL, "PB");
  expectNearRelative(DEVICE.cv.pbsw, 0.7362, VALUE_TOL, "PBSW");
  expectNearRelative(DEVICE.cv.pbswg, 0.6246, VALUE_TOL, "PBSWG");

  // 58 K times -0.02 per K is below -1; 58 K times 16 mV/K is more than PB.
  card.tcj = -0.02;
  card.tcjsw = -0.02;
  card.tcjswg = -0.02;
  card.tpb = 0.016;
  card.tpbsw = 0.016;
  card.tpbswg = 0.016;
  const MosfetBsim3Device BOUNDED = prepared(card, hot);
  EXPECT_EQ(BOUNDED.cv.drain.bottom, 0.0);
  EXPECT_EQ(BOUNDED.cv.drain.gateSidewall, 0.0);
  EXPECT_EQ(BOUNDED.cv.source.sidewall, 0.0);
  EXPECT_EQ(BOUNDED.cv.pb, 0.01);
  EXPECT_EQ(BOUNDED.cv.pbsw, 0.01);
  EXPECT_EQ(BOUNDED.cv.pbswg, 0.01);
}

/** @test What the charge needs and a card leaves out is derived, and the sidewall along the gate
 *  takes the other sidewall's parameters. */
TEST(MosfetBsim3Test, PrepareDerivesTheChargesParameters) {
  // The defaults on W = L = 5 um at 300.15 K, with cox, phi, K1, vtm and the model's constants
  // as in the test of what a card leaves out:
  //   cox W L                                            = 57.552217 fF
  //   fringe  = 2 eps_ox / 3.141592654 ln(1 + 0.4 um / TOX) = 7.2989666e-11 F/m
  //   overlap = (0.6 XJ cox + fringe) W                  = 1.4008882 fF at each end
  //   gate-bulk overlap = 2 WINT cox L                   = 0
  //   a third of the Debye length sqrt(eps_si vtm / (q NCH 1e6)) / 3 = 3.3060848 nm
  //   ACDE (NCH / 2e16)^-0.25                            = 0.58565960 m/V
  //   MOIN vtm K1^2 = 1.4141921 V^2 and K1 sqrt(phi)     = 1.7519145 V
  //   1 + (CLC / L)^CLE = 1 + 0.02^0.6                   = 1.0956352
  // The flat band of the charge is the threshold at no bias less phi and K1 sqrt(phi), with
  // the lateral doping's rise K1 (sqrt(1 + NLX / L) - 1) sqrt(phi) = 30.222623 mV and the narrow
  // channel's K3 TOX phi / (W + W0) = 134.71856 mV kept and the short channel's fall, below
  // 1e-10 V at this length, taken out: -1 + 0.030222623 + 0.13471856 = -0.83505881 V.
  const MosfetBsim3Device DEVICE = prepared({}, SQUARE);
  const auto& c = DEVICE.cv;
  EXPECT_TRUE(c.channel);
  EXPECT_EQ(c.partition, 0);
  expectNearRelative(c.coxWL, 5.755221666666669e-14, VALUE_TOL, "cox W L");
  EXPECT_DOUBLE_EQ(c.tox, 1.5e-8);
  expectNearRelative(c.cgso, 1.4008882315960519e-15, VALUE_TOL, "gate-source overlap");
  expectNearRelative(c.cgdo, 1.4008882315960519e-15, VALUE_TOL, "gate-drain overlap");
  EXPECT_EQ(c.cgbo, 0.0);
  EXPECT_EQ(c.cgsl, 0.0);
  EXPECT_EQ(c.cgdl, 0.0);
  EXPECT_DOUBLE_EQ(c.ckappa, 0.6);
  expectNearRelative(c.ldeb, 3.306084809536392e-09, VALUE_TOL, "a third of the Debye length");
  expectNearRelative(c.acde, 0.5856596027429395, VALUE_TOL, "ACDE at this doping");
  expectNearRelative(c.surfaceScale, 1.4141921447862826, VALUE_TOL, "MOIN vtm K1^2");
  expectNearRelative(c.surfaceRoot, 1.751914458038223, VALUE_TOL, "K1 sqrt(phi)");
  expectNearRelative(c.abulkFactor, 1.0956352499790036, VALUE_TOL, "1 + (CLC / L)^CLE");
  expectNearRelative(c.vfbzb, -0.8350588142825355, 1e-10, "flat band of the charge");
  EXPECT_DOUBLE_EQ(c.noff, 1.0);
  EXPECT_EQ(c.voffcv, 0.0);
  EXPECT_DOUBLE_EQ(c.pb, 1.0);
  EXPECT_DOUBLE_EQ(c.pbsw, 1.0);
  EXPECT_DOUBLE_EQ(c.pbswg, 1.0);
  EXPECT_DOUBLE_EQ(c.mj, 0.5);
  EXPECT_DOUBLE_EQ(c.mjsw, 0.33);
  EXPECT_DOUBLE_EQ(c.mjswg, 0.33);

  // XPART chooses the division: below a half 40/60, a half 50/50, above it 0/100.
  MosfetBsim3Model card;
  card.xpart = 0.5;
  EXPECT_EQ(prepared(card, SQUARE).cv.partition, 1);
  card.xpart = 0.51;
  EXPECT_EQ(prepared(card, SQUARE).cv.partition, 2);
  card.xpart = 0.49;
  EXPECT_EQ(prepared(card, SQUARE).cv.partition, 0);

  // A sidewall along the gate with parameters of its own.
  card = {};
  card.pbsw = 0.8;
  card.mjsw = 0.25;
  EXPECT_DOUBLE_EQ(prepared(card, SQUARE).cv.pbswg, 0.8);
  EXPECT_DOUBLE_EQ(prepared(card, SQUARE).cv.mjswg, 0.25);
  card.pbswg = 0.7;
  card.mjswg = 0.4;
  EXPECT_DOUBLE_EQ(prepared(card, SQUARE).cv.pbswg, 0.7);
  EXPECT_DOUBLE_EQ(prepared(card, SQUARE).cv.mjswg, 0.4);
  EXPECT_DOUBLE_EQ(prepared(card, SQUARE).cv.pbsw, 0.8);
  EXPECT_DOUBLE_EQ(prepared(card, SQUARE).cv.mjsw, 0.25);
}

/** @test The charge has a length and width of its own, and its overlaps follow the card's
 *  offsets where the card gives no overlap. */
TEST(MosfetBsim3Test, PrepareSizesTheChargeByItsOwnOffsets) {
  // LINT = 0.1 um and WINT = 0.2 um: the current's channel is 4.8 by 4.6 um, and the charge's
  // the same while the card gives it no offsets of its own. The gate-bulk overlap is then
  // 2 WINT cox per metre of the charge's length: 2 2e-7 2.3020887e-3 4.8e-6 = 4.4200102 fF.
  // The gate's overlaps stay at 0.6 XJ cox: DLC was not given.
  MosfetBsim3Model card;
  card.lint = 1.0e-7;
  card.wint = 2.0e-7;
  card.cf.value = 0.0;
  MosfetBsim3Device device = prepared(card, SQUARE);
  expectNearRelative(device.cv.coxWL, 0.002302088666666667 * 4.8e-6 * 4.6e-6, VALUE_TOL, "cox W L");
  expectNearRelative(device.cv.cgbo, 4.4200102400000005e-15, VALUE_TOL, "gate-bulk overlap");
  expectNearRelative(device.cv.cgso, 0.6 * 1.5e-7 * 0.002302088666666667 * 4.6e-6, VALUE_TOL,
                     "gate-source overlap");

  // DLC = 0.3 um and DWC = 0.4 um: the charge's channel is 4.4 by 4.2 um while the current's
  // stays. A gate overlap is DLC cox less the light part's CGSL or CGDL, per metre of the
  // charge's width; the gate-bulk overlap 2 DWC cox per metre of its length.
  card.dlc = 3.0e-7;
  card.dwc = 4.0e-7;
  card.cgsl = {1.0e-10};
  card.cgdl = {2.0e-10};
  device = prepared(card, SQUARE);
  EXPECT_DOUBLE_EQ(device.leff, 4.8e-6);
  EXPECT_DOUBLE_EQ(device.weff, 4.6e-6);
  expectNearRelative(device.cv.coxWL, 0.002302088666666667 * 4.4e-6 * 4.2e-6, VALUE_TOL, "cox W L");
  expectNearRelative(device.cv.cgso, (3.0e-7 * 0.002302088666666667 - 1.0e-10) * 4.2e-6, VALUE_TOL,
                     "gate-source overlap");
  expectNearRelative(device.cv.cgdo, (3.0e-7 * 0.002302088666666667 - 2.0e-10) * 4.2e-6, VALUE_TOL,
                     "gate-drain overlap");
  expectNearRelative(device.cv.cgbo, 2.0 * 4.0e-7 * 0.002302088666666667 * 4.4e-6, VALUE_TOL,
                     "gate-bulk overlap");
  expectNearRelative(device.cv.cgsl, 1.0e-10 * 4.2e-6, VALUE_TOL, "light part at the source");
  expectNearRelative(device.cv.cgdl, 2.0e-10 * 4.2e-6, VALUE_TOL, "light part at the drain");
  expectNearRelative(device.cv.abulkFactor, 1.0 + std::pow(0.1e-6 / 4.4e-6, 0.6), VALUE_TOL,
                     "1 + (CLC / L)^CLE at the charge's length");

  // A DLC that is not positive leaves the overlaps at 0.6 XJ cox.
  card.dlc = -1.0e-8;
  device = prepared(card, SQUARE);
  const double WIDTH = 5.0e-6 - 2.0 * 4.0e-7;
  expectNearRelative(device.cv.cgso, 0.6 * 1.5e-7 * 0.002302088666666667 * WIDTH, VALUE_TOL,
                     "gate-source overlap");

  // Offsets of the charge that depend on the drawn size: with every exponent 1,
  // DLC + LLC / L + LWC / W + LWLC / (L W) = 0.1 um + 0.05 + 0.02 + 0.01 um on each side, and
  // DWC + WLC / L + WWC / W + WWLC / (L W) = 0.2 um + 0.04 + 0.03 + 0.02 um.
  card = {};
  card.dlc = 1.0e-7;
  card.llc = 0.05e-6 * 5.0e-6;
  card.lwc = 0.02e-6 * 5.0e-6;
  card.lwlc = 0.01e-6 * 25.0e-12;
  card.dwc = 2.0e-7;
  card.wlc = 0.04e-6 * 5.0e-6;
  card.wwc = 0.03e-6 * 5.0e-6;
  card.wwlc = 0.02e-6 * 25.0e-12;
  device = prepared(card, SQUARE);
  EXPECT_DOUBLE_EQ(device.leff, 5.0e-6);
  expectNearRelative(device.cv.coxWL, 0.002302088666666667 * 4.42e-6 * 4.64e-6, VALUE_TOL,
                     "cox W L");
  // Not given, they are the current's: LL, LW, LWL, WL, WW and WWL.
  card = {};
  card.ll = 0.05e-6 * 5.0e-6;
  card.lw = 0.02e-6 * 5.0e-6;
  card.lwl = 0.01e-6 * 25.0e-12;
  card.wl = 0.04e-6 * 5.0e-6;
  card.ww = 0.03e-6 * 5.0e-6;
  card.wwl = 0.02e-6 * 25.0e-12;
  device = prepared(card, SQUARE);
  EXPECT_DOUBLE_EQ(device.leff, 4.84e-6);
  EXPECT_DOUBLE_EQ(device.weff, 4.82e-6);
  expectNearRelative(device.cv.coxWL, 0.002302088666666667 * 4.84e-6 * 4.82e-6, VALUE_TOL,
                     "cox W L");
}

/* ----------------------------- Circuit ----------------------------- */

/** @test A resistor-loaded inverter solved through the stamp follows ngspice's transfer curve. */
TEST(MosfetBsim3Test, ResistorLoadedInverterFollowsNgspice) {
  struct Point {
    double vin;
    double vout;
  };

  // 1.8 V -- 10 kOhm -- drain (the output); the gate is the input; source and
  // bulk grounded; the short-channel card, W = 1u, L = 0.18u. The output is
  // ngspice's operating point of the same netlist with its tolerances
  // tightened (reltol 1e-12, vntol 1e-14, abstol 1e-20).
  const MosfetBsim3Device DEVICE = prepared(shortChannelCard(), SHORT);
  constexpr double VDD = 1.8;
  constexpr double RD = 10e3;
  const std::array<Point, 8> CURVE = {{
      Point{0, 1.799999922985e+00},
      Point{0.3, 1.799834971314e+00},
      Point{0.45, 1.793801421252e+00},
      Point{0.6, 1.696227357754e+00},
      Point{0.8, 1.213660129192e+00},
      Point{1, 6.030345350821e-01},
      Point{1.4, 1.941784835668e-01},
      Point{1.8, 1.496516254907e-01},
  }};

  const NetID GROUND = 0;
  const NetID SUPPLY = 1;
  const NetID OUTPUT = 2;
  const NetID INPUT = 3;
  for (const Point& point : CURVE) {
    double vOut = VDD;
    bool converged = false;
    for (int iter = 0; iter < 100 && !converged; ++iter) {
      MnaSystem mna(4);
      mna.addVoltageSource(SUPPLY, GROUND, VDD);
      mna.addVoltageSource(INPUT, GROUND, point.vin);
      mna.addConductance(SUPPLY, OUTPUT, 1.0 / RD);
      const auto AT = MosfetBsim3::evaluate(vOut, point.vin, 0.0, 0.0, DEVICE);
      MosfetBsim3::stamp(mna, OUTPUT, INPUT, GROUND, GROUND, vOut, point.vin, 0.0, 0.0, AT);

      const auto RESULT = mna.solve();
      ASSERT_TRUE(RESULT.success) << "vin = " << point.vin << ", iteration " << iter;
      const double V_OUT = RESULT.nodeVoltages[OUTPUT];
      converged = std::abs(V_OUT - vOut) < 1e-12;
      vOut = V_OUT;
    }
    ASSERT_TRUE(converged) << "vin = " << point.vin;
    EXPECT_NEAR(vOut, point.vout, 1e-9) << "vin = " << point.vin;
  }
}
