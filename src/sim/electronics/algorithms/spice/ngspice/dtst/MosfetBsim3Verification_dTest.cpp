/**
 * @file MosfetBsim3Verification_dTest.cpp
 * @brief Development test holding MosfetBsim3 against ngspice's BSIM3v3.3
 *        device (LEVEL=8, VERSION=3.3.0), card by card over a grid of biases.
 *        Manual execution only.
 *
 * Each point is one ngspice operating point of a single transistor whose
 * drain, gate and bulk are held by sources, the source grounded, with
 * ngspice's convergence tolerances tightened. Compared at each point: the
 * channel current, its three derivatives, the threshold and saturation
 * voltages, the two junction currents and conductances, each as ngspice
 * reports it for the device, and the currents into the drain and bulk
 * terminals as ngspice's two sources carry them. ngspice does not report the
 * substrate current; the two terminal currents hold it, since the drain
 * carries it besides the channel's and the bulk collects it.
 *
 * Compared besides, for what the device stores: the charges of the gate,
 * bulk and drain terminals (channel, overlaps and junctions together), the
 * nine capacitances of the channel between its acting ends, and the two
 * junction capacitances.
 *
 * MosfetLevelVerification.hpp gives the grid and the tolerances.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/dtst/MosfetLevelVerification.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetSpiceCard.hpp"

#include <fmt/core.h>
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;
using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;
using sim::electronics::algorithms::spice::ngspice::verification::ABS_TOL;
using sim::electronics::algorithms::spice::ngspice::verification::Bias;
using sim::electronics::algorithms::spice::ngspice::verification::grid;
using sim::electronics::algorithms::spice::ngspice::verification::REL_TOL;
using sim::electronics::algorithms::spice::ngspice::verification::REPORT_FLOOR;
using sim::electronics::algorithms::spice::ngspice::verification::VOLTAGE_ABS_TOL;
using sim::electronics::algorithms::spice::ngspice::verification::VOLTAGE_REPORT_FLOOR;
using sim::electronics::algorithms::spice::ngspice::verification::Worst;
using sim::electronics::devices::nonlinear::MosfetBsim3;
using sim::electronics::devices::nonlinear::MosfetBsim3Device;
using sim::electronics::devices::nonlinear::MosfetBsim3Instance;
using sim::electronics::devices::nonlinear::MosfetBsim3Model;
using sim::electronics::devices::nonlinear::spiceCardText;

namespace {

/// The instance as the parameter list of an M line.
std::string instanceText(const MosfetBsim3Instance& instance) {
  const MosfetBsim3Instance DEFAULTS;
  std::string text =
      fmt::format("W={:.17g} L={:.17g} M={:.17g}", instance.w, instance.l, instance.m);
  const auto ADD = [&text, &instance, &DEFAULTS](const char* name,
                                                 double MosfetBsim3Instance::* field) {
    if (instance.*field != DEFAULTS.*field) {
      text += fmt::format(" {}={:.17g}", name, instance.*field);
    }
  };
  ADD("AD", &MosfetBsim3Instance::ad);
  ADD("AS", &MosfetBsim3Instance::as);
  ADD("PD", &MosfetBsim3Instance::pd);
  ADD("PS", &MosfetBsim3Instance::ps);
  ADD("DELVTO", &MosfetBsim3Instance::delvto);
  ADD("MULU0", &MosfetBsim3Instance::mulu0);
  return text;
}

/* ------------------------------ Comparison ------------------------------ */

/// Absolute agreement allowed besides the relative one for a charge (C) or a
/// capacitance (F) that is numerically zero, and the scale below which a
/// difference is not reported as a fraction: a hundredth of an attofarad.
constexpr double STORED_ABS_TOL = 1e-24;
constexpr double STORED_REPORT_FLOOR = 1e-20;

