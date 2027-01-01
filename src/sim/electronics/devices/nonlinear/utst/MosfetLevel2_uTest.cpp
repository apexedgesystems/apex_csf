/**
 * @file MosfetLevel2_uTest.cpp
 * @brief Unit tests for MosfetLevel2.
 *
 * Two kinds of reference. The tables of currents and derivatives are what
 * ngspice 42 reports for a LEVEL=2 device of the same card at the same bias
 * (its `@m1[id]` less `@m1[ibd]`, `@m1[gm]`, `@m1[gds]`, `@m1[gmbs]`,
 * `@m1[von]`, `@m1[vdsat]` at an operating point with every terminal held by
 * a source), printed to 13 digits. The other values are computed outside the
 * library from the expressions the comments restate.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"
#include "src/sim/electronics/devices/nonlinear/utst/StampProbe.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"

using sim::electronics::devices::nonlinear::MnaSystem;
using sim::electronics::devices::nonlinear::MosfetLevel1;
using sim::electronics::devices::nonlinear::MosfetLevel2;
using sim::electronics::devices::nonlinear::MosfetLevel2Device;
using sim::electronics::devices::nonlinear::MosfetLevel2Instance;
using sim::electronics::devices::nonlinear::MosfetLevel2Model;
using sim::electronics::devices::nonlinear::NetID;

using sim::electronics::devices::nonlinear::test::expectCurrent;
using sim::electronics::devices::nonlinear::test::pinTerminals;
using sim::electronics::devices::nonlinear::test::terminalNet;

namespace {

/// Relative tolerance against a row printed to 13 digits.
constexpr double ROW_TOL = 1e-9;

/// Relative tolerance against a value computed to full precision.
constexpr double VALUE_TOL = 1e-12;

/// Thermal voltage at 300.15 K (V).
constexpr double VT = 0.025864917007157463;

/// A bias and what ngspice reports for the channel there.
struct Row {
  double vgs;
  double vds;
  double vbs;
  double id;
  double gm;
  double gds;
  double gmbs;
  double von;
  double vdsat;
};

/// Electrical parameters given, nothing derived.
MosfetLevel2Model electricalCard() {
  MosfetLevel2Model card;
  card.vto = 0.8;
  card.kp = 60e-6;
  card.gamma = 0.5;
  card.phi = 0.65;
  card.lambda = 0.02;
  return card;
}

/// Process parameters only: VTO, KP, GAMMA, PHI and LAMBDA are all derived.
MosfetLevel2Model processCard() {
  MosfetLevel2Model card;
  card.tox = 40e-9;
  card.nsub = 2e16;
  card.nss = 1e10;
  card.u0 = 550.0;
  return card;
}

/// Short and narrow channel, mobility degradation and weak inversion together.
MosfetLevel2Model shortNarrowWeakCard() {
  MosfetLevel2Model card;
  card.vto = 0.75;
  card.tox = 35e-9;
  card.nsub = 3e16;
  card.nfs = 2e11;
  card.xj = 0.25e-6;
  card.ld = 0.15e-6;
  card.ucrit = 6e4;
  card.uexp = 0.12;
  card.delta = 0.8;
  return card;
}

/// A limiting carrier velocity, with weak inversion.
MosfetLevel2Model velocityCard() {
  MosfetLevel2Model card;
  card.vto = 0.8;
  card.tox = 40e-9;
  card.nsub = 2e16;
  card.vmax = 5e4;
  card.neff = 3.0;
  card.nfs = 1e11;
  return card;
}

/// A P-channel device by its electrical parameters.
MosfetLevel2Model pChannelCard() {
  MosfetLevel2Model card;
  card.pChannel = true;
  card.vto = -0.9;
  card.kp = 25e-6;
  card.gamma = 0.6;
  card.lambda = 0.03;
  return card;
}

/// No body term and a given LAMBDA: the square law, with W/L = 5.
MosfetLevel2Model squareLawCard() {
  MosfetLevel2Model card;
  card.vto = 0.7;
  card.kp = 100e-6;
  card.lambda = 0.02;
  return card;
}

constexpr MosfetLevel2Instance WIDE{.w = 10e-6, .l = 2e-6};
constexpr MosfetLevel2Instance SHORT{.w = 8e-6, .l = 1.5e-6};

/// A device that must prepare.
MosfetLevel2Device prepared(const MosfetLevel2Model& card, const MosfetLevel2Instance& instance) {
  MosfetLevel2Device device;
  EXPECT_TRUE(MosfetLevel2::prepare(card, instance, device));
  return device;
}

void expectNearRelative(double actual, double expected, double tolerance, const char* what) {
  EXPECT_NEAR(actual, expected, tolerance * std::abs(expected) + 1e-20) << what;
}

template <std::size_t N>
void expectRows(const MosfetLevel2Device& device, const std::array<Row, N>& rows) {
  for (const Row& row : rows) {
    SCOPED_TRACE(testing::Message()
                 << "vgs = " << row.vgs << ", vds = " << row.vds << ", vbs = " << row.vbs);
    const auto AT = MosfetLevel2::channel(row.vgs, row.vds, row.vbs, device);
    expectNearRelative(AT.id, row.id, ROW_TOL, "id");
    expectNearRelative(AT.gm, row.gm, ROW_TOL, "gm");
    expectNearRelative(AT.gds, row.gds, ROW_TOL, "gds");
    expectNearRelative(AT.gmbs, row.gmbs, ROW_TOL, "gmbs");
    expectNearRelative(AT.von, row.von, ROW_TOL, "von");
    expectNearRelative(AT.vdsat, row.vdsat, ROW_TOL, "vdsat");
  }
}

/// Slope of the channel current in one of its three voltages, by central
/// differences at two steps, extrapolated.
double slope(const MosfetLevel2Device& device, double vgs, double vds, double vbs, int which) {
  const auto DIFFERENCE = [&](double h) {
    std::array<double, 3> up = {vgs, vds, vbs};
    std::array<double, 3> down = {vgs, vds, vbs};
    up[static_cast<std::size_t>(which)] += h;
    down[static_cast<std::size_t>(which)] -= h;
    return (MosfetLevel2::channel(up[0], up[1], up[2], device).id -
            MosfetLevel2::channel(down[0], down[1], down[2], device).id) /
           (2.0 * h);
  };
  constexpr double H = 2e-4;
  return (4.0 * DIFFERENCE(H / 2.0) - DIFFERENCE(H)) / 3.0;
}

} // namespace

/* ----------------------------- Against ngspice ----------------------------- */

/** @test A card of electrical parameters gives ngspice's currents and derivatives. */
TEST(MosfetLevel2Test, ElectricalCardMatchesNgspice) {
  // .model NMOS (LEVEL=2 VTO=0.8 KP=60u GAMMA=0.5 PHI=0.65 LAMBDA=0.02), W=10u L=2u, 27 C.
  // Rows two and three are below threshold, where ngspice's current is zero
  // and its gm and gmbs are not.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          8.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 0.000000000000e+00, -2.260307770162e-05, 0.000000000000e+00,
          -7.457042538859e-06, 8.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 2, -1, 0.000000000000e+00, -8.732118709575e-05, 0.000000000000e+00,
          -1.866279462873e-05, 1.039148741518e+00, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 3.436277180908e-05, 6.024096385542e-05, 1.338634084350e-04,
          1.742901670172e-05, 8.000000000000e-01, 5.543894858222e-01},
      Row{1.5, 3, 0, 6.126961372571e-05, 1.769328146241e-04, 1.303608802675e-06, 4.647144069506e-05,
          8.000000000000e-01, 5.543894858222e-01},
      Row{3, 0.5, -2, 2.275617569757e-04, 1.515151515152e-04, 3.729914253783e-04,
          2.226392050302e-05, 1.210828142390e+00, 1.575332239653e+00},
      Row{3, 5, -2, 4.675837236086e-04, 5.251107465511e-04, 1.039074941352e-05, 7.127987265222e-05,
          1.210828142390e+00, 1.575332239653e+00},
      Row{2, 1, 0.3, 2.063129600044e-04, 3.061224489796e-04, 1.099579065840e-05, 1.240617478465e-04,
          7.244163336097e-01, 1.018251477100e+00},
      Row{5, 0.05, 0, 6.257273955734e-05, 1.501501501501e-05, 1.242929246282e-03,
          4.569707463096e-06, 8.000000000000e-01, 3.575332239653e+00},
  }};
  expectRows(prepared(electricalCard(), WIDE), ROWS);
}

