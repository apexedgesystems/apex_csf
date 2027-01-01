/**
 * @file MosfetLevel3_uTest.cpp
 * @brief Unit tests for MosfetLevel3.
 *
 * Two kinds of reference. The tables of currents and derivatives are what
 * ngspice 42 reports for a LEVEL=3 device of the same card at the same bias
 * (its `@m1[id]` less `@m1[ibd]`, `@m1[gm]`, `@m1[gds]`, `@m1[gmbs]`,
 * `@m1[von]`, `@m1[vdsat]` at an operating point with every terminal held by
 * a source), printed to 13 digits. The other values are computed outside the
 * library from the expressions the comments restate.
 */

#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3.hpp"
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
using sim::electronics::devices::nonlinear::MosfetLevel3;
using sim::electronics::devices::nonlinear::MosfetLevel3Device;
using sim::electronics::devices::nonlinear::MosfetLevel3Instance;
using sim::electronics::devices::nonlinear::MosfetLevel3Model;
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

/// Electrical parameters given, nothing derived, no doping: no channel-length modulation.
MosfetLevel3Model electricalCard() {
  MosfetLevel3Model card;
  card.vto = 0.8;
  card.kp = 110e-6;
  card.gamma = 0.5;
  card.phi = 0.7;
  return card;
}

/// Process parameters only: VTO, KP, GAMMA and PHI are all derived.
MosfetLevel3Model processCard() {
  MosfetLevel3Model card;
  card.tox = 20e-9;
  card.nsub = 5e16;
  card.nss = 1e10;
  card.u0 = 550.0;
  return card;
}

/// Short and narrow channel, static feedback, mobility modulation and weak inversion together.
MosfetLevel3Model shortNarrowWeakCard() {
  MosfetLevel3Model card;
  card.vto = 0.75;
  card.tox = 18e-9;
  card.nsub = 6e16;
  card.nfs = 3e11;
  card.xj = 0.2e-6;
  card.ld = 0.1e-6;
  card.delta = 0.9;
  card.theta = 0.09;
  card.eta = 0.04;
  card.kappa = 0.6;
  return card;
}

/// A limiting carrier velocity, with weak inversion and mobility modulation.
MosfetLevel3Model velocityCard() {
  MosfetLevel3Model card;
  card.vto = 0.8;
  card.tox = 20e-9;
  card.nsub = 5e16;
  card.vmax = 1.5e5;
  card.nfs = 2e11;
  card.theta = 0.05;
  return card;
}

/// A P-channel device by its electrical parameters.
MosfetLevel3Model pChannelCard() {
  MosfetLevel3Model card;
  card.pChannel = true;
  card.vto = -0.9;
  card.kp = 40e-6;
  card.gamma = 0.6;
  card.theta = 0.1;
  return card;
}

/// No body term, no doping: the square law, with W/L = 5.
MosfetLevel3Model squareLawCard() {
  MosfetLevel3Model card;
  card.vto = 0.7;
  card.kp = 100e-6;
  return card;
}

constexpr MosfetLevel3Instance WIDE{.w = 10e-6, .l = 2e-6};
constexpr MosfetLevel3Instance SHORT{.w = 8e-6, .l = 1e-6};
constexpr MosfetLevel3Instance SHORT_WIDE{.w = 10e-6, .l = 1e-6};

/// A device that must prepare.
MosfetLevel3Device prepared(const MosfetLevel3Model& card, const MosfetLevel3Instance& instance) {
  MosfetLevel3Device device;
  EXPECT_TRUE(MosfetLevel3::prepare(card, instance, device));
  return device;
}

void expectNearRelative(double actual, double expected, double tolerance, const char* what) {
  EXPECT_NEAR(actual, expected, tolerance * std::abs(expected) + 1e-20) << what;
}

template <std::size_t N>
void expectRows(const MosfetLevel3Device& device, const std::array<Row, N>& rows) {
  for (const Row& row : rows) {
    SCOPED_TRACE(testing::Message()
                 << "vgs = " << row.vgs << ", vds = " << row.vds << ", vbs = " << row.vbs);
    const auto AT = MosfetLevel3::channel(row.vgs, row.vds, row.vbs, device);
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
double slope(const MosfetLevel3Device& device, double vgs, double vds, double vbs, int which) {
  const auto DIFFERENCE = [&](double h) {
    std::array<double, 3> up = {vgs, vds, vbs};
    std::array<double, 3> down = {vgs, vds, vbs};
    up[static_cast<std::size_t>(which)] += h;
    down[static_cast<std::size_t>(which)] -= h;
    return (MosfetLevel3::channel(up[0], up[1], up[2], device).id -
            MosfetLevel3::channel(down[0], down[1], down[2], device).id) /
           (2.0 * h);
  };
  constexpr double H = 2e-4;
  return (4.0 * DIFFERENCE(H / 2.0) - DIFFERENCE(H)) / 3.0;
}

} // namespace

/* ----------------------------- Against ngspice ----------------------------- */

/** @test A card of electrical parameters gives ngspice's currents and derivatives. */
TEST(MosfetLevel3Test, ElectricalCardMatchesNgspice) {
  // .model NMOS (LEVEL=3 VTO=0.8 KP=110u GAMMA=0.5 PHI=0.7), W=10u L=2u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          8.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          0.000000000000e+00, 8.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 2, -1, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          0.000000000000e+00, 1.033590227253e+00, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 6.435656066217e-05, 1.100000000000e-04, 2.585656066217e-04,
          3.169490151539e-05, 8.000000000000e-01, 6.090115034568e-01},
      Row{1.5, 3, 0, 1.172347144154e-04, 3.349563269013e-04, 0.000000000000e+00, 8.920264170021e-05,
          8.000000000000e-01, 6.090115034568e-01},
      Row{3, 0.5, -2, 4.201252089792e-04, 2.750000000000e-04, 6.922904385615e-04,
          4.087140097639e-05, 1.203253822991e+00, 1.669725829552e+00},
      Row{3, 5, -2, 8.250202127477e-04, 9.183492062534e-04, 0.000000000000e+00, 1.289215456047e-04,
          1.203253822991e+00, 1.669725829552e+00},
      Row{2, 1, 0.3, 3.757124961790e-04, 5.500000000000e-04, 5.082237342334e-05, 8.211103859202e-05,
          7.261770564823e-01, 1.078214709934e+00},
      Row{5, 0.05, 0, 1.147097850414e-04, 2.750000000000e-05, 2.278391401655e-03,
          8.143828861592e-06, 8.000000000000e-01, 3.654069020741e+00},
  }};
  expectRows(prepared(electricalCard(), WIDE), ROWS);
}