/// What ngspice reports for the device at one bias. The device's own
/// quantities are in the frame of an N-channel device; the two terminal
/// currents are those of the circuit.
struct Reference {
  double id;
  double gm;
  double gds;
  double gmbs;
  double vth;
  double vdsat;
  double ibd;
  double ibs;
  double gbd;
  double gbs;
  double intoDrain;
  double intoBulk;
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

/// ngspice's operating point of the one-transistor circuit at a bias.
bool ngspiceAt(NgspiceWrapper& ngspice, const MosfetBsim3Model& card, const std::string& parameters,
               const MosfetBsim3Instance& instance, const Bias& bias, Reference& reference) {
  const double SIGN = card.pChannel ? -1.0 : 1.0;
  const std::string NETLIST = fmt::format(
      "bsim3 comparison\n"
      "M1 d g 0 b NM {}\n"
      "Vd d 0 DC {:.17g}\n"
      "Vg g 0 DC {:.17g}\n"
      "Vb b 0 DC {:.17g}\n"
      ".model NM {} ({})\n"
      ".options temp={:.17g} reltol=1e-12 abstol=1e-20 vntol=1e-14\n"
      ".save all @m1[id] @m1[gm] @m1[gds] @m1[gmbs] @m1[vth] @m1[vdsat] @m1[ibd] @m1[ibs] "
      "@m1[gbd] @m1[gbs] @m1[qg] @m1[qb] @m1[qd] @m1[cgg] @m1[cgd] @m1[cgs] @m1[cdg] @m1[cdd] "
      "@m1[cds] @m1[cbg] @m1[cbd] @m1[cbs] @m1[capbd] @m1[capbs]\n"
      ".end\n",
      instanceText(instance), SIGN * bias.vds, SIGN * bias.vgs, SIGN * bias.vbs,
      card.pChannel ? "PMOS" : "NMOS", parameters, instance.temp - 273.15);

  ngspice.clear();
  if (ngspice.loadNetlistFromString(NETLIST) != NgspiceStatus::OK ||
      ngspice.runDcOperatingPoint() != NgspiceStatus::OK) {
    return false;
  }
  const auto READ = [&ngspice](const char* name, double& value) {
    return ngspice.getNodeVoltage(name, value) == NgspiceStatus::OK;
  };
  double throughVd = 0.0;
  double throughVb = 0.0;
  if (!(READ("@m1[id]", reference.id) && READ("@m1[gm]", reference.gm) &&
        READ("@m1[gds]", reference.gds) && READ("@m1[gmbs]", reference.gmbs) &&
        READ("@m1[vth]", reference.vth) && READ("@m1[vdsat]", reference.vdsat) &&
        READ("@m1[ibd]", reference.ibd) && READ("@m1[ibs]", reference.ibs) &&
        READ("@m1[gbd]", reference.gbd) && READ("@m1[gbs]", reference.gbs) &&
        READ("@m1[qg]", reference.qg) && READ("@m1[qb]", reference.qb) &&
        READ("@m1[qd]", reference.qd) && READ("@m1[cgg]", reference.cgg) &&
        READ("@m1[cgd]", reference.cgd) && READ("@m1[cgs]", reference.cgs) &&
        READ("@m1[cdg]", reference.cdg) && READ("@m1[cdd]", reference.cdd) &&
        READ("@m1[cds]", reference.cds) && READ("@m1[cbg]", reference.cbg) &&
        READ("@m1[cbd]", reference.cbd) && READ("@m1[cbs]", reference.cbs) &&
        READ("@m1[capbd]", reference.capbd) && READ("@m1[capbs]", reference.capbs) &&
        READ("vd#branch", throughVd) && READ("vb#branch", throughVb))) {
    return false;
  }
  // A source's branch current runs from its positive node through it: what
  // the device takes in at that node, negated.
  reference.intoDrain = -throughVd;
  reference.intoBulk = -throughVb;
  return true;
}

/// The file ngspice's BSIM3 device writes its parameter check to, in the working
/// directory, each time it loads a card.
constexpr const char* CHECK_LOG = "b3v33check.log";

/**
 * @brief A working directory made for one user and removed after it.
 *
 * Makes a directory of a name no other process has under the system's
 * temporary directory and makes it the working directory. On destruction
 * the working directory is the one it was before, and the check file and
 * the directory are removed: nothing is written into, or removed from, a
 * directory this did not make.
 */
class OwnWorkingDirectory {
public:
  OwnWorkingDirectory() {
    std::error_code error;
    before_ = std::filesystem::current_path(error);
    if (error) {
      return;
    }
    std::string name =
        (std::filesystem::temp_directory_path(error) / "apex_bsim3_check_XXXXXX").string();
    if (error || ::mkdtemp(name.data()) == nullptr) {
      return;
    }
    own_ = name;
    std::filesystem::current_path(own_, error);
    entered_ = !error;
  }
  OwnWorkingDirectory(const OwnWorkingDirectory&) = delete;
  OwnWorkingDirectory& operator=(const OwnWorkingDirectory&) = delete;
  ~OwnWorkingDirectory() {
    std::error_code error;
    if (entered_) {
      std::filesystem::current_path(before_, error);
    }
    if (!own_.empty()) {
      std::filesystem::remove(own_ / CHECK_LOG, error);
      std::filesystem::remove(own_, error);
    }
  }

  /// Whether the working directory is the one made here.
  [[nodiscard]] bool entered() const noexcept { return entered_; }

  /// The directory made here.
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return own_; }

private:
  std::filesystem::path before_;
  std::filesystem::path own_;
  bool entered_ = false;
};