/** @test A card of process parameters alone gives ngspice's currents and derivatives. */
TEST(MosfetLevel2Test, ProcessCardMatchesNgspice) {
  // .model NMOS (LEVEL=2 TOX=40n NSUB=2e16 NSS=1e10 UO=550), W=10u L=2u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 0.000000000000e+00, -5.125776876551e-05, 0.000000000000e+00,
          -3.276693062695e-05, 5.966922658348e-01, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 9.407575075534e-07, 1.824827258281e-05, 1.720910959551e-08,
          9.849415612126e-06, 5.966922658348e-01, 6.709436148535e-02},
      Row{0.7, 2, -1, 0.000000000000e+00, -6.769445969809e-05, 0.000000000000e+00,
          -2.617368397492e-05, 1.031449590863e+00, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 4.052189713538e-05, 5.350787111897e-05, 1.625828039449e-04,
          2.780062976022e-05, 5.966922658348e-01, 6.152167358735e-01},
      Row{1.5, 3, 0, 7.807467128746e-05, 1.744832393970e-04, 1.701017386758e-06, 8.178072136545e-05,
          5.966922658348e-01, 6.152167358735e-01},
      Row{3, 0.5, -2, 1.785434262949e-04, 1.318168781772e-04, 2.747810100894e-04,
          3.614885590528e-05, 1.349405800597e+00, 1.312466448112e+00},
      Row{3, 5, -2, 3.161532499900e-04, 3.800589298999e-04, 6.907126988979e-06, 9.804209844521e-05,
          1.349405800597e+00, 1.312466448112e+00},
      Row{2, 1, 0.3, 2.330643922548e-04, 2.686611999184e-04, 2.628643698263e-05, 2.016479678392e-04,
          4.593159436131e-01, 1.058440852638e+00},
      Row{5, 0.05, 0, 5.678416045792e-05, 1.258219788270e-05, 1.126195437323e-03,
          6.960417602173e-06, 5.966922658348e-01, 3.312466448112e+00},
  }};
  expectRows(prepared(processCard(), WIDE), ROWS);
}

/** @test Short and narrow channel, mobility degradation and weak inversion together match ngspice.
 */
TEST(MosfetLevel2Test, ShortNarrowWeakCardMatchesNgspice) {
  // .model NMOS (LEVEL=2 VTO=0.75 TOX=35n NSUB=3e16 NFS=2e11 XJ=0.25u LD=0.15u UCRIT=6e4
  // UEXP=0.12 DELTA=0.8), W=8u L=1.5u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 1.319921487402e-10, 2.858594710334e-09, 1.101482104948e-10, 1.024318137245e-09,
          6.652861350786e-01, 3.087997527914e-02},
      Row{0.7, 0.1, 0, 3.819576839258e-07, 1.552415339384e-05, 4.154605621917e-07,
          7.163150162577e-06, 6.971099800238e-01, 3.248737817276e-02},
      Row{0.7, 2, -1, 1.838590039591e-10, 4.435149512940e-09, 2.032148660268e-10,
          1.104685711516e-09, 1.010614156506e+00, 3.151006505689e-02},
      Row{1.5, 0.2, 0, 6.440141764276e-05, 8.102833414744e-05, 2.580279962489e-04,
          3.487823718968e-05, 6.946243518514e-01, 5.889540380679e-01},
      Row{1.5, 3, 0, 1.362790731889e-04, 2.877248184439e-04, 7.868333989184e-06, 1.065382394670e-04,
          6.545884500476e-01, 6.277065105561e-01},
      Row{3, 0.5, -2, 3.005008038712e-04, 1.802601883779e-04, 4.840471560574e-04,
          3.544056682211e-05, 1.274566851122e+00, 1.439620878286e+00},
      Row{3, 5, -2, 6.419121116640e-04, 6.452980453885e-04, 2.960826911521e-05, 1.131618971252e-04,
          1.209338137673e+00, 1.506908411143e+00},
      Row{2, 1, 0.3, 3.502822766701e-04, 3.958560532269e-04, 3.931039319555e-05, 2.742102902910e-04,
          5.580252542268e-01, 1.037014894292e+00},
      Row{5, 0.05, 0, 7.669152502082e-05, 1.483415319972e-05, 1.521880385158e-03,
          7.043203901966e-06, 6.984225104144e-01, 3.299544540685e+00},
  }};
  expectRows(prepared(shortNarrowWeakCard(), SHORT), ROWS);
}

/** @test A limiting carrier velocity gives ngspice's saturation voltage, currents and derivatives.
 */
TEST(MosfetLevel2Test, VelocityCardMatchesNgspice) {
  // .model NMOS (LEVEL=2 VTO=0.8 TOX=40n NSUB=2e16 NFS=1e11 VMAX=5e4 NEFF=3), W=10u L=1.5u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 1.404134627772e-12, 3.195744892547e-11, 5.630063216132e-14, 1.368369393415e-11,
          8.449386494463e-01, 2.872037669392e-02},
      Row{0.7, 0.1, 0, 9.140132566765e-09, 2.080251522163e-07, 1.667740035999e-09,
          1.062942234876e-07, 8.449386494463e-01, 2.872037669392e-02},
      Row{0.7, 2, -1, 1.317191647364e-13, 3.373670444471e-12, 5.281863198397e-15,
          1.090340616682e-12, 1.274699196841e+00, 2.908409091311e-02},
      Row{1.5, 0.2, 0, 3.778452429136e-05, 5.553535386647e-05, 1.670733847612e-04,
          3.004955325300e-05, 8.449386494463e-01, 3.842960390755e-01},
      Row{1.5, 3, 0, 6.413625700339e-05, 1.785042924570e-04, 2.287955102377e-06, 8.665635173904e-05,
          8.449386494463e-01, 3.842960390755e-01},
      Row{3, 0.5, -2, 1.947469070309e-04, 1.323212356941e-04, 4.356775964579e-04,
          3.769528681293e-05, 1.590764476001e+00, 6.988787296668e-01},
      Row{3, 5, -2, 3.011574951374e-04, 3.606546014838e-04, 8.846530304068e-06, 9.514984138675e-05,
          1.590764476001e+00, 6.988787296668e-01},
      Row{2, 1, 0.3, 2.139877155092e-04, 2.594025151648e-04, 1.720924867281e-05, 2.096929886560e-04,
          7.031170887435e-01, 5.872004724136e-01},
      Row{5, 0.05, 0, 7.184882339858e-05, 1.401812669530e-05, 1.481163236929e-03,
          9.180896454659e-06, 8.449386494463e-01, 9.976051599488e-01},
  }};
  expectRows(prepared(velocityCard(), {.w = 10e-6, .l = 1.5e-6}), ROWS);
}