/** @test A card of process parameters alone gives ngspice's currents and derivatives. */
TEST(MosfetLevel3Test, ProcessCardMatchesNgspice) {
  // .model NMOS (LEVEL=3 TOX=20n NSUB=5e16 NSS=1e10 UO=550), W=10u L=2u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          4.804358391978e-01, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 7.552771413691e-06, 4.737939253958e-05, 4.690407808143e-05,
          1.971934550818e-05, 4.804358391978e-01, 1.812371865692e-01},
      Row{0.7, 2, -1, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          0.000000000000e+00, 8.172216630316e-01, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 8.531813511747e-05, 9.491258805822e-05, 3.691303437571e-04,
          3.885863342668e-05, 4.804358391978e-01, 8.415897173538e-01},
      Row{1.5, 3, 0, 2.153569576841e-04, 4.202031129166e-04, 2.720899666109e-06, 1.538247715531e-04,
          4.804358391978e-01, 8.415897173538e-01},
      Row{3, 0.5, -2, 3.932076637072e-04, 2.371068888114e-04, 6.547736003550e-04,
          5.188920826518e-05, 1.065926653331e+00, 1.739401398877e+00},
      Row{3, 5, -2, 8.560686618763e-04, 8.772930492723e-04, 8.846848086441e-06, 1.811420481288e-04,
          1.065926653331e+00, 1.739401398877e+00},
      Row{2, 1, 0.3, 4.771545524597e-04, 4.694312068580e-04, 1.881232105263e-04, 1.085060693051e-04,
          3.740582195757e-01, 1.298425758230e+00},
      Row{5, 0.05, 0, 1.065770757766e-04, 2.374035806515e-05, 2.117161104232e-03,
          9.960293979359e-06, 4.804358391978e-01, 3.730632039536e+00},
  }};
  expectRows(prepared(processCard(), WIDE), ROWS);
}

/** @test Short and narrow channel, static feedback, mobility and weak inversion match ngspice. */
TEST(MosfetLevel3Test, ShortNarrowWeakCardMatchesNgspice) {
  // .model NMOS (LEVEL=3 VTO=0.75 TOX=18n NSUB=6e16 NFS=3e11 XJ=0.2u LD=0.1u DELTA=0.9
  // THETA=0.09 ETA=0.04 KAPPA=0.6), W=8u L=1u, 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 2.320907480750e-10, 5.531011720318e-09, 1.986665110707e-10, 2.179232952900e-09,
          6.525712899421e-01, 3.514661417232e-02},
      Row{0.7, 0.1, 0, 6.034037546135e-07, 1.426978553482e-05, 6.476355694574e-07,
          4.902237141928e-06, 7.156320325962e-01, 3.514661417232e-02},
      Row{0.7, 2, -1, 4.316470130846e-09, 1.121508822616e-07, 4.003381690198e-09,
          2.442412011074e-08, 9.067485983635e-01, 3.415905367588e-02},
      Row{1.5, 0.2, 0, 1.522291328992e-04, 2.007990739351e-04, 6.410501899915e-04,
          6.473308693043e-05, 7.123130461407e-01, 6.963737839076e-01},
      Row{1.5, 3, 0, 4.845882927034e-04, 9.861251531376e-04, 6.157903987615e-05, 2.816109077577e-04,
          6.193814253873e-01, 7.743856289289e-01},
      Row{3, 0.5, -2, 8.004520336377e-04, 4.274149049806e-04, 1.348061057612e-03,
          6.500789938799e-05, 1.134216805210e+00, 1.732489491741e+00},
      Row{3, 5, -2, 2.519850676810e-03, 2.144082218786e-03, 2.032296833281e-04, 2.986382699682e-04,
          9.848624147131e-01, 1.868472681331e+00},
      Row{2, 1, 0.3, 8.676071392975e-04, 8.962758863093e-04, 3.552960903860e-04, 1.669599478013e-04,
          6.020402943561e-01, 1.172676770042e+00},
      Row{5, 0.05, 0, 1.779251812095e-04, 2.990117833845e-05, 3.534820480251e-03,
          9.904019179419e-06, 7.172915258240e-01, 3.630284491354e+00},
  }};
  expectRows(prepared(shortNarrowWeakCard(), SHORT), ROWS);
}

/** @test A limiting carrier velocity gives ngspice's saturation voltage, currents and derivatives.
 */
TEST(MosfetLevel3Test, VelocityCardMatchesNgspice) {
  // .model NMOS (LEVEL=3 VTO=0.8 TOX=20n NSUB=5e16 NFS=2e11 VMAX=1.5e5 THETA=0.05), W=10u L=1u,
  // 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 1.634729286368e-12, 3.928486016129e-11, 8.669506212409e-15, 2.030500691601e-11,
          8.416047206551e-01, 3.410685121382e-02},
      Row{0.7, 0.1, 0, 2.423715152009e-08, 5.824519730068e-07, 1.298975585694e-10,
          2.616788212800e-07, 8.416047206551e-01, 3.410685121382e-02},
      Row{0.7, 2, -1, 2.363163105169e-12, 6.233895658332e-11, 1.215795666431e-14,
          1.907812874828e-11, 1.174687712783e+00, 3.302967561546e-02},
      Row{1.5, 0.2, 0, 1.075620390551e-04, 1.809959874696e-04, 3.866652214414e-04,
          7.402685030928e-05, 8.416047206551e-01, 5.140787739769e-01},
      Row{1.5, 3, 0, 1.813172783641e-04, 4.560645022983e-04, 4.234619139062e-06, 1.768089690467e-04,
          8.416047206551e-01, 5.140787739769e-01},
      Row{3, 0.5, -2, 5.405407176840e-04, 3.833331573967e-04, 6.874080832963e-04,
          8.376783877772e-05, 1.421945561553e+00, 1.086552235129e+00},
      Row{3, 5, -2, 8.528859655312e-04, 8.059019658319e-04, 1.736493424824e-05, 1.713949550830e-04,
          1.421945561553e+00, 1.086552235129e+00},
      Row{2, 1, 0.3, 4.906067757562e-04, 5.974641333299e-04, 3.197695693351e-05, 1.435923529751e-04,
          7.373359575074e-01, 8.461996206242e-01},
      Row{5, 0.05, 0, 1.755929158560e-04, 3.497358634353e-05, 3.429246427777e-03,
          1.464895427242e-05, 8.416047206551e-01, 1.890798800749e+00},
  }};
  expectRows(prepared(velocityCard(), SHORT_WIDE), ROWS);
}