/// Hold one card against ngspice over the grid, in a working directory of the
/// comparison's own, entered before ngspice can open its check file.
void compareCard(const MosfetBsim3Model& card, const MosfetBsim3Instance& instance) {
  ASSERT_TRUE(NgspiceWrapper::isLibngspiceAvailable()) << "libngspice not available";
  const OwnWorkingDirectory OWN;
  ASSERT_TRUE(OWN.entered()) << "no working directory of the comparison's own";
  NgspiceWrapper ngspice;
  const std::string PARAMETERS = spiceCardText(card);

  MosfetBsim3Device device;
  ASSERT_TRUE(MosfetBsim3::prepare(card, instance, device));
  const double SIGN = device.sign;

  Worst id;
  Worst derivatives;
  Worst voltages;
  Worst junctions;
  Worst terminals;
  Worst charges;
  Worst capacitances;
  int points = 0;
  int conducting = 0;
  int impact = 0;
  for (const Bias& bias : grid()) {
    SCOPED_TRACE(testing::Message()
                 << "vgs = " << bias.vgs << ", vds = " << bias.vds << ", vbs = " << bias.vbs);
    Reference reference{};
    ASSERT_TRUE(ngspiceAt(ngspice, card, PARAMETERS, instance, bias, reference))
        << "ngspice gave no answer";
    ++points;

    const auto OURS =
        MosfetBsim3::evaluate(SIGN * bias.vds, SIGN * bias.vgs, 0.0, SIGN * bias.vbs, device);
    if (OURS.channel.id > 1e-9) {
      ++conducting;
    }
    if (OURS.channel.isub > 1e-15) {
      ++impact;
    }

    const auto COMPARE = [](Worst& worst, double value, double expected, const char* what) {
      EXPECT_NEAR(value, expected, REL_TOL * std::abs(expected) + ABS_TOL) << what;
      worst.take(value, expected, REPORT_FLOOR);
    };
    const auto COMPARE_VOLTAGE = [](Worst& worst, double value, double expected, const char* what) {
      EXPECT_NEAR(value, expected, REL_TOL * std::abs(expected) + VOLTAGE_ABS_TOL) << what;
      worst.take(value, expected, VOLTAGE_REPORT_FLOOR);
    };
    COMPARE(id, OURS.channel.id, reference.id, "id");
    COMPARE(derivatives, OURS.channel.gm, reference.gm, "gm");
    COMPARE(derivatives, OURS.channel.gds, reference.gds, "gds");
    COMPARE(derivatives, OURS.channel.gmbs, reference.gmbs, "gmbs");
    COMPARE_VOLTAGE(voltages, OURS.channel.von, reference.vth, "vth");
    COMPARE_VOLTAGE(voltages, OURS.channel.vdsat, reference.vdsat, "vdsat");
    COMPARE(junctions, OURS.ibd, reference.ibd, "ibd");
    COMPARE(junctions, OURS.ibs, reference.ibs, "ibs");
    COMPARE(junctions, OURS.gbd, reference.gbd, "gbd");
    COMPARE(junctions, OURS.gbs, reference.gbs, "gbs");
    COMPARE(terminals, OURS.drainCurrent(), reference.intoDrain, "current into the drain");
    COMPARE(terminals, OURS.bulkCurrent(), reference.intoBulk, "current into the bulk");

    const auto STORED =
        MosfetBsim3::stored(SIGN * bias.vds, SIGN * bias.vgs, 0.0, SIGN * bias.vbs, device);
    const auto COMPARE_STORED = [](Worst& worst, double value, double expected, const char* what) {
      EXPECT_NEAR(value, expected, REL_TOL * std::abs(expected) + STORED_ABS_TOL) << what;
      worst.take(value, expected, STORED_REPORT_FLOOR);
    };
    const double M = device.m;
    COMPARE_STORED(charges, STORED.gate, reference.qg, "gate charge");
    COMPARE_STORED(charges, STORED.bulk, reference.qb, "bulk charge");
    COMPARE_STORED(charges, STORED.drain, reference.qd, "drain charge");
    COMPARE_STORED(capacitances, M * STORED.channel.cgg, reference.cgg, "cgg");
    COMPARE_STORED(capacitances, M * STORED.channel.cgd, reference.cgd, "cgd");
    COMPARE_STORED(capacitances, M * STORED.channel.cgs, reference.cgs, "cgs");
    COMPARE_STORED(capacitances, M * STORED.channel.cdg, reference.cdg, "cdg");
    COMPARE_STORED(capacitances, M * STORED.channel.cdd, reference.cdd, "cdd");
    COMPARE_STORED(capacitances, M * STORED.channel.cds, reference.cds, "cds");
    COMPARE_STORED(capacitances, M * STORED.channel.cbg, reference.cbg, "cbg");
    COMPARE_STORED(capacitances, M * STORED.channel.cbd, reference.cbd, "cbd");
    COMPARE_STORED(capacitances, M * STORED.channel.cbs, reference.cbs, "cbs");
    COMPARE_STORED(capacitances, STORED.capbd, reference.capbd, "capbd");
    COMPARE_STORED(capacitances, STORED.capbs, reference.capbs, "capbs");
  }

  fmt::print(".model NM {} ({})  {} at {:.2f} C\n", card.pChannel ? "PMOS" : "NMOS", PARAMETERS,
             instanceText(instance), instance.temp - 273.15);
  fmt::print("  {} points, {} above 1 nA, {} with a substrate current above 1 fA; worst relative "
             "difference: id {:.1e}, derivatives {:.1e}, voltages {:.1e}, junctions {:.1e}, "
             "terminal currents {:.1e}, charges {:.1e}, capacitances {:.1e}\n",
             points, conducting, impact, id.relative, derivatives.relative, voltages.relative,
             junctions.relative, terminals.relative, charges.relative, capacitances.relative);
}