/** @test A P-channel card gives ngspice's values on the device's own, reversed voltages. */
TEST(MosfetLevel2Test, PChannelCardMatchesNgspice) {
  // .model PMOS (LEVEL=2 VTO=-0.9 KP=25u GAMMA=0.6 LAMBDA=0.03), W=10u L=2u, 27 C. The rows
  // are of the device with every voltage reversed: vgs here is the source above the gate.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          9.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 0.000000000000e+00, -1.737648924521e-05, 0.000000000000e+00,
          -7.698736431826e-06, 9.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 2, -1, 0.000000000000e+00, -5.161558194447e-05, 0.000000000000e+00,
          -1.410099211079e-05, 1.194188636896e+00, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 1.164966043850e-05, 2.515090543260e-05, 4.161187191275e-05,
          9.041538362055e-06, 9.000000000000e-01, 4.499543273233e-01},
      Row{1.5, 3, 0, 1.832724869385e-05, 6.180691309386e-05, 6.041950118851e-07, 2.061066932372e-05,
          9.000000000000e-01, 4.499543273233e-01},
      Row{3, 0.5, -2, 8.262478700163e-05, 6.345177664975e-05, 1.304795607520e-04,
          1.128655861722e-05, 1.402712928251e+00, 1.369362465506e+00},
      Row{3, 5, -2, 1.600221651434e-04, 2.013768331626e-04, 5.647841122707e-06, 3.351832444753e-05,
          1.402712928251e+00, 1.369362465506e+00},
      Row{2, 1, 0.3, 7.379806880829e-05, 1.167373761582e-04, 2.282414499226e-06, 6.037513983561e-05,
          8.070483996910e-01, 9.058820389878e-01},
      Row{5, 0.05, 0, 2.544722073603e-05, 6.259389083625e-06, 5.053993327020e-04,
          2.375746538936e-06, 9.000000000000e-01, 3.369362465506e+00},
  }};
  expectRows(prepared(pChannelCard(), WIDE), ROWS);
}

/** @test Away from TNOM the parameters move as ngspice moves them. */
TEST(MosfetLevel2Test, CardAtAnotherTemperatureMatchesNgspice) {
  // The short, narrow, weak-inversion card at 85 C, TNOM 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 2.649793527685e-09, 4.702549131213e-08, 1.738312753044e-09, 1.851830548960e-08,
          5.828091352724e-01, 3.674468589533e-02},
      Row{0.7, 0.1, 0, 2.402596716343e-06, 3.375986108199e-05, 9.752049586996e-07,
          1.652607395499e-05, 6.139120500595e-01, 9.230445909414e-02},
      Row{0.7, 2, -1, 2.562367488522e-09, 5.146071507237e-08, 2.339971985572e-09,
          1.342638238214e-08, 9.465603372234e-01, 3.755442134139e-02},
      Row{1.5, 0.2, 0, 5.499413407894e-05, 6.109876970895e-05, 2.255077101554e-04,
          2.836144432235e-05, 6.114123306792e-01, 6.438389517662e-01},
      Row{1.5, 3, 0, 1.235377283471e-04, 2.368877789707e-04, 6.783500163249e-06, 9.155957978555e-05,
          5.725922270494e-01, 6.831537117691e-01},
      Row{3, 0.5, -2, 2.394534529582e-04, 1.373076044114e-04, 3.894397015554e-04,
          2.762977565544e-05, 1.217385492033e+00, 1.488534344305e+00},
      Row{3, 5, -2, 5.235503816880e-04, 5.079987315327e-04, 2.389136353511e-05, 9.040102303937e-05,
          1.152425450546e+00, 1.556273328216e+00},
      Row{2, 1, 0.3, 2.955244131341e-04, 2.996146202720e-04, 5.517471123534e-05, 2.169038520757e-04,
          4.661423598943e-01, 1.090968452466e+00},
      Row{5, 0.05, 0, 5.992731788946e-05, 1.133956042009e-05, 1.189142514231e-03,
          5.859929470101e-06, 6.152404198604e-01, 3.342899730853e+00},
  }};
  MosfetLevel2Instance hot = SHORT;
  hot.temp = 273.15 + 85.0;
  expectRows(prepared(shortNarrowWeakCard(), hot), ROWS);
}

/* ----------------------------- Preparation ----------------------------- */

/** @test Parameters a card leaves out are derived from its process parameters. */
TEST(MosfetLevel2Test, PrepareDerivesElectricalParametersFromProcess) {
  // TOX = 40 nm, NSUB = 2e16 per cm^3, NSS = 1e10 per cm^2, U0 = 550 cm^2/V/s, a gate of the
  // opposite type to the substrate, at 300.15 K (vt = kT/q = 25.8649 mV):
  //   Cox   = 3.9 eps0 / TOX                      = 8.6328595e-4 F/m^2
  //   KP    = U0 Cox                              = 4.7480727e-5 A/V^2
  //   PHI   = 2 vt ln(NSUB / 1.45e10)             = 0.73130954 V
  //   GAMMA = sqrt(2 * 11.7 eps0 q NSUB) / Cox    = 0.94384021 V^0.5
  //   VTO   = -(Eg + PHI)/2 - q NSS / Cox + GAMMA sqrt(PHI) + PHI = 0.59669227 V,
  //           with Eg = 1.16 - 7.02e-4 T^2 / (T + 1108) = 1.1150877 eV
  //   xd    = sqrt(2 * 11.7 eps0 / (q NSUB))      = 2.5428033e-7 m/V^0.5
  const MosfetLevel2Device DEVICE = prepared(processCard(), WIDE);
  expectNearRelative(DEVICE.beta, 0.0002374036362286875, VALUE_TOL, "beta = KP W / L");
  expectNearRelative(DEVICE.phi, 0.7313095354843427, VALUE_TOL, "phi");
  expectNearRelative(DEVICE.gamma, 0.9438402141825131, VALUE_TOL, "gamma");
  expectNearRelative(DEVICE.vbi, -0.210448152323504, VALUE_TOL, "vbi = VTO - GAMMA sqrt(PHI)");
  expectNearRelative(DEVICE.xd, 2.5428032880318713e-07, VALUE_TOL, "xd");
  expectNearRelative(DEVICE.vt, VT, VALUE_TOL, "vt");
  EXPECT_DOUBLE_EQ(DEVICE.sign, 1.0);

  // The same process as a P-channel device with an aluminum gate: the work
  // function is 3.2 - (3.25 + Eg/2 - PHI/2) and the body term changes sign,
  // VTO = -1.7988981 V. Inside, the device is N-channel: vbi = -(VTO + GAMMA sqrt(PHI)).
  MosfetLevel2Model aluminum = processCard();
  aluminum.pChannel = true;
  aluminum.tpg = 0;
  const MosfetLevel2Device P_DEVICE = prepared(aluminum, WIDE);
  expectNearRelative(P_DEVICE.vbi, 0.9917576878078465, VALUE_TOL, "P-channel vbi");
  EXPECT_DOUBLE_EQ(P_DEVICE.sign, -1.0);
}

/** @test Given electrical parameters are taken as they are, whatever the process says. */
TEST(MosfetLevel2Test, PrepareKeepsGivenElectricalParameters) {
  MosfetLevel2Model card = processCard();
  card.vto = 1.1;
  card.kp = 30e-6;
  card.gamma = 0.4;
  card.phi = 0.7;
  const MosfetLevel2Device DEVICE = prepared(card, WIDE);
  expectNearRelative(DEVICE.beta, 30e-6 * 5.0, VALUE_TOL, "beta");
  expectNearRelative(DEVICE.phi, 0.7, VALUE_TOL, "phi");
  EXPECT_DOUBLE_EQ(DEVICE.gamma, 0.4);
  expectNearRelative(DEVICE.vbi, 1.1 - 0.4 * std::sqrt(0.7), VALUE_TOL, "vbi");
}

/** @test Geometry: the channel is L - 2 LD long, and M devices carry M times the current. */
TEST(MosfetLevel2Test, PrepareAppliesGeometry) {
  MosfetLevel2Model card = electricalCard();
  card.ld = 0.25e-6;
  const MosfetLevel2Device DEVICE = prepared(card, {.w = 10e-6, .l = 2e-6, .m = 3.0});
  expectNearRelative(DEVICE.leff, 1.5e-6, VALUE_TOL, "leff");
  expectNearRelative(DEVICE.beta, 60e-6 * 10e-6 * 3.0 / 1.5e-6, VALUE_TOL, "beta");
  expectNearRelative(DEVICE.isDrain, 3.0e-14, VALUE_TOL, "isDrain = M IS");
  expectNearRelative(DEVICE.isSource, 3.0e-14, VALUE_TOL, "isSource = M IS");

  const MosfetLevel2Device ONE = prepared(card, {.w = 10e-6, .l = 2e-6});
  const auto THREE_AT = MosfetLevel2::channel(2.0, 1.0, -0.5, DEVICE);
  const auto ONE_AT = MosfetLevel2::channel(2.0, 1.0, -0.5, ONE);
  expectNearRelative(THREE_AT.id, 3.0 * ONE_AT.id, VALUE_TOL, "id");
  expectNearRelative(THREE_AT.gm, 3.0 * ONE_AT.gm, VALUE_TOL, "gm");
}