/** @test A P-channel card gives ngspice's values on the device's own, reversed voltages. */
TEST(MosfetLevel3Test, PChannelCardMatchesNgspice) {
  // .model PMOS (LEVEL=3 VTO=-0.9 KP=40u GAMMA=0.6 THETA=0.1), W=10u L=2u, 27 C. The rows are
  // of the device with every voltage reversed: vgs here is the source above the gate.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          9.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 0.1, 0, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          0.000000000000e+00, 9.000000000000e-01, 0.000000000000e+00},
      Row{0.7, 2, -1, 0.000000000000e+00, 0.000000000000e+00, 0.000000000000e+00,
          0.000000000000e+00, 1.194188636896e+00, 0.000000000000e+00},
      Row{1.5, 0.2, 0, 1.813717295355e-05, 3.602479500438e-05, 6.816418236565e-05,
          1.334338346462e-05, 9.000000000000e-01, 5.026602593390e-01},
      Row{1.5, 3, 0, 2.845246750975e-05, 9.215736331776e-05, 0.000000000000e+00, 3.184578804633e-05,
          9.000000000000e-01, 5.026602593390e-01},
      Row{3, 0.5, -2, 1.141672660875e-04, 7.638275472808e-05, 1.812103192371e-04,
          1.382552960659e-05, 1.402712928251e+00, 1.461344009480e+00},
      Row{3, 5, -2, 2.012699935148e-04, 2.346598828336e-04, 0.000000000000e+00, 4.036476595945e-05,
          1.402712928251e+00, 1.461344009480e+00},
      Row{2, 1, 0.3, 1.023665192828e-04, 1.624732742959e-04, 0.000000000000e+00, 2.697247585478e-05,
          8.070483996910e-01, 9.604610074102e-01},
      Row{5, 0.05, 0, 2.886637426112e-05, 5.044937995666e-06, 5.730946867567e-04,
          1.925283618367e-06, 9.000000000000e-01, 3.434845105483e+00},
  }};
  expectRows(prepared(pChannelCard(), WIDE), ROWS);
}

/** @test Away from TNOM the parameters move as ngspice moves them. */
TEST(MosfetLevel3Test, CardAtAnotherTemperatureMatchesNgspice) {
  // The short, narrow, weak-inversion card at 85 C, TNOM 27 C.
  const std::array<Row, 9> ROWS = {{
      Row{0.3, 2, 0, 4.037405151223e-09, 7.927716531477e-08, 2.893981036540e-09, 3.331730883487e-08,
          5.881748344232e-01, 4.215983123992e-02},
      Row{0.7, 0.1, 0, 3.687552678255e-06, 7.241197765966e-05, 4.016438576799e-06,
          2.574942905160e-05, 6.512355770774e-01, 8.263690072282e-02},
      Row{0.7, 2, -1, 3.613908149230e-08, 7.826986323981e-07, 2.833361355381e-08,
          1.746457305097e-07, 8.543857868998e-01, 4.082816143974e-02},
      Row{1.5, 0.2, 0, 1.278289024370e-04, 1.522719087977e-04, 5.463471311915e-04,
          5.263174789182e-05, 6.479165906219e-01, 7.494344650717e-01},
      Row{1.5, 3, 0, 4.246181798898e-04, 7.966051751470e-04, 5.190129797011e-05, 2.364025793752e-04,
          5.549849698684e-01, 8.265726622439e-01},
      Row{3, 0.5, -2, 6.320182135703e-04, 3.252697525856e-04, 1.070360956894e-03,
          5.049561118630e-05, 1.086381723731e+00, 1.779688303328e+00},
      Row{3, 5, -2, 2.022202528205e-03, 1.669522588364e-03, 1.618201874037e-04, 2.358495815389e-04,
          9.370273332348e-01, 1.915444363915e+00},
      Row{2, 1, 0.3, 7.128066826924e-04, 6.811788927278e-04, 3.111432005202e-04, 1.233566142688e-04,
          5.337635186805e-01, 1.214635241722e+00},
      Row{5, 0.05, 0, 1.381680241436e-04, 2.272456097736e-05, 2.745059654990e-03,
          8.101702000601e-06, 6.528950703051e-01, 3.650488562370e+00},
  }};
  MosfetLevel3Instance hot = SHORT;
  hot.temp = 273.15 + 85.0;
  expectRows(prepared(shortNarrowWeakCard(), hot), ROWS);
}

/* ----------------------------- Preparation ----------------------------- */

/** @test Parameters a card leaves out are derived from its process parameters. */
TEST(MosfetLevel3Test, PrepareDerivesElectricalParametersFromProcess) {
  // TOX = 20 nm, NSUB = 5e16 per cm^3, NSS = 1e10 per cm^2, U0 = 550 cm^2/V/s, a gate of the
  // opposite type to the substrate, at 300.15 K (vt = kT/q = 25.8649 mV):
  //   Cox   = 3.9 eps0 / TOX                      = 1.7265719e-3 F/m^2
  //   KP    = U0 Cox                              = 9.4961454e-5 A/V^2
  //   ni    = 1.45e10 (T/300)^1.5 exp(Eg (1/300 - 1/T) / (2 k/q)) = 1.4668120e10 per cm^3,
  //           with Eg = 1.16 - 7.02e-4 T^2 / (T + 1108) = 1.1150877 eV
  //   PHI   = 2 vt ln(NSUB / ni)                  = 0.77811277 V
  //   GAMMA = sqrt(2 * 11.7 eps0 q NSUB) / Cox    = 0.74617121 V^0.5
  //   VTO   = -(Eg + PHI)/2 - q NSS / Cox + GAMMA sqrt(PHI) + PHI = 0.48043584 V
  //   alpha = 2 * 11.7 eps0 / (q NSUB)            = 2.5863394e-14 m^2/V, xd = sqrt(alpha)
  const MosfetLevel3Device DEVICE = prepared(processCard(), WIDE);
  expectNearRelative(DEVICE.beta, 0.000474807272457375, VALUE_TOL, "beta = KP W / L");
  expectNearRelative(DEVICE.phi, 0.77811277140254, VALUE_TOL, "phi");
  expectNearRelative(DEVICE.gamma, 0.746171206019475, VALUE_TOL, "gamma");
  expectNearRelative(DEVICE.vbi, -0.1777670098861961, VALUE_TOL, "vbi = VTO - GAMMA sqrt(PHI)");
  expectNearRelative(DEVICE.alpha, 2.586339424650279e-14, VALUE_TOL, "alpha");
  expectNearRelative(DEVICE.xd, 1.6082100063891778e-07, VALUE_TOL, "xd");
  expectNearRelative(DEVICE.vt, VT, VALUE_TOL, "vt");
  EXPECT_DOUBLE_EQ(DEVICE.sign, 1.0);

  // The same process as a P-channel device with an aluminum gate: the work
  // function is 3.2 - (3.25 + Eg/2 - PHI/2) and the body term changes sign,
  // VTO = -1.6640826 V. Inside, the device is N-channel: vbi = -(VTO + GAMMA sqrt(PHI)).
  MosfetLevel3Model aluminum = processCard();
  aluminum.pChannel = true;
  aluminum.tpg = 0;
  const MosfetLevel3Device P_DEVICE = prepared(aluminum, WIDE);
  expectNearRelative(P_DEVICE.vbi, 1.0058797812887357, VALUE_TOL, "P-channel vbi");
  EXPECT_DOUBLE_EQ(P_DEVICE.sign, -1.0);
}