/* --------------------------------- Cards -------------------------------- */

/// A short-channel card with every effect of the static model present. The
/// values are chosen to reach the model's branches; they are no process's.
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

constexpr MosfetBsim3Instance SHORT{.w = 1.0e-6, .l = 0.18e-6};

} // namespace

/* ------------------------------ The defaults ---------------------------- */

/** @test A card with nothing given, on the default 5 um square device. */
TEST(MosfetBsim3Verification, Defaults) { compareCard({}, {}); }

namespace {

/// What a file holds.
std::string bytesOf(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// A comparison that stops at its first check: a card with no oxide is no device.
void compareACardThatIsRefused() {
  MosfetBsim3Model card;
  card.tox = 0.0;
  compareCard(card, {});
}

} // namespace

/**
 * @test A comparison leaves the directory it is started in as it found it: a file there
 *       of the name ngspice writes keeps its bytes, nothing is added, and the working
 *       directory is that directory again, after a comparison that ran and after one
 *       that stopped at a failed check.
 */
TEST(MosfetBsim3Verification, ComparisonLeavesTheStartingDirectoryAlone) {
  const OwnWorkingDirectory START;
  ASSERT_TRUE(START.entered());
  const std::string KEPT = "a file of the caller's\n";
  {
    std::ofstream(START.path() / CHECK_LOG, std::ios::binary) << KEPT;
  }
  const auto HOLDS_THE_FILE_ALONE = [&START, &KEPT] {
    std::size_t entries = 0;
    for (const auto& entry : std::filesystem::directory_iterator(START.path())) {
      static_cast<void>(entry);
      ++entries;
    }
    return entries == 1 && bytesOf(START.path() / CHECK_LOG) == KEPT &&
           std::filesystem::equivalent(std::filesystem::current_path(), START.path());
  };
  ASSERT_TRUE(HOLDS_THE_FILE_ALONE());

  compareCard({}, {});
  EXPECT_TRUE(HOLDS_THE_FILE_ALONE()) << "after a comparison that ran";

  EXPECT_FATAL_FAILURE(compareACardThatIsRefused(), "prepare");
  EXPECT_TRUE(HOLDS_THE_FILE_ALONE()) << "after a comparison that stopped";
}

/** @test The defaults as a P-channel device, three in parallel. */
TEST(MosfetBsim3Verification, DefaultsPChannelInParallel) {
  MosfetBsim3Model card;
  card.pChannel = true;
  compareCard(card, {.w = 2.0e-6, .l = 0.8e-6, .m = 3.0});
}

/* ---------------------------- A complete card --------------------------- */

/** @test Every effect of the static model on a 0.18 um channel. */
TEST(MosfetBsim3Verification, ShortChannel) { compareCard(shortChannelCard(), SHORT); }

/** @test The same as a P-channel device. */
TEST(MosfetBsim3Verification, ShortChannelPChannel) {
  MosfetBsim3Model card = shortChannelCard();
  card.pChannel = true;
  card.vth0.value = -0.41;
  card.u0.value = 110.0;
  card.vsat = {9.0e4};
  compareCard(card, SHORT);
}

/** @test Mobility by the gate drive alone. */
TEST(MosfetBsim3Verification, MobilityModel2) {
  MosfetBsim3Model card = shortChannelCard();
  card.mobMod = 2;
  compareCard(card, SHORT);
}

/** @test Mobility with the body bias as a factor, UC left to its default. */
TEST(MosfetBsim3Verification, MobilityModel3) {
  MosfetBsim3Model card = shortChannelCard();
  card.mobMod = 3;
  card.uc.value.reset();
  compareCard(card, SHORT);
}

/* ------------------------- Derived parameters --------------------------- */

/** @test K1 and K2 from the doping profile: NCH, NSUB, XT and VBM. */
TEST(MosfetBsim3Verification, BodyCoefficientsFromTheProfile) {
  MosfetBsim3Model card;
  card.tox = 9.0e-9;
  card.nch.value = 1.2e17;
  card.nsub = {4.0e16};
  card.xt = {1.8e-7};
  card.vbm = {-4.0};
  card.vth0.value = 0.6;
  compareCard(card, {.w = 4.0e-6, .l = 0.5e-6});
}

/** @test The profile by GAMMA1, GAMMA2 and VBX; VFB given and not VTH0; TOXM. */
TEST(MosfetBsim3Verification, GammasAndFlatBand) {
  MosfetBsim3Model card;
  card.tox = 9.0e-9;
  card.toxm = 8.5e-9;
  card.gamma1.value = 0.55;
  card.gamma2.value = 0.35;
  card.vbx.value = -1.2;
  card.vfb.value = -0.9;
  compareCard(card, {.w = 4.0e-6, .l = 0.5e-6});
}

/** @test One of K1 and K2 given: the other takes its fixed value. */
TEST(MosfetBsim3Verification, OneBodyCoefficientGiven) {
  MosfetBsim3Model card;
  card.k1.value = 0.62;
  compareCard(card, {.w = 4.0e-6, .l = 0.5e-6});
  MosfetBsim3Model other;
  other.k2.value = -0.03;
  other.vth0.value = 0.55;
  compareCard(other, {.w = 4.0e-6, .l = 0.5e-6});
}

/** @test Dopings given per cubic metre, and a mobility given in m^2/V/s. */
TEST(MosfetBsim3Verification, DopingsPerCubicMetre) {
  MosfetBsim3Model card = shortChannelCard();
  card.nch.value = 2.35e23;
  card.ngate = {8.0e25};
  card.u0.value = 0.0262;
  compareCard(card, SHORT);
}

/* --------------------------- Size and binning --------------------------- */

/** @test Binning coefficients with sizes in micrometres. */
TEST(MosfetBsim3Verification, BinnedInMicrometres) {
  MosfetBsim3Model card = shortChannelCard();
  card.vth0.l = 0.01;
  card.vth0.w = -0.004;
  card.vth0.p = 0.001;
  card.k1.l = 0.006;
  card.u0.w = -3.0;
  card.vsat.p = 300.0;
  card.rdsw.p = 2.0;
  card.keta.l = 0.002;
  card.ua.w = 1.0e-11;
  card.nch.l = 1.0e15;
  compareCard(card, SHORT);
}

/** @test Binning coefficients with sizes in metres. */
TEST(MosfetBsim3Verification, BinnedInMetres) {
  MosfetBsim3Model card = shortChannelCard();
  card.binUnit = 2;
  card.vth0.l = 1.0e-8;
  card.vth0.w = -4.0e-9;
  card.vth0.p = 1.0e-15;
  card.u0.w = -3.0e-6;
  compareCard(card, SHORT);
}

/** @test Length and width offsets that depend on the drawn size. */
TEST(MosfetBsim3Verification, SizeDependentOffsets) {
  MosfetBsim3Model card = shortChannelCard();
  card.ll = 2.0e-15;
  card.lln = 0.9;
  card.lw = 1.0e-15;
  card.lwn = 1.1;
  card.lwl = 1.0e-22;
  card.wl = 1.5e-15;
  card.wln = 1.05;
  card.ww = 2.0e-15;
  card.wwn = 0.95;
  card.wwl = 1.0e-22;
  card.xl = -1.0e-8;
  card.xw = 2.0e-8;
  compareCard(card, SHORT);
}

/** @test A narrow device whose width reaches its floor under gate drive. */
TEST(MosfetBsim3Verification, NarrowAtTheWidthFloor) {
  MosfetBsim3Model card = shortChannelCard();
  card.dwg = {2.0e-8};
  card.k3 = {40.0};
  compareCard(card, {.w = 0.12e-6, .l = 0.18e-6});
}

/* ------------------------------ Temperature ----------------------------- */

/** @test 125 C. */
TEST(MosfetBsim3Verification, Hot) {
  MosfetBsim3Instance instance = SHORT;
  instance.temp = 273.15 + 125.0;
  compareCard(shortChannelCard(), instance);
}

/** @test -40 C, with temperature coefficients of the resistance and of UC. */
TEST(MosfetBsim3Verification, Cold) {
  MosfetBsim3Model card = shortChannelCard();
  card.prt = {40.0};
  card.uc1.value = -3.0e-11;
  card.kt1l = {1.0e-9};
  MosfetBsim3Instance instance = SHORT;
  instance.temp = 273.15 - 40.0;
  compareCard(card, instance);
}

/** @test Parameters measured at 25 C, the device at 60 C. */
TEST(MosfetBsim3Verification, OtherNominalTemperature) {
  MosfetBsim3Model card = shortChannelCard();
  card.tnom = 273.15 + 25.0;
  MosfetBsim3Instance instance = SHORT;
  instance.temp = 273.15 + 60.0;
  compareCard(card, instance);
}

/* --------------------------- Saturation forms --------------------------- */

/** @test Carriers kept below their limit by a positive A1. */
TEST(MosfetBsim3Verification, NonSaturationPositiveA1) {
  MosfetBsim3Model card = shortChannelCard();
  card.a1 = {0.15};
  card.a2 = {0.6};
  compareCard(card, SHORT);
}

/** @test The same by a negative A1. */
TEST(MosfetBsim3Verification, NonSaturationNegativeA1) {
  MosfetBsim3Model card = shortChannelCard();
  card.a1 = {-0.1};
  card.a2 = {0.8};
  compareCard(card, SHORT);
}

/**
 * @test The terms a card may leave out, all left out: no series resistance,
 *       gate depletion, narrow-channel roll-off, body factor of the bulk
 *       charge, drain hold on the output resistance, substrate current or
 *       its body effect, and A2 = 1.
 */
TEST(MosfetBsim3Verification, WithoutOptionalTerms) {
  MosfetBsim3Model card = shortChannelCard();
  card.pscbe2 = {0.0};
  card.ngate = {0.0};
  card.rdsw = {0.0};
  card.a2 = {1.0};
  card.alpha0 = {0.0};
  card.alpha1 = {0.0};
  card.dvt0w = {0.0};
  card.keta = {0.0};
  card.pdiblc1 = {0.0};
  card.pdiblc2 = {0.0};
  compareCard(card, SHORT);
}

/** @test No series resistance with A2 below one, and a zero impact ionization exponent. */
TEST(MosfetBsim3Verification, NoResistanceWithNonSaturation) {
  MosfetBsim3Model card = shortChannelCard();
  card.rdsw = {0.0};
  card.beta0 = {0.0};
  compareCard(card, SHORT);
}

/** @test A series resistance that the temperature coefficient makes negative. */
TEST(MosfetBsim3Verification, NegativeSeriesResistance) {
  MosfetBsim3Model card = shortChannelCard();
  card.rdsw = {5.0};
  card.prt = {40.0};
  MosfetBsim3Instance instance = SHORT;
  instance.temp = 273.15 - 40.0;
  compareCard(card, instance);
}

/** @test A gate that depletes from a positive gate voltage: biases on both sides of the onset. */
TEST(MosfetBsim3Verification, GateDepletionOnsetAboveZero) {
  MosfetBsim3Model card = shortChannelCard();
  card.vth0.value = 0.9;
  card.k1.value = 0.3;
  compareCard(card, SHORT);
}

/** @test Coefficients past the bounds where the model continues a term by a rational form. */
TEST(MosfetBsim3Verification, RationalContinuations) {
  MosfetBsim3Model card = shortChannelCard();
  card.dvt2 = {0.3};
  card.dvt2w = {0.3};
  card.etab = {0.05};
  card.keta = {0.4};
  card.prwb = {1.0};
  card.pdiblcb = {0.4};
  card.pvag = {-40.0};
  card.cdscb = {0.02};
  card.ua = {-9.0e-9};
  card.a0 = {-3.0};
  compareCard(card, SHORT);
}

/** @test The series resistance's gate bias term below -0.9, where it is continued. */
TEST(MosfetBsim3Verification, SeriesResistanceContinuation) {
  MosfetBsim3Model card = shortChannelCard();
  card.prwg = {-0.8};
  compareCard(card, SHORT);
}

/** @test A bulk charge factor that the gate drive takes below 0.1, where it is continued. */
TEST(MosfetBsim3Verification, BulkChargeContinuation) {
  MosfetBsim3Model card = shortChannelCard();
  card.ags = {5.0};
  compareCard(card, SHORT);
}

/** @test The body bias bound: -3 V from a strongly negative K2, and VBM when that is lower. */
TEST(MosfetBsim3Verification, BodyBiasBound) {
  MosfetBsim3Model card = shortChannelCard();
  card.k1.value = 0.4;
  card.k2.value = -0.15;
  compareCard(card, SHORT);
  card.vbm = {-5.0};
  compareCard(card, SHORT);
}

/** @test A doping profile whose VBX and VBM are written positive. */
TEST(MosfetBsim3Verification, ProfileWithPositiveBiases) {
  MosfetBsim3Model card;
  card.tox = 9.0e-9;
  card.gamma1.value = 0.55;
  card.gamma2.value = 0.35;
  card.vbx.value = 1.2;
  card.vbm = {4.0};
  compareCard(card, {.w = 4.0e-6, .l = 0.5e-6});
}

/* ------------------------------- Junctions ------------------------------ */

/**
 * @test Junctions by area and perimeter with a low straight-line current, at
 *       85 C, with the transistor's own threshold shift and mobility multiplier.
 */
TEST(MosfetBsim3Verification, JunctionsByAreaAndPerimeter) {
  MosfetBsim3Model card = shortChannelCard();
  card.js = 2.0e-3;
  card.jsw = 1.0e-9;
  card.nj = 1.2;
  card.xti = 2.5;
  card.ijth = 1.0e-6;
  MosfetBsim3Instance instance = SHORT;
  instance.ad = 0.5e-12;
  instance.as = 0.8e-12;
  instance.pd = 3.0e-6;
  instance.ps = 3.6e-6;
  instance.temp = 273.15 + 85.0;
  instance.delvto = 0.02;
  instance.mulu0 = 0.95;
  compareCard(card, instance);
}

/** @test The same junctions without the straight line. */
TEST(MosfetBsim3Verification, JunctionsWithoutCurrentLimit) {
  MosfetBsim3Model card = shortChannelCard();
  card.js = 2.0e-3;
  card.jsw = 1.0e-9;
  card.ijth = 0.0;
  MosfetBsim3Instance instance = SHORT;
  instance.ad = 0.5e-12;
  instance.as = 0.8e-12;
  instance.pd = 3.0e-6;
  instance.ps = 3.6e-6;
  compareCard(card, instance);
}

/** @test Junctions by perimeter alone. */
TEST(MosfetBsim3Verification, JunctionsByPerimeterAlone) {
  MosfetBsim3Model card = shortChannelCard();
  card.jsw = 2.0e-9;
  MosfetBsim3Instance instance = SHORT;
  instance.pd = 3.0e-6;
  instance.ps = 3.6e-6;
  compareCard(card, instance);
}

/** @test Negative saturation current densities: taken as none, the junctions are gmin alone. */
TEST(MosfetBsim3Verification, JunctionsWithoutSaturationCurrent) {
  MosfetBsim3Model card = shortChannelCard();
  card.js = -1.0e-4;
  card.jsw = -1.0e-10;
  MosfetBsim3Instance instance = SHORT;
  instance.ad = 0.5e-12;
  instance.as = 0.8e-12;
  instance.pd = 3.0e-6;
  instance.ps = 3.6e-6;
  compareCard(card, instance);
}

/* ------------------------------- The charge ----------------------------- */

/**
 * @test Overlaps given on the card, with a lightly doped region at each end
 *       that a negative gate-to-diffusion voltage depletes, each end its own,
 *       a fringe of the card's and a gate-bulk overlap.
 */
TEST(MosfetBsim3Verification, OverlapsWithLightlyDopedRegions) {
  MosfetBsim3Model card = shortChannelCard();
  card.cgso = 2.1e-10;
  card.cgdo = 2.6e-10;
  card.cgbo = 1.3e-10;
  card.cgsl = {1.2e-10, 2.0e-12, -1.0e-12, 3.0e-13};
  card.cgdl = {1.7e-10, -1.0e-12, 2.0e-12, 1.0e-13};
  card.ckappa = {0.45, 0.01, -0.01, 1.0e-3};
  card.cf.value = 9.0e-11;
  card.cf.l = 1.0e-12;
  compareCard(card, SHORT);
}

/** @test Overlaps left to the model: from the charge's length offset when the card gives one. */
TEST(MosfetBsim3Verification, OverlapsFromTheChargesLengthOffset) {
  MosfetBsim3Model card = shortChannelCard();
  card.dlc = 2.2e-8;
  card.dwc = 1.4e-8;
  card.cgsl = {0.6e-10};
  card.cgdl = {0.9e-10};
  compareCard(card, SHORT);
}

/**
 * @test The charge's own length and width: offsets that depend on the drawn
 *       size, apart from the current's.
 */
TEST(MosfetBsim3Verification, ChargeSizeOffsets) {
  MosfetBsim3Model card = shortChannelCard();
  card.lln = 0.9;
  card.lwn = 1.1;
  card.wln = 1.2;
  card.wwn = 0.8;
  card.dlc = 1.0e-8;
  card.llc = 2.0e-15;
  card.lwc = -1.0e-15;
  card.lwlc = 3.0e-22;
  card.dwc = -0.5e-8;
  card.wlc = 1.0e-15;
  card.wwc = 2.0e-14;
  card.wwlc = -2.0e-22;
  compareCard(card, SHORT);
}

/** @test The channel's charge divided evenly between drain and source. */
TEST(MosfetBsim3Verification, ChargeDividedEvenly) {
  MosfetBsim3Model card = shortChannelCard();
  card.xpart = 0.5;
  compareCard(card, SHORT);
}

/** @test The channel's charge all at the source in saturation. */
TEST(MosfetBsim3Verification, ChargeAtTheSourceInSaturation) {
  MosfetBsim3Model card = shortChannelCard();
  card.xpart = 1.0;
  compareCard(card, SHORT);
  card.pChannel = true;
  card.vth0.value = -0.41;
  compareCard(card, SHORT);
}

/** @test A negative XPART: the channel stores nothing; the overlaps and junctions do. */
TEST(MosfetBsim3Verification, NoChannelCharge) {
  MosfetBsim3Model card = shortChannelCard();
  card.xpart = -1.0;
  MosfetBsim3Instance instance = SHORT;
  instance.ad = 0.5e-12;
  instance.pd = 3.0e-6;
  compareCard(card, instance);
}

/**
 * @test The charge's turn-on, its depth and the surface potential's rise,
 *       each scaled with the size, and a bulk charge factor that rises at
 *       this length.
 */
TEST(MosfetBsim3Verification, ChargeTurnOnAndDepth) {
  MosfetBsim3Model card = shortChannelCard();
  card.noff = {1.8, 0.01, -0.01, 1.0e-3};
  card.voffcv = {-0.07, 1.0e-3, 2.0e-3, -1.0e-4};
  card.acde = {0.7, 0.01, 0.02, -1.0e-3};
  card.moin = {9.0, 0.1, -0.1, 0.01};
  card.clc = {2.0e-7, 1.0e-9, -1.0e-9, 1.0e-10};
  card.cle = {0.8, 0.01, 0.01, -1.0e-3};
  compareCard(card, SHORT);
}

/**
 * @test A flat-band voltage above zero, with a depth coefficient large enough
 *       to hold the depth's exponential at its upper bound; then a flat band
 *       of 2.6 V, which holds it at the lower bound as well where the gate
 *       is at the source's voltage.
 */
TEST(MosfetBsim3Verification, ChargeWithPositiveFlatBand) {
  MosfetBsim3Model card;
  card.vth0.value = 2.5;
  card.acde = {60.0};
  compareCard(card, {});
  card.pChannel = true;
  card.vth0.value = -2.5;
  compareCard(card, {});
  card.pChannel = false;
  card.vth0.value = 5.0;
  compareCard(card, {});
}

/** @test No first body coefficient: no depletion charge under the gate. */
TEST(MosfetBsim3Verification, ChargeWithoutBodyCoefficient) {
  MosfetBsim3Model card;
  card.k1.value = 0.0;
  card.k2.value = -0.01;
  compareCard(card, {});
  card.k1.value = -0.05;
  compareCard(card, {});
}

/**
 * @test Junction capacitances: bottom, sidewall and the sidewall along the
 *       gate, each with its own potential and grading, at 85 C with every
 *       temperature coefficient. The drain's perimeter is shorter than the
 *       channel is wide; the source's is longer.
 */
TEST(MosfetBsim3Verification, JunctionCapacitances) {
  MosfetBsim3Model card = shortChannelCard();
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
  MosfetBsim3Instance instance = SHORT;
  instance.ad = 0.5e-12;
  instance.as = 0.8e-12;
  instance.pd = 0.6e-6;
  instance.ps = 3.6e-6;
  instance.temp = 273.15 + 85.0;
  compareCard(card, instance);
  instance.m = 3.0;
  compareCard(card, instance);
}

/**
 * @test Temperature coefficients past their bounds: a capacitance that would
 *       go negative is none, and a built-in potential is held at 10 mV.
 */
TEST(MosfetBsim3Verification, JunctionCapacitancesAtTheirBounds) {
  MosfetBsim3Model card = shortChannelCard();
  card.tcj = -0.02;
  card.tcjswg = -0.03;
  card.tpbsw = 0.02;
  card.tpb = 0.016;
  MosfetBsim3Instance instance = SHORT;
  instance.ad = 0.5e-12;
  instance.as = 0.8e-12;
  instance.pd = 3.0e-6;
  instance.ps = 3.6e-6;
  instance.temp = 273.15 + 85.0;
  compareCard(card, instance);
}

/**
 * @test A bulk charge factor below 0.1 at no gate drive, from a negative A0:
 *       the charge takes it through the same continuation as the current's.
 */
TEST(MosfetBsim3Verification, BulkChargeFactorAtNoDriveContinuation) {
  MosfetBsim3Model card = shortChannelCard();
  card.a0 = {-6.0};
  compareCard(card, SHORT);
}