/** @test The junctions' saturation current is JS times the area only when JS and both areas are
 *        given. */
TEST(MosfetLevel2Test, PrepareTakesJunctionCurrentFromDensityAndArea) {
  MosfetLevel2Model card = electricalCard();
  card.js = 1e-4;
  const MosfetLevel2Device BOTH =
      prepared(card, {.w = 10e-6, .l = 2e-6, .m = 2.0, .ad = 20e-12, .as = 30e-12});
  expectNearRelative(BOTH.isDrain, 2.0 * 1e-4 * 20e-12, VALUE_TOL, "isDrain = M JS AD");
  expectNearRelative(BOTH.isSource, 2.0 * 1e-4 * 30e-12, VALUE_TOL, "isSource = M JS AS");

  // One area missing: both junctions fall back to IS.
  const MosfetLevel2Device ONE_AREA = prepared(card, {.w = 10e-6, .l = 2e-6, .ad = 20e-12});
  expectNearRelative(ONE_AREA.isDrain, 1e-14, VALUE_TOL, "isDrain = IS");
  expectNearRelative(ONE_AREA.isSource, 1e-14, VALUE_TOL, "isSource = IS");
}

/** @test A card or a geometry that cannot be a device is refused and the device left alone. */
TEST(MosfetLevel2Test, PrepareRefusesWhatCannotBeADevice) {
  const auto REFUSED = [](const MosfetLevel2Model& card, const MosfetLevel2Instance& instance) {
    MosfetLevel2Device device;
    device.beta = -1.0;
    const bool TAKEN = MosfetLevel2::prepare(card, instance, device);
    return !TAKEN && device.beta == -1.0;
  };

  MosfetLevel2Model card = electricalCard();
  card.phi = 0.0;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "PHI not positive";

  card = electricalCard();
  card.nsub = 1.45e10; // the intrinsic concentration itself
  EXPECT_TRUE(REFUSED(card, WIDE)) << "NSUB not above the intrinsic concentration";

  card = electricalCard();
  card.tox = 0.0;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "TOX not positive";

  card = electricalCard();
  card.ld = 1e-6;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "no channel left: L = 2 LD";

  EXPECT_TRUE(REFUSED(electricalCard(), {.w = 0.0, .l = 2e-6})) << "W not positive";
  EXPECT_TRUE(REFUSED(electricalCard(), {.w = 10e-6, .l = 2e-6, .m = 0.0})) << "M not positive";

  card = electricalCard();
  card.nsub = 1.46e10;
  MosfetLevel2Device device;
  EXPECT_TRUE(MosfetLevel2::prepare(card, WIDE, device)) << "NSUB just above intrinsic";
}

/**
 * @test The body-bias expression at the channel's drain end changes where the bulk is at the
 *       drain's voltage, and at that voltage exactly it is the reverse-bias one. Across it the
 *       current, gm, gds and the turn-on and saturation voltages are the same and gmbs is not.
 *
 * ngspice 42 gives both sides for the device with its drain at -2 V and its source and bulk
 * at 0 V, which is the channel the other way round with the bulk 2 V up and at its drain's
 * voltage. At a gate voltage of 1.0 V it holds the drain at -2 V and reports the value at
 * zero. At 0.8 V its step limiter leaves the drain one unit in the last place short of
 * -2 V, the bulk above the channel's drain end, and it reports the forward-bias value.
 */
TEST(MosfetLevel2Test, BodyBiasExpressionAtTheDrainEndChangesAtZero) {
  const MosfetLevel2Device DEVICE = prepared(shortNarrowWeakCard(), SHORT);
  const double BELOW_TWO = std::nextafter(2.0, 0.0);
  const double ABOVE_TWO = std::nextafter(2.0, 3.0);

  // ngspice at vgs = 1.0: the bulk at the drain end's voltage exactly.
  const auto AT_ZERO = MosfetLevel2::channel(3.0, 2.0, 2.0, DEVICE);
  expectNearRelative(AT_ZERO.gm, 7.013859008073e-04, ROW_TOL, "gm at zero");
  expectNearRelative(AT_ZERO.gds, 1.714849996002e-04, ROW_TOL, "gds at zero");
  expectNearRelative(AT_ZERO.gmbs, 2.901791203488e-04, ROW_TOL, "gmbs at zero");
  expectNearRelative(AT_ZERO.von, 2.429534094940e-01, ROW_TOL, "von at zero");
  expectNearRelative(AT_ZERO.vdsat, 2.212290963694e+00, ROW_TOL, "vdsat at zero");

  // ngspice at vgs = 0.8: the drain end one unit in the last place below the bulk.
  const auto FORWARD = MosfetLevel2::channel(2.8, BELOW_TWO, 2.0, DEVICE);
  expectNearRelative(FORWARD.gm, 7.152303674826e-04, ROW_TOL, "gm forward");
  expectNearRelative(FORWARD.gds, 8.981845865924e-05, ROW_TOL, "gds forward");
  expectNearRelative(FORWARD.gmbs, 2.943614972978e-04, ROW_TOL, "gmbs forward");
  expectNearRelative(FORWARD.von, 2.429534094940e-01, ROW_TOL, "von forward");
  expectNearRelative(FORWARD.vdsat, 2.078597056728e+00, ROW_TOL, "vdsat forward");

  // At the same gate voltage with the bulk at the drain end's voltage, and a unit in the
  // last place to either side of it.
  const auto ZERO = MosfetLevel2::channel(2.8, 2.0, 2.0, DEVICE);
  const auto REVERSE = MosfetLevel2::channel(2.8, 2.0, BELOW_TWO, DEVICE);
  const auto ABOVE = MosfetLevel2::channel(2.8, 2.0, ABOVE_TWO, DEVICE);
  EXPECT_EQ(ZERO.gmbs, REVERSE.gmbs);
  expectNearRelative(ABOVE.gmbs, FORWARD.gmbs, 1e-12, "gmbs above");
  expectNearRelative(ZERO.gmbs, 2.943206325476e-04, ROW_TOL, "gmbs at zero, vgs = 2.8");
  EXPECT_GT(FORWARD.gmbs - ZERO.gmbs, 1e-4 * ZERO.gmbs);
  for (const auto& SIDE : {REVERSE, ABOVE, FORWARD}) {
    expectNearRelative(SIDE.id, ZERO.id, 1e-12, "id");
    expectNearRelative(SIDE.gm, ZERO.gm, 1e-12, "gm");
    expectNearRelative(SIDE.gds, ZERO.gds, 1e-12, "gds");
    expectNearRelative(SIDE.von, ZERO.von, 1e-12, "von");
    expectNearRelative(SIDE.vdsat, ZERO.vdsat, 1e-12, "vdsat");
  }

  // evaluate() at the terminal voltages themselves is the value at zero.
  const auto AT = MosfetLevel2::evaluate(-2.0, 0.8, 0.0, 0.0, DEVICE);
  EXPECT_TRUE(AT.reversed);
  EXPECT_EQ(AT.channel.gmbs, ZERO.gmbs);
}

/**
 * @test A device temperature or a TNOM that is not a finite number of kelvins above zero is
 *       refused, each by itself, and the device left alone. A cold device is taken and its
 *       currents and derivatives are finite.
 */