/** @test Given electrical parameters are taken as they are, whatever the process says. */
TEST(MosfetLevel3Test, PrepareKeepsGivenElectricalParameters) {
  MosfetLevel3Model card = processCard();
  card.vto = 1.1;
  card.kp = 30e-6;
  card.gamma = 0.4;
  card.phi = 0.7;
  card.delvto = 0.05;
  const MosfetLevel3Device DEVICE = prepared(card, WIDE);
  expectNearRelative(DEVICE.beta, 30e-6 * 5.0, VALUE_TOL, "beta");
  expectNearRelative(DEVICE.phi, 0.7, VALUE_TOL, "phi");
  EXPECT_DOUBLE_EQ(DEVICE.gamma, 0.4);
  expectNearRelative(DEVICE.vbi, 1.1 + 0.05 - 0.4 * std::sqrt(0.7), VALUE_TOL,
                     "vbi = VTO + DELVTO - GAMMA sqrt(PHI)");
}

/** @test Geometry: the channel is L - 2 LD + XL long and W - 2 WD + XW wide; M devices carry M
 *        times the current. */
TEST(MosfetLevel3Test, PrepareAppliesGeometry) {
  MosfetLevel3Model card = electricalCard();
  card.ld = 0.25e-6;
  card.xl = 0.1e-6;
  card.wd = 0.5e-6;
  card.xw = -0.2e-6;
  const MosfetLevel3Device DEVICE = prepared(card, {.w = 10e-6, .l = 2e-6, .m = 3.0});
  expectNearRelative(DEVICE.leff, 1.6e-6, VALUE_TOL, "leff");
  expectNearRelative(DEVICE.weff, 8.8e-6, VALUE_TOL, "weff");
  expectNearRelative(DEVICE.beta, 110e-6 * 8.8e-6 * 3.0 / 1.6e-6, VALUE_TOL, "beta");
  expectNearRelative(DEVICE.isDrain, 3.0e-14, VALUE_TOL, "isDrain = M IS");
  expectNearRelative(DEVICE.isSource, 3.0e-14, VALUE_TOL, "isSource = M IS");

  const MosfetLevel3Device ONE = prepared(card, {.w = 10e-6, .l = 2e-6});
  const auto THREE_AT = MosfetLevel3::channel(2.0, 1.0, -0.5, DEVICE);
  const auto ONE_AT = MosfetLevel3::channel(2.0, 1.0, -0.5, ONE);
  expectNearRelative(THREE_AT.id, 3.0 * ONE_AT.id, VALUE_TOL, "id");
  expectNearRelative(THREE_AT.gm, 3.0 * ONE_AT.gm, VALUE_TOL, "gm");
}

/** @test The junctions' saturation current is JS times the area only when JS and both areas are
 *        given. */
TEST(MosfetLevel3Test, PrepareTakesJunctionCurrentFromDensityAndArea) {
  MosfetLevel3Model card = electricalCard();
  card.js = 1e-4;
  const MosfetLevel3Device BOTH =
      prepared(card, {.w = 10e-6, .l = 2e-6, .m = 2.0, .ad = 20e-12, .as = 30e-12});
  expectNearRelative(BOTH.isDrain, 2.0 * 1e-4 * 20e-12, VALUE_TOL, "isDrain = M JS AD");
  expectNearRelative(BOTH.isSource, 2.0 * 1e-4 * 30e-12, VALUE_TOL, "isSource = M JS AS");

  // One area missing: both junctions fall back to IS.
  const MosfetLevel3Device ONE_AREA = prepared(card, {.w = 10e-6, .l = 2e-6, .ad = 20e-12});
  expectNearRelative(ONE_AREA.isDrain, 1e-14, VALUE_TOL, "isDrain = IS");
  expectNearRelative(ONE_AREA.isSource, 1e-14, VALUE_TOL, "isSource = IS");
}

/** @test A card or a geometry that cannot be a device is refused and the device left alone. */
TEST(MosfetLevel3Test, PrepareRefusesWhatCannotBeADevice) {
  const auto REFUSED = [](const MosfetLevel3Model& card, const MosfetLevel3Instance& instance) {
    MosfetLevel3Device device;
    device.beta = -1.0;
    const bool TAKEN = MosfetLevel3::prepare(card, instance, device);
    return !TAKEN && device.beta == -1.0;
  };

  MosfetLevel3Model card = electricalCard();
  card.phi = 0.0;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "PHI not positive";

  // The intrinsic concentration at 300.15 K is 1.4668e10 per cm^3.
  card = electricalCard();
  card.nsub = 1.46e10;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "NSUB not above the intrinsic concentration";

  card = electricalCard();
  card.tox = 0.0;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "TOX not positive";

  card = electricalCard();
  card.ld = 1e-6;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "no channel left: L = 2 LD";

  card = electricalCard();
  card.wd = 5e-6;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "no channel left: W = 2 WD";

  EXPECT_TRUE(REFUSED(electricalCard(), {.w = 0.0, .l = 2e-6})) << "W not positive";
  EXPECT_TRUE(REFUSED(electricalCard(), {.w = 10e-6, .l = 2e-6, .m = 0.0})) << "M not positive";

  card = electricalCard();
  card.nsub = 1.47e10;
  MosfetLevel3Device device;
  EXPECT_TRUE(MosfetLevel3::prepare(card, WIDE, device)) << "NSUB just above intrinsic";
}

/**
 * @test A device temperature or a TNOM that is not a finite number of kelvins above zero is
 *       refused, each by itself, and the device left alone. A cold device is taken and its
 *       currents and derivatives are finite.
 */