TEST(MosfetLevel2Test, PrepareRefusesATemperatureNotAboveZero) {
  const double INFINITE = std::numeric_limits<double>::infinity();
  const double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();
  for (const double KELVIN : {0.0, -1.0, INFINITE, -INFINITE, NOT_A_NUMBER}) {
    for (const bool NOMINAL : {false, true}) {
      MosfetLevel2Model card = electricalCard();
      MosfetLevel2Instance instance = WIDE;
      (NOMINAL ? card.tnom : instance.temp) = KELVIN;
      MosfetLevel2Device device;
      device.beta = -1.0;
      EXPECT_FALSE(MosfetLevel2::prepare(card, instance, device))
          << KELVIN << " K as " << (NOMINAL ? "TNOM" : "the device's");
      EXPECT_EQ(device.beta, -1.0) << KELVIN << " K as " << (NOMINAL ? "TNOM" : "the device's");
    }
  }

  // -55 degrees Celsius.
  MosfetLevel2Instance cold = WIDE;
  cold.temp = 218.15;
  MosfetLevel2Device device;
  ASSERT_TRUE(MosfetLevel2::prepare(electricalCard(), cold, device));
  const auto AT = MosfetLevel2::evaluate(1.0, 2.0, 0.0, 0.0, device);
  EXPECT_GT(AT.channel.id, 0.0);
  for (const double VALUE : {AT.channel.id, AT.channel.gm, AT.channel.gds, AT.channel.gmbs, AT.ibd,
                             AT.ibs, AT.gbd, AT.gbs}) {
    EXPECT_TRUE(std::isfinite(VALUE));
  }
}

/**
 * @test A device that cannot exist at its temperature is refused and left alone: so hot that a
 *       potential the model takes the root of is not positive, or so far from TNOM that KP or
 *       the junctions' saturation current is not finite.
 *
 * The card's PHI = 0.65 V is 0.3244 V at 450 K and -0.27 V at 700 K.
 */
TEST(MosfetLevel2Test, PrepareRefusesADeviceThatCannotExistAtItsTemperature) {
  const auto REFUSED = [](const MosfetLevel2Model& card, const MosfetLevel2Instance& instance) {
    MosfetLevel2Device device;
    device.beta = -1.0;
    const bool TAKEN = MosfetLevel2::prepare(card, instance, device);
    return !TAKEN && device.beta == -1.0;
  };
  MosfetLevel2Model card = electricalCard();
  MosfetLevel2Instance instance = WIDE;
  instance.temp = 700.0;
  EXPECT_TRUE(REFUSED(card, instance)) << "PHI at 700 K not positive";

  // PHI = 1.2 V stays positive at 800 K, where the junction potential PB = 0.8 V does not.
  card = electricalCard();
  card.phi = 1.2;
  instance.temp = 800.0;
  EXPECT_TRUE(REFUSED(card, instance)) << "PB at 800 K not positive";

  // (T / TNOM)^1.5 is zero in double precision and KP divided by it is not finite.
  card = electricalCard();
  instance.temp = 1e-250;
  EXPECT_TRUE(REFUSED(card, instance)) << "KP at 1e-250 K not finite";

  // exp(gap / kT) at a TNOM of a millikelvin is not finite, and the junction current with it.
  card = electricalCard();
  card.phi = 1.2;
  card.pb = 1.2;
  card.tnom = 1e-3;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "junction current from a TNOM of 1 mK not finite";

  card = electricalCard();
  instance.temp = 450.0;
  MosfetLevel2Device device;
  ASSERT_TRUE(MosfetLevel2::prepare(card, instance, device));
  EXPECT_NEAR(device.phi, 0.3244, 5e-5);
  EXPECT_TRUE(std::isfinite(MosfetLevel2::evaluate(1.0, 2.0, 0.0, 0.0, device).channel.id));
}

/**
 * @test A device is given out only when every quantity of it is a finite number: a card whose
 *       values pass each test by themselves and whose products do not is refused and the
 *       device left alone. Beside each refused card, one that differs in the one value is
 *       taken, and its currents and derivatives are finite.
 */
TEST(MosfetLevel2Test, PrepareRefusesADeviceWithAQuantityThatIsNotFinite) {
  const auto REFUSED = [](const MosfetLevel2Model& card, const MosfetLevel2Instance& instance) {
    MosfetLevel2Device device;
    device.beta = -1.0;
    const bool TAKEN = MosfetLevel2::prepare(card, instance, device);
    return !TAKEN && device.beta == -1.0;
  };
  const auto FINITE = [](const MosfetLevel2Model& card, const MosfetLevel2Instance& instance) {
    MosfetLevel2Device device;
    if (!MosfetLevel2::prepare(card, instance, device)) {
      return false;
    }
    const auto AT = MosfetLevel2::evaluate(1.0, 1.0, 0.0, 0.0, device);
    bool finite = true;
    for (const double VALUE : {AT.channel.id, AT.channel.gm, AT.channel.gds, AT.channel.gmbs,
                               AT.ibd, AT.ibs, AT.gbd, AT.gbs}) {
      finite = finite && std::isfinite(VALUE);
    }
    return finite;
  };
  const double LARGEST = std::numeric_limits<double>::max();

  // IS at the top of a double's range, warmer than TNOM: the factor that moves it to the
  // device temperature is finite and above one, and their product is not.
  MosfetLevel2Model card = electricalCard();
  MosfetLevel2Instance instance = WIDE;
  instance.temp = 350.0;
  card.is = LARGEST;
  EXPECT_TRUE(REFUSED(card, instance)) << "IS at 350 K not finite";
  card.is = 1e-14;
  EXPECT_TRUE(FINITE(card, instance)) << "IS = 1e-14 A at 350 K";

  // The junction's current is its density times its area, and M times that.
  card = electricalCard();
  card.js = 1e300;
  instance = WIDE;
  instance.ad = 1e10;
  instance.as = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "JS times the area not finite";
  instance.as = 20e-12;
  EXPECT_TRUE(REFUSED(card, instance)) << "JS times the drain's area not finite";
  instance.ad = 20e-12;
  instance.as = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "JS times the source's area not finite";
  card.js = 1e-4;
  instance.ad = 20e-12;
  instance.as = 20e-12;
  EXPECT_TRUE(FINITE(card, instance)) << "JS = 1e-4 A/m^2 on 20 um^2";
  card = electricalCard();
  card.is = 1e300;
  instance = WIDE;
  instance.m = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "IS times M not finite";
  card.is = 1e-14;
  instance.m = 4.0;
  EXPECT_TRUE(FINITE(card, instance)) << "IS = 1e-14 A, four in parallel";

  // A PHI that is positive on the card and nothing beside the temperature term it is
  // moved by: the surface potential at the device temperature is zero.
  card = electricalCard();
  card.phi = 1e-30;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "PHI = 1e-30 V is zero at temperature";

  // A value of the card that is not a number.
  card = electricalCard();
  card.vmax = std::numeric_limits<double>::quiet_NaN();
  EXPECT_TRUE(REFUSED(card, WIDE)) << "VMAX not a number";

  // The charge part's capacitances are the card's times a width, a length or an area.
  card = electricalCard();
  card.charge.cgso = LARGEST;
  instance = WIDE;
  instance.m = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "CGSO times the overlap's width not finite";
  card.charge.cgso = 3e-10;
  instance.m = 4.0;
  EXPECT_TRUE(FINITE(card, instance)) << "CGSO = 0.3 nF/m, four in parallel";

  // A junction's capacitance is the card's for an area times the junction's area, and the
  // card's for a length times its perimeter.
  card = electricalCard();
  card.charge.cj = LARGEST;
  instance = WIDE;
  instance.ad = 1e10;
  instance.as = 20e-12;
  EXPECT_TRUE(REFUSED(card, instance)) << "CJ times the drain's area not finite";
  instance.ad = 20e-12;
  instance.as = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "CJ times the source's area not finite";
  card.charge.cj = 0.0;
  card.charge.cjsw = LARGEST;
  instance.as = 20e-12;
  instance.pd = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "CJSW times the drain's perimeter not finite";
  instance.pd = 18e-6;
  instance.ps = 1e10;
  EXPECT_TRUE(REFUSED(card, instance)) << "CJSW times the source's perimeter not finite";
  card.charge.cj = 3e-4;
  card.charge.cjsw = 2.5e-10;
  instance.ps = 18e-6;
  EXPECT_TRUE(FINITE(card, instance)) << "CJ = 0.3 mF/m^2 and CJSW = 0.25 nF/m";

  // The saturation current a junction does not take is not examined: JS where the areas
  // are zero, and IS where JS and both areas are given.
  card = electricalCard();
  card.js = std::numeric_limits<double>::quiet_NaN();
  EXPECT_TRUE(FINITE(card, WIDE)) << "JS not a number, no areas";
  instance = WIDE;
  instance.ad = 20e-12;
  instance.as = 20e-12;
  EXPECT_TRUE(REFUSED(card, instance)) << "JS not a number on two areas";
  card.js = 1e-4;
  card.is = LARGEST;
  instance.temp = 350.0;
  EXPECT_TRUE(FINITE(card, instance)) << "IS past a double at 350 K, JS on two areas";
}