TEST(MosfetLevel3Test, PrepareRefusesATemperatureNotAboveZero) {
  const double INFINITE = std::numeric_limits<double>::infinity();
  const double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();
  for (const double KELVIN : {0.0, -1.0, INFINITE, -INFINITE, NOT_A_NUMBER}) {
    for (const bool NOMINAL : {false, true}) {
      MosfetLevel3Model card = electricalCard();
      MosfetLevel3Instance instance = WIDE;
      (NOMINAL ? card.tnom : instance.temp) = KELVIN;
      MosfetLevel3Device device;
      device.beta = -1.0;
      EXPECT_FALSE(MosfetLevel3::prepare(card, instance, device))
          << KELVIN << " K as " << (NOMINAL ? "TNOM" : "the device's");
      EXPECT_EQ(device.beta, -1.0) << KELVIN << " K as " << (NOMINAL ? "TNOM" : "the device's");
    }
  }

  // -55 degrees Celsius.
  MosfetLevel3Instance cold = WIDE;
  cold.temp = 218.15;
  MosfetLevel3Device device;
  ASSERT_TRUE(MosfetLevel3::prepare(electricalCard(), cold, device));
  const auto AT = MosfetLevel3::evaluate(1.0, 2.0, 0.0, 0.0, device);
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
 * The card's PHI = 0.7 V is 0.3993 V at 450 K and -0.15 V at 700 K.
 */
TEST(MosfetLevel3Test, PrepareRefusesADeviceThatCannotExistAtItsTemperature) {
  const auto REFUSED = [](const MosfetLevel3Model& card, const MosfetLevel3Instance& instance) {
    MosfetLevel3Device device;
    device.beta = -1.0;
    const bool TAKEN = MosfetLevel3::prepare(card, instance, device);
    return !TAKEN && device.beta == -1.0;
  };
  MosfetLevel3Model card = electricalCard();
  MosfetLevel3Instance instance = WIDE;
  instance.temp = 700.0;
  EXPECT_TRUE(REFUSED(card, instance)) << "PHI at 700 K not positive";

  // (T / TNOM)^1.5 is zero in double precision and KP divided by it is not finite.
  card = electricalCard();
  instance.temp = 1e-250;
  EXPECT_TRUE(REFUSED(card, instance)) << "KP at 1e-250 K not finite";

  // exp(gap / kT) at a TNOM of a millikelvin is not finite, and the junction current with it.
  card = electricalCard();
  card.phi = 1.2;
  card.tnom = 1e-3;
  EXPECT_TRUE(REFUSED(card, WIDE)) << "junction current from a TNOM of 1 mK not finite";

  card = electricalCard();
  instance.temp = 450.0;
  MosfetLevel3Device device;
  ASSERT_TRUE(MosfetLevel3::prepare(card, instance, device));
  EXPECT_NEAR(device.phi, 0.3993, 5e-5);
  EXPECT_TRUE(std::isfinite(MosfetLevel3::evaluate(1.0, 2.0, 0.0, 0.0, device).channel.id));
}

/**
 * @test A device is given out only when every quantity of it is a finite number: a card whose
 *       values pass each test by themselves and whose products do not is refused and the
 *       device left alone. Beside each refused card, one that differs in the one value is
 *       taken, and its currents and derivatives are finite.
 */
TEST(MosfetLevel3Test, PrepareRefusesADeviceWithAQuantityThatIsNotFinite) {
  const auto REFUSED = [](const MosfetLevel3Model& card, const MosfetLevel3Instance& instance) {
    MosfetLevel3Device device;
    device.beta = -1.0;
    const bool TAKEN = MosfetLevel3::prepare(card, instance, device);
    return !TAKEN && device.beta == -1.0;
  };
  const auto FINITE = [](const MosfetLevel3Model& card, const MosfetLevel3Instance& instance) {
    MosfetLevel3Device device;
    if (!MosfetLevel3::prepare(card, instance, device)) {
      return false;
    }
    const auto AT = MosfetLevel3::evaluate(1.0, 1.0, 0.0, 0.0, device);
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
  MosfetLevel3Model card = electricalCard();
  MosfetLevel3Instance instance = WIDE;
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

  // At 4.2 K the intrinsic concentration is zero in a double, and the surface potential
  // derived from NSUB over it is not finite. The same card at 27 degrees Celsius is a device.
  card = processCard();
  card.phi.reset();
  card.tnom = 4.2;
  instance = WIDE;
  instance.temp = 4.2;
  EXPECT_TRUE(REFUSED(card, instance)) << "PHI from NSUB at 4.2 K not finite";
  card.tnom = 300.15;
  EXPECT_TRUE(FINITE(card, WIDE)) << "the NSUB card at 300.15 K";
}

/**
 * @test At any temperature a card is refused or gives a device whose currents and
 *       derivatives are finite: TNOM and the device together from 4.2 K, where the
 *       temperature laws are far outside what they were fitted to, to 1e8 K, and one of
 *       the two at room temperature with the other at either end.
 */
TEST(MosfetLevel3Test, DeviceAtAnyTemperatureIsRefusedOrFinite) {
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
    for (MosfetLevel3Model model :
         {MosfetLevel3Model{}, electricalCard(), processCard(), shortNarrowWeakCard()}) {
      model.tnom = AT_T.nominal;
      MosfetLevel3Instance instance = WIDE;
      instance.temp = AT_T.device;
      MosfetLevel3Device device;
      device.beta = -1.0;
      if (!MosfetLevel3::prepare(model, instance, device)) {
        EXPECT_EQ(device.beta, -1.0)
            << AT_T.nominal << " K, " << AT_T.device << " K, card " << card;
      } else {
        for (const double GATE : {0.0, 1.0, 3.0}) {
          const auto AT = MosfetLevel3::evaluate(1.0, GATE, 0.0, 0.0, device);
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

/** @test Without body terms, doping or mobility modulation the model is the square law. */
TEST(MosfetLevel3Test, ReducesToTheSquareLawWithoutBodyTerms) {
  // KP W/L = 5e-4 A/V^2, VTO = 0.7 V, GAMMA = 0.
  const MosfetLevel3Device DEVICE = prepared(squareLawCard(), WIDE);

  // Linear, vgs = 2, vds = 0.5: id = beta (1.3 * 0.5 - 0.125), gm = beta * 0.5,
  // gds = beta (1.3 - 0.5).
  const auto LINEAR = MosfetLevel3::channel(2.0, 0.5, 0.0, DEVICE);
  expectNearRelative(LINEAR.id, 0.0002625, VALUE_TOL, "linear id");
  expectNearRelative(LINEAR.gm, 0.00025, VALUE_TOL, "linear gm");
  expectNearRelative(LINEAR.gds, 0.0004, VALUE_TOL, "linear gds");
  EXPECT_DOUBLE_EQ(LINEAR.gmbs, 0.0);
  expectNearRelative(LINEAR.vdsat, 1.3, VALUE_TOL, "vdsat = vgs - VTO");

  // Saturation, vgs = 2, vds = 3: id = beta * 1.3^2 / 2, gm = beta * 1.3, and no
  // output conductance, there being nothing to shorten the channel.
  const auto SATURATION = MosfetLevel3::channel(2.0, 3.0, 0.0, DEVICE);
  expectNearRelative(SATURATION.id, 0.0004225, VALUE_TOL, "saturation id");
  expectNearRelative(SATURATION.gm, 0.00065, VALUE_TOL, "saturation gm");
  EXPECT_DOUBLE_EQ(SATURATION.gds, 0.0);
}

/** @test THETA divides the gain by 1 + THETA (vgs - vth). */
TEST(MosfetLevel3Test, MobilityFallsWithTheGateDrive) {
  // The square-law card with THETA = 0.1 /V at vgs - VTO = 1.3 V: the gain is beta / 1.13.
  MosfetLevel3Model card = squareLawCard();
  card.theta = 0.1;
  const MosfetLevel3Device DEVICE = prepared(card, WIDE);

  // Linear, vds = 0.5: id = beta/1.13 (1.3 * 0.5 - 0.125), gds = beta/1.13 * 0.8,
  // gm = beta/1.13 * 0.5 - beta * 0.1/1.13^2 * (1.3 * 0.5 - 0.125).
  const auto LINEAR = MosfetLevel3::channel(2.0, 0.5, 0.0, DEVICE);
  expectNearRelative(LINEAR.id, 0.00023230088495575224, VALUE_TOL, "linear id");
  expectNearRelative(LINEAR.gm, 0.0002006813376145352, VALUE_TOL, "linear gm");
  expectNearRelative(LINEAR.gds, 0.0003539823008849558, VALUE_TOL, "linear gds");

  // Saturation, vds = 3: id = beta/1.13 * 1.3^2 / 2,
  // gm = beta * 1.3/1.13 - beta * 0.1/1.13^2 * 1.3^2 / 2.
  const auto SATURATION = MosfetLevel3::channel(2.0, 3.0, 0.0, DEVICE);
  expectNearRelative(SATURATION.id, 0.0003738938053097346, VALUE_TOL, "saturation id");
  expectNearRelative(SATURATION.gm, 0.0005421332915655103, VALUE_TOL, "saturation gm");
}

/** @test ETA lowers the threshold in proportion to the drain voltage. */
TEST(MosfetLevel3Test, DrainVoltageLowersTheThreshold) {
  // ETA = 0.08 at TOX = 20 nm and L = 1 um: the threshold falls by
  // ETA * 8.15e-22 / (Cox L^3) = 0.037762690 V per volt of drain voltage.
  MosfetLevel3Model card = squareLawCard();
  card.tox = 20e-9;
  card.eta = 0.08;
  const MosfetLevel3Device DEVICE = prepared(card, SHORT_WIDE);
  expectNearRelative(DEVICE.eta, 0.03776269033791945, VALUE_TOL, "eta");
  expectNearRelative(MosfetLevel3::channel(2.0, 0.5, 0.0, DEVICE).von,
                     0.7 - 0.5 * 0.03776269033791945, VALUE_TOL, "von at 0.5 V");
  expectNearRelative(MosfetLevel3::channel(2.0, 4.0, 0.0, DEVICE).von,
                     0.7 - 4.0 * 0.03776269033791945, VALUE_TOL, "von at 4 V");

  // In saturation the output conductance is then the gate's transconductance
  // times that fall: both are the current's slope in the threshold.
  const auto SATURATION = MosfetLevel3::channel(2.0, 4.0, 0.0, DEVICE);
  expectNearRelative(SATURATION.gds, SATURATION.gm * 0.03776269033791945, VALUE_TOL, "gds");
}

/** @test DELTA raises the threshold of a narrow channel in proportion to PHI - vbs. */
TEST(MosfetLevel3Test, NarrowChannelRaisesTheThreshold) {
  // DELTA = 1.5 at TOX = 20 nm on a channel W - 2 WD + XW = 1.75 um wide:
  // the threshold gains DELTA (pi/2) 11.7 eps0 / (Cox Weff) = 0.080783811 per volt of PHI - vbs.
  MosfetLevel3Model card = squareLawCard();
  card.tox = 20e-9;
  card.delta = 1.5;
  card.wd = 0.1e-6;
  card.xw = -0.05e-6;
  const MosfetLevel3Device DEVICE = prepared(card, {.w = 2e-6, .l = 2e-6});
  expectNearRelative(DEVICE.narrowOverW, 0.08078381109230896, VALUE_TOL, "narrow factor");
  expectNearRelative(MosfetLevel3::channel(2.0, 1.0, 0.0, DEVICE).von,
                     0.7 + 0.08078381109230896 * 0.6, VALUE_TOL, "von at vbs = 0");
  expectNearRelative(MosfetLevel3::channel(2.0, 1.0, -2.0, DEVICE).von,
                     0.7 + 0.08078381109230896 * 2.6, VALUE_TOL, "von at vbs = -2");
}

/** @test Without weak inversion a gate at or below the threshold cuts off. */
TEST(MosfetLevel3Test, CutsOffWithoutWeakInversion) {
  const MosfetLevel3Device DEVICE = prepared(electricalCard(), WIDE);
  for (const double VGS : {-1.0, 0.0, 0.5, 0.8}) {
    const auto AT = MosfetLevel3::channel(VGS, 2.0, 0.0, DEVICE);
    EXPECT_DOUBLE_EQ(AT.id, 0.0) << VGS;
    EXPECT_DOUBLE_EQ(AT.gm, 0.0) << VGS;
    EXPECT_DOUBLE_EQ(AT.gds, 0.0) << VGS;
    EXPECT_DOUBLE_EQ(AT.gmbs, 0.0) << VGS;
    EXPECT_DOUBLE_EQ(AT.vdsat, 0.0) << VGS;
    expectNearRelative(AT.von, 0.8, VALUE_TOL, "von");
  }
  EXPECT_GT(MosfetLevel3::channel(0.81, 2.0, 0.0, DEVICE).id, 0.0);
}

/** @test With no drain voltage there is no current, and the channel's conductance. */
TEST(MosfetLevel3Test, ZeroDrainVoltageGivesTheChannelConductance) {
  // The square-law card with NFS = 1e11 per cm^2 at the default TOX of 100 nm:
  //   slope = 1 + q NFS / Cox = 1.4639762, von = VTO + vt slope = 0.73786562 V.
  MosfetLevel3Model card = squareLawCard();
  card.nfs = 1e11;
  const MosfetLevel3Device DEVICE = prepared(card, WIDE);
  constexpr double VON = 0.7378656235318959;

  // Above turn-on: gds = beta (vgs - VTO) = 5e-4 * 1.3.
  const auto STRONG = MosfetLevel3::channel(2.0, 0.0, 0.0, DEVICE);
  EXPECT_DOUBLE_EQ(STRONG.id, 0.0);
  EXPECT_DOUBLE_EQ(STRONG.gm, 0.0);
  EXPECT_DOUBLE_EQ(STRONG.gmbs, 0.0);
  expectNearRelative(STRONG.gds, 6.5e-4, VALUE_TOL, "gds above turn-on");
  expectNearRelative(STRONG.von, VON, VALUE_TOL, "von");

  // 0.1 V below: gds = beta vt slope exp(-0.1 / (vt slope)).
  const auto WEAK = MosfetLevel3::channel(VON - 0.1, 0.0, 0.0, DEVICE);
  EXPECT_DOUBLE_EQ(WEAK.id, 0.0);
  expectNearRelative(WEAK.gds, 1.3498300124344339e-06, 1e-10, "gds below turn-on");

  // Without weak inversion there is none below the threshold.
  const MosfetLevel3Device ABRUPT = prepared(squareLawCard(), WIDE);
  EXPECT_DOUBLE_EQ(MosfetLevel3::channel(0.6, 0.0, 0.0, ABRUPT).gds, 0.0);
}

/** @test The current is continuous where the linear region meets saturation. */
TEST(MosfetLevel3Test, CurrentIsContinuousAtTheSaturationVoltage) {
  constexpr double EPS = 1e-9;
  for (const MosfetLevel3Device& device :
       {prepared(electricalCard(), WIDE), prepared(processCard(), WIDE),
        prepared(shortNarrowWeakCard(), SHORT), prepared(velocityCard(), SHORT_WIDE)}) {
    for (const double VGS : {1.2, 2.0, 4.0}) {
      for (const double VBS : {0.0, -1.5}) {
        const double VDSAT = MosfetLevel3::channel(VGS, 1.0, VBS, device).vdsat;
        ASSERT_GT(VDSAT, 0.0);
        const double BELOW = MosfetLevel3::channel(VGS, VDSAT - EPS, VBS, device).id;
        const double ABOVE = MosfetLevel3::channel(VGS, VDSAT + EPS, VBS, device).id;
        EXPECT_GT(ABOVE, 0.0);
        EXPECT_NEAR(BELOW, ABOVE, 1e-6 * ABOVE) << "vgs = " << VGS << ", vbs = " << VBS;
      }
    }
  }
}

/** @test With weak inversion the current is continuous in the gate voltage at turn-on. */
TEST(MosfetLevel3Test, CurrentIsContinuousAtTurnOn) {
  constexpr double EPS = 1e-9;
  for (const MosfetLevel3Device& device :
       {prepared(shortNarrowWeakCard(), SHORT), prepared(velocityCard(), SHORT_WIDE)}) {
    for (const double VBS : {0.0, -1.5}) {
      for (const double VDS : {0.01, 0.5, 5.0}) {
        const double VON = MosfetLevel3::channel(1.0, VDS, VBS, device).von;
        const double BELOW = MosfetLevel3::channel(VON - EPS, VDS, VBS, device).id;
        const double ABOVE = MosfetLevel3::channel(VON + EPS, VDS, VBS, device).id;
        EXPECT_GT(BELOW, 0.0);
        EXPECT_NEAR(BELOW, ABOVE, 1e-6 * ABOVE) << "vds = " << VDS << ", vbs = " << VBS;
      }
    }
  }
}

/**
 * @test Without channel-length modulation and below the velocity limit's
 *       saturation the derivatives are the current's slopes.
 */
TEST(MosfetLevel3Test, DerivativesAreTheSlopesOfTheCurrentWithoutChannelShortening) {
  struct Bias {
    double vgs;
    double vds;
    double vbs;
  };
  // Mobility modulation and static feedback on a card with no doping.
  MosfetLevel3Model feedback = electricalCard();
  feedback.tox = 20e-9;
  feedback.theta = 0.1;
  feedback.eta = 0.08;
  // A short channel and weak inversion on a doped card whose KAPPA is zero.
  MosfetLevel3Model shortChannel = processCard();
  shortChannel.xj = 0.25e-6;
  shortChannel.ld = 0.1e-6;
  shortChannel.nfs = 2e11;
  shortChannel.kappa = 0.0;
  for (const MosfetLevel3Device& device :
       {prepared(electricalCard(), WIDE), prepared(feedback, SHORT_WIDE),
        prepared(shortChannel, SHORT_WIDE)}) {
    for (const Bias& bias : {Bias{1.5, 0.2, -0.5}, Bias{3.0, 0.5, -2.0}, Bias{4.0, 1.0, -0.1},
                             Bias{1.5, 3.0, -0.5}, Bias{3.0, 5.0, -2.0}, Bias{2.0, 4.0, -1.0}}) {
      SCOPED_TRACE(testing::Message()
                   << "vgs = " << bias.vgs << ", vds = " << bias.vds << ", vbs = " << bias.vbs);
      const auto AT = MosfetLevel3::channel(bias.vgs, bias.vds, bias.vbs, device);
      ASSERT_GT(AT.id, 1e-6);
      expectNearRelative(AT.gm, slope(device, bias.vgs, bias.vds, bias.vbs, 0), 1e-6, "gm");
      expectNearRelative(AT.gds, slope(device, bias.vgs, bias.vds, bias.vbs, 1), 1e-6, "gds");
      expectNearRelative(AT.gmbs, slope(device, bias.vgs, bias.vds, bias.vbs, 2), 1e-6, "gmbs");
    }
  }
}

/* ----------------------------- Device ----------------------------- */

/** @test A channel with its drain below its source is the same channel with the ends exchanged. */
TEST(MosfetLevel3Test, EvaluateExchangesTheEndsOfAReversedChannel) {
  const MosfetLevel3Device DEVICE = prepared(processCard(), WIDE);

  // Drain 0.3 V, gate 2.5 V, source 1.8 V, bulk -0.4 V: the drain terminal is the lower end.
  const auto AT = MosfetLevel3::evaluate(0.3, 2.5, 1.8, -0.4, DEVICE);
  EXPECT_TRUE(AT.reversed);
  const auto SWAPPED = MosfetLevel3::channel(2.5 - 0.3, 1.8 - 0.3, -0.4 - 0.3, DEVICE);
  EXPECT_DOUBLE_EQ(AT.channel.id, SWAPPED.id);
  EXPECT_DOUBLE_EQ(AT.channel.gm, SWAPPED.gm);
  EXPECT_DOUBLE_EQ(AT.channel.gds, SWAPPED.gds);
  EXPECT_DOUBLE_EQ(AT.channel.gmbs, SWAPPED.gmbs);
  EXPECT_GT(AT.channel.id, 1e-5);
  // The channel's current leaves the drain terminal.
  EXPECT_DOUBLE_EQ(AT.drainCurrent(), -AT.channel.id - AT.ibd);

  // The same device with the two channel terminals exchanged carries the opposite current.
  const auto FORWARD = MosfetLevel3::evaluate(1.8, 2.5, 0.3, -0.4, DEVICE);
  EXPECT_FALSE(FORWARD.reversed);
  EXPECT_DOUBLE_EQ(FORWARD.channel.id, AT.channel.id);
  EXPECT_DOUBLE_EQ(FORWARD.drainCurrent(), FORWARD.channel.id - FORWARD.ibd);
}

/** @test A P-channel device is the N-channel one with every voltage and current reversed. */
TEST(MosfetLevel3Test, PChannelIsTheNChannelWithVoltagesReversed) {
  MosfetLevel3Model nCard = pChannelCard();
  nCard.pChannel = false;
  nCard.vto = 0.9;
  const MosfetLevel3Device N_DEVICE = prepared(nCard, WIDE);
  const MosfetLevel3Device P_DEVICE = prepared(pChannelCard(), WIDE);

  const auto N_AT = MosfetLevel3::evaluate(3.0, 2.0, 0.5, -1.0, N_DEVICE);
  const auto P_AT = MosfetLevel3::evaluate(-3.0, -2.0, -0.5, 1.0, P_DEVICE);
  EXPECT_GT(N_AT.channel.id, 1e-6);
  EXPECT_DOUBLE_EQ(P_AT.channel.id, N_AT.channel.id);
  EXPECT_DOUBLE_EQ(P_AT.channel.gm, N_AT.channel.gm);
  EXPECT_DOUBLE_EQ(P_AT.channel.gds, N_AT.channel.gds);
  EXPECT_DOUBLE_EQ(P_AT.channel.gmbs, N_AT.channel.gmbs);
  EXPECT_DOUBLE_EQ(P_AT.ibd, N_AT.ibd);
  EXPECT_DOUBLE_EQ(P_AT.drainCurrent(), -N_AT.drainCurrent());
}

/** @test Each bulk junction is a diode with gmin across it, its reverse current eased to IS. */
TEST(MosfetLevel3Test, BulkJunctionsAreDiodesWithGminAcross) {
  // IS = 1e-14 A, gmin = 1e-12 S, vt = 25.8649 mV.
  const MosfetLevel3Device DEVICE = prepared(electricalCard(), WIDE);

  // Drain 5 V above the bulk and source: the drain junction is 5 V reverse. Past
  // three thermal voltages i = -IS (1 + a) + gmin v and g = 3 IS a / v + gmin
  // with a = (3 vt / (e v))^3 = -1.8608e-7. The source junction has no voltage:
  // no current, g = IS/vt + gmin.
  const auto REVERSE = MosfetLevel3::evaluate(5.0, 0.0, 0.0, 0.0, DEVICE);
  expectNearRelative(REVERSE.ibd, -5.009999998139183e-12, VALUE_TOL, "ibd");
  expectNearRelative(REVERSE.gbd, 1.00000000111649e-12, VALUE_TOL, "gbd");
  EXPECT_DOUBLE_EQ(REVERSE.ibs, 0.0);
  expectNearRelative(REVERSE.gbs, 1.3866240899683828e-12, VALUE_TOL, "gbs");
  // No channel: the drain terminal carries what the junction takes from it.
  expectNearRelative(REVERSE.drainCurrent(), 5.009999998139183e-12, VALUE_TOL, "drain current");

  // Bulk 0.3 V above the source: i = IS (exp(v/vt) - 1) + gmin v, g = IS exp(v/vt)/vt + gmin.
  const auto FORWARD = MosfetLevel3::evaluate(5.0, 0.0, 0.0, 0.3, DEVICE);
  expectNearRelative(FORWARD.ibs, 1.0898753751253587e-09, 1e-10, "ibs");
  expectNearRelative(FORWARD.gbs, 4.212699541007007e-08, 1e-10, "gbs");

  // The two forms meet at three thermal voltages of reverse bias, in current
  // and in conductance: IS (exp(-3) - 1) = -9.5021293e-15 A, IS exp(-3)/vt = 1.9248880e-14 S.
  const double JOIN = -3.0 * VT;
  const auto INSIDE = MosfetLevel3::evaluate(0.0, 0.0, 0.0, JOIN + 1e-9, DEVICE, 0.0);
  const auto OUTSIDE = MosfetLevel3::evaluate(0.0, 0.0, 0.0, JOIN - 1e-9, DEVICE, 0.0);
  expectNearRelative(INSIDE.ibs, -9.50212931632136e-15, 1e-7, "ibs inside the join");
  expectNearRelative(OUTSIDE.ibs, -9.50212931632136e-15, 1e-7, "ibs outside the join");
  expectNearRelative(INSIDE.gbs, 1.9248879999919053e-14, 1e-6, "gbs inside the join");
  expectNearRelative(OUTSIDE.gbs, 1.9248879999919053e-14, 1e-6, "gbs outside the join");

  // A gmin of the caller's.
  const auto OTHER = MosfetLevel3::evaluate(5.0, 0.0, 0.0, 0.0, DEVICE, 1e-9);
  expectNearRelative(OTHER.ibd, -5.00000999999814e-09, VALUE_TOL, "ibd at gmin 1e-9");
}

/* ----------------------------- Stamping ----------------------------- */

/** @test The stamp is the device's linearization: exact where evaluated, first order around it. */
TEST(MosfetLevel3Test, StampIsTheLinearizationAtTheOperatingPoint) {
  struct Case {
    const char* name;
    MosfetLevel3Device device;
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
       {Case{"saturation", prepared(processCard(), WIDE), 4.0, 2.8, 0.8, 0.3},
        Case{"linear, forward bulk", prepared(processCard(), WIDE), 1.0, 3.8, 0.8, 1.2},
        Case{"reversed", prepared(shortNarrowWeakCard(), SHORT), 0.5, 3.0, 2.5, 0.1},
        Case{"weak inversion", prepared(shortNarrowWeakCard(), SHORT), 3.0, 1.3, 0.8, 0.8},
        Case{"P-channel", prepared(pChannelCard(), WIDE), 1.0, 2.0, 4.5, 4.8},
        Case{"P-channel reversed", prepared(pChannelCard(), WIDE), 4.0, 1.0, 2.0, 4.5}}) {
    SCOPED_TRACE(c.name);
    const auto AT = MosfetLevel3::evaluate(c.vd, c.vg, c.vs, c.vb, c.device);
    ASSERT_GT(AT.channel.id, 1e-9);
    const auto STAMP = [&](MnaSystem& mna) {
      MosfetLevel3::stamp(mna, terminalNet(0), terminalNet(1), terminalNet(2), terminalNet(3), c.vd,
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
TEST(MosfetLevel3Test, ResistorLoadedInverterFollowsNgspice) {
  struct Point {
    double vin;
    double vout;
  };

  // 5 V -- 10 kOhm -- drain (the output); the gate is the input; source and
  // bulk grounded; the process card, W = 10u, L = 2u. The output is ngspice's
  // operating point of the same netlist with its tolerances tightened (reltol
  // 1e-12, vntol 1e-14, abstol 1e-20). With the device off the output is 5 V
  // less the 5 pA its drain junction's gmin takes through the resistor.
  const MosfetLevel3Device DEVICE = prepared(processCard(), WIDE);
  constexpr double VDD = 5.0;
  constexpr double RD = 10e3;
  const std::array<Point, 8> CURVE = {{
      Point{0, 4.999999949900e+00},
      Point{0.5, 4.999184410648e+00},
      Point{0.9, 4.627158422306e+00},
      Point{1.2, 3.913374273994e+00},
      Point{1.5, 2.850558055946e+00},
      Point{2, 8.749894122960e-01},
      Point{3, 4.259546367848e-01},
      Point{5, 2.293624154681e-01},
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
      const auto AT = MosfetLevel3::evaluate(vOut, point.vin, 0.0, 0.0, DEVICE);
      MosfetLevel3::stamp(mna, OUTPUT, INPUT, GROUND, GROUND, vOut, point.vin, 0.0, 0.0, AT);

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