/**
 * @test At any temperature a card is refused or gives a device whose currents and
 *       derivatives are finite: TNOM and the device together from 4.2 K, where the
 *       temperature laws are far outside what they were fitted to, to 1e8 K, and one of
 *       the two at room temperature with the other at either end.
 */
TEST(MosfetLevel2Test, DeviceAtAnyTemperatureIsRefusedOrFinite) {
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
    int card = 0;
    for (MosfetLevel2Model model :
         {MosfetLevel2Model{}, electricalCard(), processCard(), shortNarrowWeakCard()}) {
      model.tnom = AT_T.nominal;
      MosfetLevel2Instance instance = WIDE;
      instance.temp = AT_T.device;
      MosfetLevel2Device device;
      device.beta = -1.0;
      if (!MosfetLevel2::prepare(model, instance, device)) {
        EXPECT_EQ(device.beta, -1.0)
            << AT_T.nominal << " K, " << AT_T.device << " K, card " << card;
      } else {
        for (const double GATE : {0.0, 1.0, 3.0}) {
          const auto AT = MosfetLevel2::evaluate(1.0, GATE, 0.0, 0.0, device);
          for (const double VALUE : {AT.channel.id, AT.channel.gm, AT.channel.gds, AT.channel.gmbs,
                                     AT.ibd, AT.ibs, AT.gbd, AT.gbs}) {
            EXPECT_TRUE(std::isfinite(VALUE)) << AT_T.nominal << " K, " << AT_T.device
                                              << " K, card " << card << ", gate " << GATE;
          }
        }
      }
      ++card;
    }
  }
}

/* ----------------------------- Channel ----------------------------- */

/** @test Without a body term the model is the square law over 1 - LAMBDA vds. */
TEST(MosfetLevel2Test, ReducesToTheSquareLawWithoutBodyTerms) {
  // KP W/L = 5e-4 A/V^2, VTO = 0.7 V, LAMBDA = 0.02 /V, GAMMA = 0.
  const MosfetLevel2Device DEVICE = prepared(squareLawCard(), WIDE);

  // Linear, vgs = 2, vds = 0.5: beta = 5e-4 / (1 - 0.01);
  //   id = beta (1.3 * 0.5 - 0.125), gm = beta * 0.5,
  //   gds = id * 0.02 / 0.99 + beta (1.3 - 0.5).
  const auto LINEAR = MosfetLevel2::channel(2.0, 0.5, 0.0, DEVICE);
  expectNearRelative(LINEAR.id, 0.0002651515151515152, VALUE_TOL, "linear id");
  expectNearRelative(LINEAR.gm, 0.0002525252525252525, VALUE_TOL, "linear gm");
  expectNearRelative(LINEAR.gds, 0.00040939700030609124, VALUE_TOL, "linear gds");
  EXPECT_DOUBLE_EQ(LINEAR.gmbs, 0.0);
  expectNearRelative(LINEAR.vdsat, 1.3, VALUE_TOL, "vdsat = vgs - VTO");

  // Saturation, vgs = 2, vds = 3: beta = 5e-4 / (1 - 0.06);
  //   id = beta * 1.3^2 / 2, gm = beta * 1.3, gds = id * 0.02 / 0.94.
  const auto SATURATION = MosfetLevel2::channel(2.0, 3.0, 0.0, DEVICE);
  expectNearRelative(SATURATION.id, 0.00044946808510638305, VALUE_TOL, "saturation id");
  expectNearRelative(SATURATION.gm, 0.0006914893617021277, VALUE_TOL, "saturation gm");
  expectNearRelative(SATURATION.gds, 9.56315074694432e-06, VALUE_TOL, "saturation gds");
}

/** @test Without weak inversion a gate at or below the threshold less its body term cuts off. */
TEST(MosfetLevel2Test, CutsOffWithoutWeakInversion) {
  const MosfetLevel2Device DEVICE = prepared(electricalCard(), WIDE);
  // vbi = VTO - GAMMA sqrt(PHI) = 0.8 - 0.5 sqrt(0.65) = 0.39689 V.
  for (const double VGS : {-1.0, 0.0, 0.39}) {
    const auto AT = MosfetLevel2::channel(VGS, 2.0, 0.0, DEVICE);
    EXPECT_DOUBLE_EQ(AT.id, 0.0) << VGS;
    EXPECT_DOUBLE_EQ(AT.gm, 0.0) << VGS;
    EXPECT_DOUBLE_EQ(AT.gds, 0.0) << VGS;
    EXPECT_DOUBLE_EQ(AT.gmbs, 0.0) << VGS;
    expectNearRelative(AT.von, 0.8, VALUE_TOL, "von");
  }
  // Between there and the threshold the current is still zero.
  EXPECT_DOUBLE_EQ(MosfetLevel2::channel(0.6, 2.0, 0.0, DEVICE).id, 0.0);
  EXPECT_GT(MosfetLevel2::channel(0.81, 2.0, 0.0, DEVICE).id, 0.0);
}

/** @test With no drain voltage there is no current, and the channel's conductance. */
TEST(MosfetLevel2Test, ZeroDrainVoltageGivesTheChannelConductance) {
  // The square-law card with NFS = 1e11 per cm^2 at the default TOX of 100 nm:
  //   slope = 1 + q NFS / Cox = 1.4639762, von = VTO + vt slope = 0.73786562 V.
  MosfetLevel2Model card = squareLawCard();
  card.nfs = 1e11;
  const MosfetLevel2Device DEVICE = prepared(card, WIDE);
  constexpr double VON = 0.7378656235318959;

  // Above turn-on: gds = beta (vgs - VTO) = 5e-4 * 1.3; the weak-inversion offset is not in it.
  const auto STRONG = MosfetLevel2::channel(2.0, 0.0, 0.0, DEVICE);
  EXPECT_DOUBLE_EQ(STRONG.id, 0.0);
  EXPECT_DOUBLE_EQ(STRONG.gm, 0.0);
  expectNearRelative(STRONG.gds, 6.5e-4, VALUE_TOL, "gds above turn-on");
  expectNearRelative(STRONG.von, VON, VALUE_TOL, "von");

  // 0.1 V below: gds = beta vt slope exp(-0.1 / (vt slope)).
  const auto WEAK = MosfetLevel2::channel(VON - 0.1, 0.0, 0.0, DEVICE);
  EXPECT_DOUBLE_EQ(WEAK.id, 0.0);
  expectNearRelative(WEAK.gds, 1.3498300124344339e-06, 1e-10, "gds below turn-on");

  // Without weak inversion there is none below the threshold.
  const MosfetLevel2Device ABRUPT = prepared(squareLawCard(), WIDE);
  EXPECT_DOUBLE_EQ(MosfetLevel2::channel(0.6, 0.0, 0.0, ABRUPT).gds, 0.0);
}

/** @test The current is continuous where the linear region meets saturation. */
TEST(MosfetLevel2Test, CurrentIsContinuousAtTheSaturationVoltage) {
  constexpr double EPS = 1e-9;
  for (const MosfetLevel2Device& device :
       {prepared(electricalCard(), WIDE), prepared(processCard(), WIDE),
        prepared(shortNarrowWeakCard(), SHORT)}) {
    for (const double VGS : {1.2, 2.0, 4.0}) {
      for (const double VBS : {0.0, -1.5}) {
        const double VDSAT = MosfetLevel2::channel(VGS, 1.0, VBS, device).vdsat;
        ASSERT_GT(VDSAT, 0.0);
        const double BELOW = MosfetLevel2::channel(VGS, VDSAT - EPS, VBS, device).id;
        const double ABOVE = MosfetLevel2::channel(VGS, VDSAT + EPS, VBS, device).id;
        EXPECT_GT(ABOVE, 0.0);
        EXPECT_NEAR(BELOW, ABOVE, 1e-6 * ABOVE) << "vgs = " << VGS << ", vbs = " << VBS;
      }
    }
  }
}

/** @test Past the punch-through width the shortened channel is held above zero length. */
TEST(MosfetLevel2Test, HoldsTheShortenedChannelPastThePunchThroughWidth) {
  // The square-law card with LAMBDA = 0.25 /V at vds = 5: 1 - LAMBDA vds is
  // -0.25. Without doping the held length is
  //   0.25 um / (1 + (LAMBDA vds L - L) / 0.25 um) = 0.25 um / 3, L = 2 um,
  // so beta = 5e-4 * 24, and at vgs = 2:
  //   id = beta * 1.3^2 / 2, gm = beta * 1.3, gds = id * (LAMBDA / 9) * 24.
  MosfetLevel2Model card = squareLawCard();
  card.lambda = 0.25;
  const auto HELD = MosfetLevel2::channel(2.0, 5.0, 0.0, prepared(card, WIDE));
  expectNearRelative(HELD.id, 0.01014, ROW_TOL, "held id");
  expectNearRelative(HELD.gm, 0.0156, ROW_TOL, "held gm");
  expectNearRelative(HELD.gds, 0.00676, ROW_TOL, "held gds");

  // With doping the hold starts at the junction's built-in depletion width,
  // and the current is continuous there.
  MosfetLevel2Model doped = processCard();
  doped.lambda = 0.45;
  const MosfetLevel2Device DEVICE = prepared(doped, WIDE);
  ASSERT_GT(DEVICE.punchWidth, 0.0);
  const double START = (1.0 - DEVICE.punchWidth / DEVICE.leff) / doped.lambda;
  constexpr double EPS = 1e-9;
  const double BELOW = MosfetLevel2::channel(3.0, START - EPS, 0.0, DEVICE).id;
  const double ABOVE = MosfetLevel2::channel(3.0, START + EPS, 0.0, DEVICE).id;
  EXPECT_GT(BELOW, 0.0);
  EXPECT_NEAR(BELOW, ABOVE, 1e-6 * BELOW);
  EXPECT_GT(MosfetLevel2::channel(3.0, 5.0, 0.0, DEVICE).id, ABOVE);
}

/** @test With weak inversion the current is continuous in the gate voltage at turn-on. */
TEST(MosfetLevel2Test, CurrentIsContinuousAtTurnOn) {
  constexpr double EPS = 1e-9;
  MosfetLevel2Model card = electricalCard();
  card.nfs = 1e11;
  const MosfetLevel2Device DEVICE = prepared(card, WIDE);
  for (const double VBS : {0.0, -1.5}) {
    for (const double VDS : {0.01, 0.5, 5.0}) {
      const double VON = MosfetLevel2::channel(1.0, VDS, VBS, DEVICE).von;
      const double BELOW = MosfetLevel2::channel(VON - EPS, VDS, VBS, DEVICE).id;
      const double ABOVE = MosfetLevel2::channel(VON + EPS, VDS, VBS, DEVICE).id;
      EXPECT_GT(BELOW, 0.0);
      EXPECT_NEAR(BELOW, ABOVE, 1e-6 * ABOVE) << "vds = " << VDS << ", vbs = " << VBS;
    }
  }
}

/** @test In strong inversion under reverse body bias the derivatives are the current's slopes. */
TEST(MosfetLevel2Test, DerivativesAreTheSlopesOfTheCurrentInStrongInversion) {
  struct Bias {
    double vgs;
    double vds;
    double vbs;
  };
  for (const MosfetLevel2Device& device :
       {prepared(electricalCard(), WIDE), prepared(processCard(), WIDE)}) {
    for (const Bias& bias : {Bias{1.5, 0.2, -0.5}, Bias{3.0, 0.5, -2.0}, Bias{4.0, 1.0, -0.1},
                             Bias{1.5, 3.0, -0.5}, Bias{3.0, 5.0, -2.0}, Bias{2.0, 4.0, -1.0}}) {
      SCOPED_TRACE(testing::Message()
                   << "vgs = " << bias.vgs << ", vds = " << bias.vds << ", vbs = " << bias.vbs);
      const auto AT = MosfetLevel2::channel(bias.vgs, bias.vds, bias.vbs, device);
      ASSERT_GT(AT.id, 1e-6);
      expectNearRelative(AT.gm, slope(device, bias.vgs, bias.vds, bias.vbs, 0), 1e-6, "gm");
      expectNearRelative(AT.gds, slope(device, bias.vgs, bias.vds, bias.vbs, 1), 1e-6, "gds");
      expectNearRelative(AT.gmbs, slope(device, bias.vgs, bias.vds, bias.vbs, 2), 1e-6, "gmbs");
    }
  }
}

/* ----------------------------- Device ----------------------------- */

/** @test A channel with its drain below its source is the same channel with the ends exchanged. */
TEST(MosfetLevel2Test, EvaluateExchangesTheEndsOfAReversedChannel) {
  const MosfetLevel2Device DEVICE = prepared(electricalCard(), WIDE);

  // Drain 0.3 V, gate 2.5 V, source 1.8 V, bulk -0.4 V: the drain terminal is the lower end.
  const auto AT = MosfetLevel2::evaluate(0.3, 2.5, 1.8, -0.4, DEVICE);
  EXPECT_TRUE(AT.reversed);
  const auto SWAPPED = MosfetLevel2::channel(2.5 - 0.3, 1.8 - 0.3, -0.4 - 0.3, DEVICE);
  EXPECT_DOUBLE_EQ(AT.channel.id, SWAPPED.id);
  EXPECT_DOUBLE_EQ(AT.channel.gm, SWAPPED.gm);
  EXPECT_DOUBLE_EQ(AT.channel.gds, SWAPPED.gds);
  EXPECT_DOUBLE_EQ(AT.channel.gmbs, SWAPPED.gmbs);
  EXPECT_GT(AT.channel.id, 1e-5);
  // The channel's current leaves the drain terminal.
  EXPECT_DOUBLE_EQ(AT.drainCurrent(), -AT.channel.id - AT.ibd);

  // The same device with the two channel terminals exchanged carries the opposite current.
  const auto FORWARD = MosfetLevel2::evaluate(1.8, 2.5, 0.3, -0.4, DEVICE);
  EXPECT_FALSE(FORWARD.reversed);
  EXPECT_DOUBLE_EQ(FORWARD.channel.id, AT.channel.id);
  EXPECT_DOUBLE_EQ(FORWARD.drainCurrent(), FORWARD.channel.id - FORWARD.ibd);
}

/** @test A P-channel device is the N-channel one with every voltage and current reversed. */
TEST(MosfetLevel2Test, PChannelIsTheNChannelWithVoltagesReversed) {
  MosfetLevel2Model nCard = pChannelCard();
  nCard.pChannel = false;
  nCard.vto = 0.9;
  const MosfetLevel2Device N_DEVICE = prepared(nCard, WIDE);
  const MosfetLevel2Device P_DEVICE = prepared(pChannelCard(), WIDE);

  const auto N_AT = MosfetLevel2::evaluate(3.0, 2.0, 0.5, -1.0, N_DEVICE);
  const auto P_AT = MosfetLevel2::evaluate(-3.0, -2.0, -0.5, 1.0, P_DEVICE);
  EXPECT_GT(N_AT.channel.id, 1e-6);
  EXPECT_DOUBLE_EQ(P_AT.channel.id, N_AT.channel.id);
  EXPECT_DOUBLE_EQ(P_AT.channel.gm, N_AT.channel.gm);
  EXPECT_DOUBLE_EQ(P_AT.channel.gds, N_AT.channel.gds);
  EXPECT_DOUBLE_EQ(P_AT.channel.gmbs, N_AT.channel.gmbs);
  EXPECT_DOUBLE_EQ(P_AT.ibd, N_AT.ibd);
  EXPECT_DOUBLE_EQ(P_AT.drainCurrent(), -N_AT.drainCurrent());
}

/** @test Each bulk junction is an ideal diode with gmin across it. */
TEST(MosfetLevel2Test, BulkJunctionsAreDiodesWithGminAcross) {
  // IS = 1e-14 A, gmin = 1e-12 S, vt = 25.8649 mV.
  const MosfetLevel2Device DEVICE = prepared(electricalCard(), WIDE);

  // Drain 5 V above the bulk and source: the drain junction is 5 V reverse,
  // i = gmin v - IS; the source junction has no voltage, g = IS/vt + gmin.
  const auto REVERSE = MosfetLevel2::evaluate(5.0, 0.0, 0.0, 0.0, DEVICE);
  expectNearRelative(REVERSE.ibd, -5.01e-12, VALUE_TOL, "ibd");
  EXPECT_DOUBLE_EQ(REVERSE.gbd, 1e-12);
  EXPECT_DOUBLE_EQ(REVERSE.ibs, 0.0);
  expectNearRelative(REVERSE.gbs, 1.3866240899683828e-12, VALUE_TOL, "gbs");
  // No channel: the drain terminal carries what the junction takes from it.
  expectNearRelative(REVERSE.drainCurrent(), 5.01e-12, VALUE_TOL, "drain current");

  // Bulk 0.3 V above the source: i = IS (exp(v/vt) - 1) + gmin v, g = IS exp(v/vt)/vt + gmin.
  const auto FORWARD = MosfetLevel2::evaluate(5.0, 0.0, 0.0, 0.3, DEVICE);
  expectNearRelative(FORWARD.ibs, 1.0898753751253587e-09, 1e-10, "ibs");
  expectNearRelative(FORWARD.gbs, 4.212699541007007e-08, 1e-10, "gbs");

  // A gmin of the caller's.
  const auto OTHER = MosfetLevel2::evaluate(5.0, 0.0, 0.0, 0.0, DEVICE, 1e-9);
  expectNearRelative(OTHER.ibd, -5e-9 - 1e-14, VALUE_TOL, "ibd at gmin 1e-9");
}

/* ----------------------------- Stamping ----------------------------- */

/** @test The stamp is the device's linearization: exact where evaluated, first order around it. */
TEST(MosfetLevel2Test, StampIsTheLinearizationAtTheOperatingPoint) {
  struct Case {
    const char* name;
    MosfetLevel2Device device;
    double vd;
    double vg;
    double vs;
    double vb;
  };
  struct Step {
    double drain;
    double gate;
    double source;
    double bulk;
  };
  constexpr double DV = 0.05;

  // Every terminal off ground, so every stamped entry takes part. The bulk is
  // forward of the source in one case, so both junctions carry current.
  for (const Case& c :
       {Case{"saturation", prepared(electricalCard(), WIDE), 4.0, 2.8, 0.8, 0.3},
        Case{"linear, forward bulk", prepared(electricalCard(), WIDE), 1.0, 3.8, 0.8, 1.2},
        Case{"reversed", prepared(shortNarrowWeakCard(), SHORT), 0.5, 3.0, 2.5, 0.1},
        Case{"weak inversion", prepared(shortNarrowWeakCard(), SHORT), 3.0, 1.3, 0.8, 0.8},
        Case{"P-channel", prepared(pChannelCard(), WIDE), 1.0, 2.0, 4.5, 4.8},
        Case{"P-channel reversed", prepared(pChannelCard(), WIDE), 4.0, 1.0, 2.0, 4.5}}) {
    SCOPED_TRACE(c.name);
    const auto AT = MosfetLevel2::evaluate(c.vd, c.vg, c.vs, c.vb, c.device);
    ASSERT_GT(AT.channel.id, 1e-9);
    const auto STAMP = [&](MnaSystem& mna) {
      MosfetLevel2::stamp(mna, terminalNet(0), terminalNet(1), terminalNet(2), terminalNet(3), c.vd,
                          c.vg, c.vs, c.vb, AT);
    };

    // The channel runs from its acting drain to its acting source, and its
    // controlling voltages are taken from the acting source.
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
      const double BULK_SOURCE = S * AT.ibs + AT.gbs * (step.bulk - step.source);
      const double BULK_DRAIN = S * AT.ibd + AT.gbd * (step.bulk - step.drain);
      const double INTO_DRAIN = DIRECTION * CHANNEL - BULK_DRAIN;
      const double INTO_SOURCE = -DIRECTION * CHANNEL - BULK_SOURCE;
      expectCurrent(PINNED.into[0], INTO_DRAIN, "drain");
      expectCurrent(PINNED.into[1], 0.0, "gate");
      expectCurrent(PINNED.into[2], INTO_SOURCE, "source");
      expectCurrent(PINNED.into[3], BULK_SOURCE + BULK_DRAIN, "bulk");
    }

    // At the point itself the drain carries the model's drain current.
    const auto AT_POINT = pinTerminals({c.vd, c.vg, c.vs, c.vb}, STAMP);
    ASSERT_TRUE(AT_POINT.solved);
    expectCurrent(AT_POINT.into[0], AT.drainCurrent(), "drain current");
  }
}

/* ----------------------------- Circuit ----------------------------- */

/** @test A resistor-loaded inverter solved through the stamp follows ngspice's transfer curve. */
TEST(MosfetLevel2Test, ResistorLoadedInverterFollowsNgspice) {
  struct Point {
    double vin;
    double vout;
  };

  // 5 V -- 10 kOhm -- drain (the output); the gate is the input; source and
  // bulk grounded; the electrical card, W = 10u, L = 2u. The output is
  // ngspice's operating point of the same netlist with its tolerances
  // tightened (reltol 1e-12, vntol 1e-14, abstol 1e-20). With the device off
  // the output is 5 V less the 5 pA its drain junction's gmin takes through
  // the resistor.
  const MosfetLevel2Device DEVICE = prepared(electricalCard(), WIDE);
  constexpr double VDD = 5.0;
  constexpr double RD = 10e3;
  const std::array<Point, 8> CURVE = {{
      Point{0, 4.999999949900e+00},
      Point{0.5, 4.999999949900e+00},
      Point{0.9, 4.987224736259e+00},
      Point{1.2, 4.794053560451e+00},
      Point{1.5, 4.368923059027e+00},
      Point{2, 3.168081224517e+00},
      Point{3, 8.144929682984e-01},
      Point{5, 3.861560804354e-01},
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
      const auto AT = MosfetLevel2::evaluate(vOut, point.vin, 0.0, 0.0, DEVICE);
      MosfetLevel2::stamp(mna, OUTPUT, INPUT, GROUND, GROUND, vOut, point.vin, 0.0, 0.0, AT);

      const auto RESULT = mna.solve();
      ASSERT_TRUE(RESULT.success) << "vin = " << point.vin << ", iteration " << iter;
      // The drain step goes through the drain-voltage limiter a solver
      // applies to a MOSFET of any level: an unlimited step from saturation
      // lands far below ground, on the drain junction's exponential.
      const double V_OUT = MosfetLevel1::limvds(RESULT.nodeVoltages[OUTPUT], vOut);
      converged = std::abs(V_OUT - vOut) < 1e-12;
      vOut = V_OUT;
    }
    ASSERT_TRUE(converged) << "vin = " << point.vin;
    EXPECT_NEAR(vOut, point.vout, 1e-9) << "vin = " << point.vin;
  }
}
