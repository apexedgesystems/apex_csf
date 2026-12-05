/**
 * @file NgspiceWrapper_uTest.cpp
 * @brief Unit tests for NgspiceWrapper.
 *
 * The cases that need libngspice are those of the NgspiceWrapperTest fixture,
 * which skips them in a build without it.
 *
 * Notes:
 *  - Expected voltages follow from the circuits themselves: a divider of
 *    equal resistors, a capacitor charged through a resistor.
 *  - A failure is followed by a circuit that solves, so that a report which
 *    carried over to the next call would show.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"

#include <gtest/gtest.h>

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>

#include <fstream>
#include <string>
#include <vector>

#if APEX_HAS_LIBNGSPICE
#include <ngspice/sharedspice.h>
#include <unistd.h>
#endif

using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;
using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;

namespace {

/// A 10 V source across two equal resistors: "mid" is at 5 V and the source carries 5 mA.
const char* const DIVIDER = "divider\nV1 top 0 10\nR1 top mid 1k\nR2 mid 0 1k\n.end\n";

/// A 3 V source across 2k over 1k: "mid" is at 1 V.
const char* const OTHER_DIVIDER = "other divider\nV1 top 0 3\nR1 top mid 2k\nR2 mid 0 1k\n.end\n";

/// Two sources that hold one net at different voltages: the equations have no solution, and
/// ngspice gives up after each of its methods.
const char* const NO_SOLUTION = "source loop\nV1 mid 0 10\nV2 mid 0 5\nR1 mid 0 1k\n.end\n";

/// A switch, a diode and an inductor on a node without capacitance, at tolerances that leave
/// ngspice no step short enough when the switch turns on: it finds the operating point and
/// stops 1.7 ns into the transient.
const char* const STOPS_PARTWAY =
    "switch node\nVIN vin 0 12\nVG gate 0 PULSE(12 0 0 1e-08 1e-08 4.99e-06 1e-05)\n"
    "M1 sw gate vin vin PMOD W=1u L=1u\nD1 0 sw DMOD\nL1 sw mid 1e-4\nC1 mid 0 1e-5\n"
    "RL mid 0 6\n.model PMOD PMOS (LEVEL=1 VTO=-2 KP=1 LAMBDA=0 IS=0)\n"
    ".model DMOD D (IS=1e-9 N=1)\n.options reltol=1e-9 abstol=1e-14 vntol=1e-10 method=trap\n"
    ".end\n";

/// A current into a capacitor: there is no operating point, and ngspice's fallback of running
/// a transient returns the voltage the capacitor happens to have reached.
const char* const NEVER_AT_REST = "charging\nI1 0 mid 1m\nC1 mid 0 1n\n.end\n";

/// A source that steps from 0 to 1 V in a nanosecond into 1 kOhm and 1 nF: "out" follows
/// 1 - exp(-t / 1 us).
const char* const CHARGING_RC =
    "rc\nV1 in 0 PULSE(0 1 0 1n 1n 1 2)\nR1 in out 1k\nC1 out 0 1n\n.end\n";

/// Whether the build keeps freed memory for a sanitizer, which a measure of the process's
/// growth would count.
[[maybe_unused]] constexpr bool KEEPS_FREED_MEMORY =
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    true;
#else
    false;
#endif
#else
    false;
#endif

#if APEX_HAS_LIBNGSPICE
/// The resident memory of the process, from /proc/self/statm.
long residentKiB() {
  std::ifstream statm("/proc/self/statm");
  long size = 0;
  long resident = 0;
  statm >> size >> resident;
  return resident * (sysconf(_SC_PAGESIZE) / 1024);
}
#endif

/// Fixture of the cases that call into libngspice.
class NgspiceWrapperTest : public ::testing::Test {
protected:
  void SetUp() override {
    if (!NgspiceWrapper::isLibngspiceAvailable()) {
      GTEST_SKIP() << "libngspice not available";
    }
  }

  /// Load the divider and solve it, so that a later failure has results to hide behind.
  static void solveDivider(NgspiceWrapper& wrapper) {
    ASSERT_EQ(wrapper.loadNetlistFromString(DIVIDER), NgspiceStatus::OK);
    ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
    double mid = 0.0;
    ASSERT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::OK);
    ASSERT_NEAR(mid, 5.0, 1.0e-9);
  }

  /// A wrapper with nothing loaded: no analysis runs and nothing can be read.
  static void expectNothingLoaded(NgspiceWrapper& wrapper) {
    double mid = 0.0;
    std::vector<double> times;
    std::vector<double> volts;
    EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());
    EXPECT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::ERROR_NODE_NOT_FOUND);
    EXPECT_EQ(wrapper.getNodeWaveform("mid", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
    EXPECT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::ERROR_NOT_INITIALIZED);
    EXPECT_EQ(wrapper.runTransient(1.0e-6, 1.0e-7), NgspiceStatus::ERROR_NOT_INITIALIZED);
    EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());
  }

  /// A netlist that is refused after the divider was solved leaves nothing loaded, and the
  /// divider loads and solves again after it.
  static void expectRefused(const std::string& netlist) {
    NgspiceWrapper wrapper;
    solveDivider(wrapper);
    EXPECT_EQ(wrapper.loadNetlistFromString(netlist), NgspiceStatus::ERROR_NETLIST_LOAD_FAILED);
    expectNothingLoaded(wrapper);
    solveDivider(wrapper);
  }
};

} // namespace

/* ----------------------------- Default Construction ----------------------------- */

/** @test Gives nothing to read, for any name, before an analysis has run */
TEST(NgspiceWrapperDefaultTest, HasNothingToRead) {
  NgspiceWrapper wrapper;
  double voltage = -1.0;
  std::vector<double> times{-1.0};
  std::vector<double> volts{-1.0};
  EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());
  EXPECT_EQ(wrapper.getNodeVoltage("mid", voltage), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_EQ(wrapper.getNodeWaveform("mid", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  // A failed read leaves its outputs as they were.
  EXPECT_EQ(voltage, -1.0);
  EXPECT_EQ(times, std::vector<double>{-1.0});
  EXPECT_EQ(volts, std::vector<double>{-1.0});
}

/** @test Refuses an analysis with no netlist loaded, and says which of the two reasons */
TEST(NgspiceWrapperDefaultTest, RunsNoAnalysisWithoutANetlist) {
  NgspiceWrapper wrapper;
  const NgspiceStatus expected = NgspiceWrapper::isLibngspiceAvailable()
                                     ? NgspiceStatus::ERROR_NOT_INITIALIZED
                                     : NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
  EXPECT_EQ(wrapper.runDcOperatingPoint(), expected);
  EXPECT_EQ(wrapper.runTransient(1.0e-6, 1.0e-9), expected);
}

/* ----------------------------- NgspiceStatus Tests ----------------------------- */

/** @test toString covers every NgspiceStatus enumerator */
TEST(NgspiceStatusTest, ToString) {
  EXPECT_STREQ(toString(NgspiceStatus::OK), "OK");
  EXPECT_STREQ(toString(NgspiceStatus::ERROR_NOT_INITIALIZED), "ERROR_NOT_INITIALIZED");
  EXPECT_STREQ(toString(NgspiceStatus::ERROR_NETLIST_LOAD_FAILED), "ERROR_NETLIST_LOAD_FAILED");
  EXPECT_STREQ(toString(NgspiceStatus::ERROR_SIMULATION_FAILED), "ERROR_SIMULATION_FAILED");
  EXPECT_STREQ(toString(NgspiceStatus::ERROR_NODE_NOT_FOUND), "ERROR_NODE_NOT_FOUND");
  EXPECT_STREQ(toString(NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE),
               "ERROR_LIBNGSPICE_NOT_AVAILABLE");
}

/** @test Unknown status returns UNKNOWN string. */
TEST(NgspiceStatusTest, ToStringUnknown) {
  auto UNKNOWN_STATUS = static_cast<NgspiceStatus>(255);
  EXPECT_STREQ(toString(UNKNOWN_STATUS), "UNKNOWN");
}

/* ----------------------------- NgspiceWrapper Method Tests ----------------------------- */

/** @test isLibngspiceAvailable matches the APEX_HAS_LIBNGSPICE build define */
TEST(NgspiceWrapperDefaultTest, LibraryAvailability) {
  bool available = NgspiceWrapper::isLibngspiceAvailable();

#if APEX_HAS_LIBNGSPICE
  EXPECT_TRUE(available);
#else
  EXPECT_FALSE(available);
#endif
}

/** @test Reports every load as unavailable in a build without libngspice */
TEST(NgspiceWrapperDefaultTest, LoadsNothingWithoutTheLibrary) {
  if (NgspiceWrapper::isLibngspiceAvailable()) {
    GTEST_SKIP() << "libngspice is linked";
  }
  NgspiceWrapper wrapper;
  EXPECT_EQ(wrapper.loadNetlistFromString(DIVIDER), NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE);
  EXPECT_EQ(wrapper.loadNetlist("/nonexistent/path/circuit.sp"),
            NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE);
  EXPECT_EQ(wrapper.getVersion(), "libngspice not available");
}

/**
 * @test Returns the version the linked library reports: "ngspice-" and a number, the one in
 *       the library's package file where the build found that file
 */
TEST_F(NgspiceWrapperTest, VersionIsTheLinkedLibrarys) {
  NgspiceWrapper wrapper;
  const std::string version = wrapper.getVersion();
  const std::string prefix = "ngspice-";
  ASSERT_GT(version.size(), prefix.size());
  EXPECT_EQ(version.substr(0, prefix.size()), prefix);
  for (std::size_t i = prefix.size(); i < version.size(); ++i) {
    EXPECT_NE(std::isdigit(static_cast<unsigned char>(version[i])), 0) << version;
  }
  const std::string packageVersion = APEX_NGSPICE_PACKAGE_VERSION;
  if (!packageVersion.empty()) {
    EXPECT_EQ(version, prefix + packageVersion);
  }
  // Asking does not disturb a circuit or what was heard of it.
  solveDivider(wrapper);
  EXPECT_EQ(wrapper.getVersion(), version);
  EXPECT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
}

/**
 * @test Keeps nothing from one version query to the next: two thousand queries give the
 *       same answer and grow the process by less than 1 MiB
 *
 * libngspice keeps about 0.2 KiB of its own for each command it is given. A wrapper that
 * kept what the library printed for each query kept five times that, and took longer for
 * each query than for the one before.
 */
TEST_F(NgspiceWrapperTest, VersionQueriesDoNotAccumulate) {
#if APEX_HAS_LIBNGSPICE
  if (KEEPS_FREED_MEMORY) {
    GTEST_SKIP() << "a sanitizer keeps freed memory, which the measure would count";
  }
  NgspiceWrapper wrapper;
  const std::string version = wrapper.getVersion();
  const long before = residentKiB();
  ASSERT_GT(before, 0);
  for (int i = 0; i < 2000; ++i) {
    ASSERT_EQ(wrapper.getVersion(), version) << "query " << i;
  }
  EXPECT_LT(residentKiB() - before, 1024L);
#endif
}

/* ----------------------------- Netlist Loading ----------------------------- */

/** @test Fails to load a file that cannot be read, and drops the circuit loaded before it */
TEST_F(NgspiceWrapperTest, LoadMissingFileFails) {
  NgspiceWrapper wrapper;
  solveDivider(wrapper);
  EXPECT_EQ(wrapper.loadNetlist("/nonexistent/path/circuit.sp"),
            NgspiceStatus::ERROR_NETLIST_LOAD_FAILED);
  expectNothingLoaded(wrapper);
}

/** @test Loads a netlist from a file and solves it */
TEST_F(NgspiceWrapperTest, LoadFromFileSolves) {
  const std::string path = ::testing::TempDir() + "ngspice_wrapper_utest_divider.sp";
  {
    std::ofstream file(path);
    ASSERT_TRUE(file.is_open());
    file << OTHER_DIVIDER;
  }
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlist(path), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
  double mid = 0.0;
  ASSERT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::OK);
  EXPECT_NEAR(mid, 1.0, 1.0e-9);
}

/**
 * @test Refuses a netlist whose circuit holds no element: nothing, blank lines, a title, a
 *       title and cards, commands only, a subcircuit that is defined and not used, an element
 *       after the end, an included file with none, and a title that reads like a listed line
 *
 * libngspice takes the first two as nothing to do and would answer for the circuit before;
 * the others it takes, and crashes in the analysis.
 */
TEST_F(NgspiceWrapperTest, NetlistWithoutElementsIsNotLoaded) {
  const std::string included = ::testing::TempDir() + "ngspice_wrapper_utest_no_elements.sp";
  {
    std::ofstream file(included);
    ASSERT_TRUE(file.is_open());
    file << "* nothing here\n";
  }
  const std::vector<std::string> netlists = {
      "",
      "\n\n",
      "just a title\n",
      "just a title\n.end\n",
      "title and cards\n* a comment\n.option reltol=1e-4\n.model NMOD NMOS (LEVEL=1)\n.end\n",
      "commands only\n.control\nset noaskquit\n.endc\n.end\n",
      "definition only\n.subckt half a b\nR1 a b 1k\n.ends\n.end\n",
      "element after the end\n.end\nR1 a 0 1k\n",
      "includes a file without elements\n.include " + included + "\n.end\n",
      "7 : r1 a 0 1k\n.end\n"};
  for (const std::string& netlist : netlists) {
    SCOPED_TRACE(netlist);
    expectRefused(netlist);
  }
}

/**
 * @test Refuses a netlist libngspice reports an error for: no .end, an element it cannot
 *       parse, a model it does not have, a line that is no netlist line, a file it cannot
 *       include, a command on a device that is not there, a command it does not have
 *
 * After the last two of these the circuit is loaded with its elements, and the command
 * that was to change it has not run.
 */
TEST_F(NgspiceWrapperTest, UnreadableNetlistIsNotLoaded) {
  for (const char* netlist :
       {"no end card\nV1 top 0 10\nR1 top 0 1k\n",
        "bad element\nV1 in 0 1\nQQQ in out 1k\nR1 out 0 1k\n.end\n",
        "unknown model\nV1 in 0 1\nM1 out in 0 0 NOSUCH W=1u L=1u\nR1 out in 1k\n.end\n",
        "no netlist line\nthis is not a netlist line at all\nV1 a 0 1\nR1 a 0 1k\n.end\n",
        "missing include\n.include /nonexistent/path/parts.sp\nV1 a 0 1\nR1 a 0 1k\n.end\n",
        "command on a missing device\nV1 a 0 1\nR1 a mid 1k\nR2 mid 0 1k\n.control\n"
        "alter r9 = 2k\n.endc\n.end\n",
        "command ngspice does not have\nV1 a 0 1\nR1 a mid 1k\nR2 mid 0 1k\n.control\n"
        "nosuchcommand 1 2\n.endc\n.end\n"}) {
    SCOPED_TRACE(netlist);
    expectRefused(netlist);
  }
}

/**
 * @test Refuses a netlist libngspice read only in part: a resistor, capacitor or inductor
 *       line without a value, or an initial condition on a node that is not there, is left
 *       out with a warning, and the circuit that remains is not the one that was written
 */
TEST_F(NgspiceWrapperTest, NetlistReadInPartIsNotLoaded) {
  for (const char* netlist :
       {"resistor without a value\nV1 in 0 1\nR1 in mid\nR2 mid 0 1k\n.end\n",
        "capacitor without a value\nV1 in 0 1\nR1 in mid 1k\nC1 mid 0\n.end\n",
        "inductor without a value\nV1 in 0 1\nR1 in mid 1k\nL1 mid 0\n.end\n",
        "condition on a missing node\n.ic v(nosuch)=1\nV1 in 0 1\nR1 in mid 1k\nC1 mid 0 "
        "1n\n.end\n"}) {
    SCOPED_TRACE(netlist);
    expectRefused(netlist);
  }
}

/**
 * @test Loads the forms of netlist the check for an element must let through: indented lines
 *       and upper-case cards, elements after a control section and after a subcircuit
 *       definition, a subcircuit in use, and elements that come from an included file
 */
TEST_F(NgspiceWrapperTest, NetlistFormsThatLoad) {
  const std::string included = ::testing::TempDir() + "ngspice_wrapper_utest_included.sp";
  {
    std::ofstream file(included);
    ASSERT_TRUE(file.is_open());
    file << "V1 top 0 10\nR1 top mid 1k\nR2 mid 0 1k\n";
  }
  const std::vector<std::string> netlists = {
      "indented\n  V1 top 0 10\n\tR1 top mid 1k\n  R2 mid 0 1k\n  .END\n",
      "after commands\n.CONTROL\nset noaskquit\n.ENDC\nV1 top 0 10\nR1 top mid 1k\nR2 mid 0 "
      "1k\n.end\n",
      "after a definition\n.SUBCKT unused a b\nR1 a b 1k\n.ENDS\nV1 top 0 10\nR1 top mid 1k\n"
      "R2 mid 0 1k\n.end\n",
      "subcircuit in use\n.subckt half a b\nR1 a b 1k\n.ends\nV1 top 0 10\nX1 top mid half\n"
      "X2 mid 0 half\n.end\n",
      "included\n.include " + included + "\n.end\n",
      "included, short card\n.INC " + included + "\n.end\n",
      "continued\nV1 top 0\n+ 10\nR1 top mid 1k\nR2 mid 0 1k\n.end\n",
      "1 : the title reads like a listed line\nV1 top 0 10\nR1 top mid 1k\nR2 mid 0 1k\n.end\n"};
  for (const std::string& netlist : netlists) {
    SCOPED_TRACE(netlist);
    NgspiceWrapper wrapper;
    ASSERT_EQ(wrapper.loadNetlistFromString(netlist), NgspiceStatus::OK);
    ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
    double mid = 0.0;
    ASSERT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::OK);
    EXPECT_NEAR(mid, 5.0, 1.0e-9);
  }
}

/**
 * @test Loads a netlist of two thousand elements, a ladder of a thousand equal dividers, and
 *       solves its first node
 *
 * The check for an element reads libngspice's listing of the whole circuit.
 */
TEST_F(NgspiceWrapperTest, LongNetlistLoads) {
  constexpr int STAGES = 1000;
  std::string netlist = "ladder\nV1 n0 0 1\n";
  for (int i = 0; i < STAGES; ++i) {
    netlist += "RS" + std::to_string(i) + " n" + std::to_string(i) + " n" + std::to_string(i + 1) +
               " 1k\nRP" + std::to_string(i) + " n" + std::to_string(i + 1) + " 0 2k\n";
  }
  netlist += ".end\n";
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlistFromString(netlist), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
  // A long ladder of series 1k and shunt 2k looks like 2k from every node: each stage halves.
  double first = 0.0;
  double second = 0.0;
  ASSERT_EQ(wrapper.getNodeVoltage("n1", first), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.getNodeVoltage("n2", second), NgspiceStatus::OK);
  EXPECT_NEAR(first, 0.5, 1.0e-9);
  EXPECT_NEAR(second, 0.25, 1.0e-9);
  EXPECT_EQ(wrapper.getAllNodeVoltages().size(), static_cast<std::size_t>(STAGES) + 2U);
}

/** @test Drops the circuit before and its results at a load, before any analysis of the new one */
TEST_F(NgspiceWrapperTest, LoadReplacesTheCircuitAndItsResults) {
  NgspiceWrapper wrapper;
  solveDivider(wrapper);
  ASSERT_EQ(wrapper.loadNetlistFromString(OTHER_DIVIDER), NgspiceStatus::OK);
  double mid = 0.0;
  EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());
  EXPECT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::OK);
  EXPECT_NEAR(mid, 1.0, 1.0e-9);
}

/**
 * @test Gives the circuit to the wrapper that loaded last: another wrapper's analysis is
 *       refused, not run on a circuit that is not its own, and a wrapper that only comes and
 *       goes takes nothing away
 */
TEST_F(NgspiceWrapperTest, OnlyTheWrapperThatLoadedLastHasACircuit) {
  NgspiceWrapper first;
  solveDivider(first);
  {
    const NgspiceWrapper bystander;
    EXPECT_TRUE(bystander.getAllNodeVoltages().empty());
  }
  EXPECT_EQ(first.runDcOperatingPoint(), NgspiceStatus::OK);
  double mid = 0.0;
  {
    NgspiceWrapper second;
    ASSERT_EQ(second.loadNetlistFromString(OTHER_DIVIDER), NgspiceStatus::OK);
    EXPECT_EQ(first.runDcOperatingPoint(), NgspiceStatus::ERROR_NOT_INITIALIZED);
    EXPECT_EQ(first.runTransient(1.0e-6, 1.0e-7), NgspiceStatus::ERROR_NOT_INITIALIZED);
    ASSERT_EQ(second.runDcOperatingPoint(), NgspiceStatus::OK);
    ASSERT_EQ(second.getNodeVoltage("mid", mid), NgspiceStatus::OK);
    EXPECT_NEAR(mid, 1.0, 1.0e-9);
    // Clearing the wrapper that lost the circuit leaves the other's alone.
    first.clear();
    EXPECT_EQ(second.runDcOperatingPoint(), NgspiceStatus::OK);
  }
  // The second took its circuit with it.
  EXPECT_EQ(first.runDcOperatingPoint(), NgspiceStatus::ERROR_NOT_INITIALIZED);
  solveDivider(first);
}

/**
 * @test An analysis refused because another wrapper has the circuit leaves the results of
 *       the analysis before it unreadable, as any failed analysis does, whichever of the
 *       two analyses is asked for
 *
 * Until it asks for an analysis the wrapper that lost its circuit still reads what it
 * solved.
 */
TEST_F(NgspiceWrapperTest, RefusedAnalysisDropsTheResultsBeforeIt) {
  for (const bool transient : {false, true}) {
    SCOPED_TRACE(transient);
    NgspiceWrapper first;
    ASSERT_EQ(first.loadNetlistFromString(CHARGING_RC), NgspiceStatus::OK);
    ASSERT_EQ(first.runTransient(1.0e-6, 1.0e-8), NgspiceStatus::OK);
    std::vector<double> times;
    std::vector<double> volts;
    double out = 0.0;

    NgspiceWrapper second;
    ASSERT_EQ(second.loadNetlistFromString(OTHER_DIVIDER), NgspiceStatus::OK);
    EXPECT_EQ(first.getNodeWaveform("out", times, volts), NgspiceStatus::OK);
    EXPECT_EQ(first.getNodeVoltage("out", out), NgspiceStatus::OK);

    EXPECT_EQ(transient ? first.runTransient(1.0e-6, 1.0e-8) : first.runDcOperatingPoint(),
              NgspiceStatus::ERROR_NOT_INITIALIZED);
    EXPECT_EQ(first.getNodeWaveform("out", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
    EXPECT_EQ(first.getNodeVoltage("out", out), NgspiceStatus::ERROR_NODE_NOT_FOUND);
    EXPECT_TRUE(first.getAllNodeVoltages().empty());
  }
}

/* ----------------------------- Simulation ----------------------------- */

/**
 * @test Solves an operating point and gives its node voltages under ngspice's lower-case
 *       names, with the source's current as "<source>#branch"
 */
TEST_F(NgspiceWrapperTest, SolvedOperatingPointGivesItsVoltages) {
  NgspiceWrapper wrapper;
  ASSERT_EQ(
      wrapper.loadNetlistFromString("divider\nV1 TOP 0 10\nR1 TOP Mid 1k\nR2 Mid 0 1k\n.end\n"),
      NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
  double value = 0.0;
  ASSERT_EQ(wrapper.getNodeVoltage("mid", value), NgspiceStatus::OK);
  EXPECT_NEAR(value, 5.0, 1.0e-9);
  ASSERT_EQ(wrapper.getNodeVoltage("top", value), NgspiceStatus::OK);
  EXPECT_NEAR(value, 10.0, 1.0e-9);
  ASSERT_EQ(wrapper.getNodeVoltage("v1#branch", value), NgspiceStatus::OK);
  EXPECT_NEAR(value, -5.0e-3, 1.0e-12);
  EXPECT_EQ(wrapper.getNodeVoltage("Mid", value), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_EQ(wrapper.getAllNodeVoltages().size(), 3U);
  // An operating point has no waveform.
  std::vector<double> times;
  std::vector<double> volts;
  EXPECT_EQ(wrapper.getNodeWaveform("mid", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
}

/**
 * @test An operating point ngspice abandons is reported as failed and leaves no voltage to
 * read, not the circuit before's either, and the report does not carry over to the next
 * circuit.
 */
TEST_F(NgspiceWrapperTest, AbandonedOperatingPointIsReported) {
  NgspiceWrapper wrapper;
  solveDivider(wrapper);

  ASSERT_EQ(wrapper.loadNetlistFromString(NO_SOLUTION), NgspiceStatus::OK);
  EXPECT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::ERROR_SIMULATION_FAILED);
  double mid = 0.0;
  EXPECT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());

  solveDivider(wrapper);
}

/**
 * @test An operating point ngspice abandons with its transient fallback switched off is
 *       reported as failed too, and leaves no voltage to read
 *
 * With the fallback on, the source loop is also caught by it. A control section can switch
 * it off, for the process: the case runs in a child process, which ends with status 0 if
 * every status in it was the expected one.
 */
TEST_F(NgspiceWrapperTest, AbandonedOperatingPointWithoutTheFallbackIsReported) {
  const auto loadAndSolve = [] {
    int wrong = 0;
    NgspiceWrapper wrapper;
    double mid = 0.0;
    wrong +=
        static_cast<int>(wrapper.loadNetlistFromString(
                             "source loop\nV1 mid 0 10\nV2 mid 0 5\nR1 mid 0 1k\n"
                             ".control\noptran 1 1 1 0 0 0\n.endc\n.end\n") != NgspiceStatus::OK);
    wrong +=
        static_cast<int>(wrapper.runDcOperatingPoint() != NgspiceStatus::ERROR_SIMULATION_FAILED);
    wrong +=
        static_cast<int>(wrapper.getNodeVoltage("mid", mid) != NgspiceStatus::ERROR_NODE_NOT_FOUND);
    wrong += static_cast<int>(!wrapper.getAllNodeVoltages().empty());
    return wrong;
  };
  EXPECT_EXIT(std::_Exit(loadAndSolve()), ::testing::ExitedWithCode(0), "");
}

/**
 * @test An operating point that fails after one that solved, on the same circuit's wrapper,
 * leaves none of the solved one's voltages to read.
 */
TEST_F(NgspiceWrapperTest, FailedAnalysisDropsTheResultsBeforeIt) {
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlistFromString(CHARGING_RC), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runTransient(1.0e-6, 1.0e-8), NgspiceStatus::OK);
  std::vector<double> times;
  std::vector<double> volts;
  ASSERT_EQ(wrapper.getNodeWaveform("out", times, volts), NgspiceStatus::OK);

  // A time ngspice refuses: the same circuit, an analysis that does not run.
  EXPECT_EQ(wrapper.runTransient(1.0e-6, 0.0), NgspiceStatus::ERROR_SIMULATION_FAILED);
  double out = 0.0;
  EXPECT_EQ(wrapper.getNodeWaveform("out", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_EQ(wrapper.getNodeVoltage("out", out), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());

  // An operating point after a transient leaves the transient's waveform behind too.
  ASSERT_EQ(wrapper.runTransient(1.0e-6, 1.0e-8), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
  EXPECT_EQ(wrapper.getNodeWaveform("out", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  ASSERT_EQ(wrapper.getNodeVoltage("out", out), NgspiceStatus::OK);
  EXPECT_NEAR(out, 0.0, 1.0e-9);
}

/**
 * @test Where no iteration finds an operating point and ngspice takes the end of a transient
 * run for one, the analysis is reported as failed and leaves no voltage to read, as an
 * operating point and as the start of a transient analysis.
 */
TEST_F(NgspiceWrapperTest, TransientFallbackIsNotAnOperatingPoint) {
  NgspiceWrapper wrapper;
  double mid = 0.0;
  ASSERT_EQ(wrapper.loadNetlistFromString(NEVER_AT_REST), NgspiceStatus::OK);
  EXPECT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::ERROR_SIMULATION_FAILED);
  EXPECT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::ERROR_NODE_NOT_FOUND);

  ASSERT_EQ(wrapper.loadNetlistFromString(NEVER_AT_REST), NgspiceStatus::OK);
  EXPECT_EQ(wrapper.runTransient(1.0e-6, 1.0e-7), NgspiceStatus::ERROR_SIMULATION_FAILED);
  EXPECT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::ERROR_NODE_NOT_FOUND);

  solveDivider(wrapper);
}

/**
 * @test Solves a transient to its stop time: times that only increase, a capacitor charging
 *       through a resistor as 1 - exp(-t / RC), and the node voltages of the last time point
 */
TEST_F(NgspiceWrapperTest, TransientGivesTheWaveform) {
  constexpr double TAU = 1.0e-6;
  constexpr double STOP = 5.0e-6;
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlistFromString(CHARGING_RC), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runTransient(STOP, 1.0e-8), NgspiceStatus::OK);

  std::vector<double> times;
  std::vector<double> volts;
  ASSERT_EQ(wrapper.getNodeWaveform("out", times, volts), NgspiceStatus::OK);
  ASSERT_EQ(times.size(), volts.size());
  ASSERT_GT(times.size(), 100U);
  EXPECT_EQ(times.front(), 0.0);
  EXPECT_NEAR(times.back(), STOP, 1.0e-12);
  for (std::size_t i = 1; i < times.size(); ++i) {
    ASSERT_GT(times[i], times[i - 1]) << "at point " << i;
  }
  // The source takes a nanosecond to rise, which moves the curve by half of one.
  for (std::size_t i = 0; i < times.size(); ++i) {
    EXPECT_NEAR(volts[i], 1.0 - std::exp(-times[i] / TAU), 2.0e-3) << "at t = " << times[i];
  }

  double last = 0.0;
  ASSERT_EQ(wrapper.getNodeVoltage("out", last), NgspiceStatus::OK);
  EXPECT_EQ(last, volts.back());
  ASSERT_EQ(wrapper.getNodeVoltage("time", last), NgspiceStatus::OK);
  EXPECT_EQ(last, times.back());
  EXPECT_EQ(wrapper.getNodeWaveform("nosuch", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
}

/**
 * @test A transient analysis ngspice completes gives the waveform to its stop time. One it
 * abandons partway is reported as failed and leaves no waveform or voltage to read, not the
 * circuit before's either, and the report does not carry over to the next circuit.
 */
TEST_F(NgspiceWrapperTest, AbandonedTransientIsReported) {
  NgspiceWrapper wrapper;
  std::vector<double> times;
  std::vector<double> volts;
  ASSERT_EQ(wrapper.loadNetlistFromString(DIVIDER), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runTransient(1.0e-6, 1.0e-7), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.getNodeWaveform("mid", times, volts), NgspiceStatus::OK);
  ASSERT_FALSE(times.empty());
  EXPECT_NEAR(times.back(), 1.0e-6, 1.0e-12);
  EXPECT_NEAR(volts.back(), 5.0, 1.0e-9);

  double mid = 0.0;
  ASSERT_EQ(wrapper.loadNetlistFromString(STOPS_PARTWAY), NgspiceStatus::OK);
  EXPECT_EQ(wrapper.runTransient(1.0e-6, 1.0e-9), NgspiceStatus::ERROR_SIMULATION_FAILED);
  EXPECT_EQ(wrapper.getNodeWaveform("mid", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::ERROR_NODE_NOT_FOUND);

  ASSERT_EQ(wrapper.loadNetlistFromString(DIVIDER), NgspiceStatus::OK);
  EXPECT_EQ(wrapper.runTransient(1.0e-6, 1.0e-7), NgspiceStatus::OK);
}

/**
 * @test A transient that a breakpoint of the netlist's control section pauses before its
 *       stop time is reported as failed and leaves no part of the waveform to read, and
 *       the next circuit runs to its end
 */
TEST_F(NgspiceWrapperTest, PausedTransientIsReported) {
  NgspiceWrapper wrapper;
  solveDivider(wrapper);
  ASSERT_EQ(wrapper.loadNetlistFromString("paused\nV1 top 0 10\nR1 top mid 1k\nR2 mid 0 1k\n"
                                          ".control\nstop when time = 2e-7\n.endc\n.end\n"),
            NgspiceStatus::OK);
  EXPECT_EQ(wrapper.runTransient(1.0e-6, 1.0e-8), NgspiceStatus::ERROR_SIMULATION_FAILED);
  std::vector<double> times;
  std::vector<double> volts;
  double mid = 0.0;
  EXPECT_EQ(wrapper.getNodeWaveform("mid", times, volts), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_EQ(wrapper.getNodeVoltage("mid", mid), NgspiceStatus::ERROR_NODE_NOT_FOUND);
  EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());

  ASSERT_EQ(wrapper.loadNetlistFromString(DIVIDER), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runTransient(1.0e-6, 1.0e-8), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.getNodeWaveform("mid", times, volts), NgspiceStatus::OK);
  ASSERT_FALSE(times.empty());
  EXPECT_NEAR(times.back(), 1.0e-6, 1.0e-18);
}

/**
 * @test A transient ends at the stop time it was asked for to the last digits, for times
 *       that six digits do not hold, with a value of every vector at every time
 */
TEST_F(NgspiceWrapperTest, TransientEndsAtTheStopTimeAskedFor) {
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlistFromString(CHARGING_RC), NgspiceStatus::OK);
  for (const double stop : {1.2345678901234567e-6, 3.3333333333333335e-7, 1.0e-6 / 3.0}) {
    SCOPED_TRACE(stop);
    ASSERT_EQ(wrapper.runTransient(stop, 1.0e-8), NgspiceStatus::OK);
    std::vector<double> times;
    std::vector<double> volts;
    ASSERT_EQ(wrapper.getNodeWaveform("out", times, volts), NgspiceStatus::OK);
    ASSERT_FALSE(times.empty());
    EXPECT_NEAR(times.back(), stop, 1.0e-12 * stop);
    EXPECT_EQ(volts.size(), times.size());
    ASSERT_EQ(wrapper.getNodeWaveform("in", times, volts), NgspiceStatus::OK);
    EXPECT_EQ(volts.size(), times.size());
  }
}

/**
 * @test A transient asked for with a stop time or a step that is zero, negative or not a
 * number is reported as failed, and the circuit solves after it.
 */
TEST_F(NgspiceWrapperTest, TransientWithoutASpanIsReported) {
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlistFromString(DIVIDER), NgspiceStatus::OK);
  struct Span {
    double stop;
    double step;
  };
  for (const Span span : {Span{0.0, 1.0e-7}, Span{1.0e-6, 0.0}, Span{-1.0e-6, 1.0e-7},
                          Span{1.0e-6, -1.0e-7}, Span{std::nan(""), 1.0e-7}}) {
    SCOPED_TRACE(span.stop);
    SCOPED_TRACE(span.step);
    EXPECT_EQ(wrapper.runTransient(span.stop, span.step), NgspiceStatus::ERROR_SIMULATION_FAILED);
    EXPECT_TRUE(wrapper.getAllNodeVoltages().empty());
  }
  EXPECT_EQ(wrapper.runTransient(1.0e-6, 1.0e-7), NgspiceStatus::OK);
}

/**
 * @test Stops giving libngspice netlists once it has exited, on a netlist whose commands tell
 *       it to quit and on one with an error it does not recover from: that load fails, later
 *       loads report the library as unavailable, and nothing crashes
 *
 * libngspice cannot be used again in a process after its exit, so each case runs in a child
 * process, which ends with status 0 if every status in it was the expected one.
 */
TEST_F(NgspiceWrapperTest, NetlistThatEndsTheLibrarysUse) {
  const auto loadAndGoOn = [](const char* netlist) {
    int wrong = 0;
    NgspiceWrapper wrapper;
    double mid = 0.0;
    wrong += static_cast<int>(wrapper.loadNetlistFromString(DIVIDER) != NgspiceStatus::OK);
    wrong += static_cast<int>(wrapper.runDcOperatingPoint() != NgspiceStatus::OK);
    wrong += static_cast<int>(wrapper.loadNetlistFromString(netlist) !=
                              NgspiceStatus::ERROR_NETLIST_LOAD_FAILED);
    wrong +=
        static_cast<int>(wrapper.runDcOperatingPoint() != NgspiceStatus::ERROR_NOT_INITIALIZED);
    wrong +=
        static_cast<int>(wrapper.getNodeVoltage("mid", mid) != NgspiceStatus::ERROR_NODE_NOT_FOUND);
    wrong += static_cast<int>(wrapper.loadNetlistFromString(DIVIDER) !=
                              NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE);
    wrong +=
        static_cast<int>(wrapper.runDcOperatingPoint() != NgspiceStatus::ERROR_NOT_INITIALIZED);
    wrapper.clear();
    wrong += static_cast<int>(wrapper.getVersion().rfind("ngspice-", 0) != 0);
    {
      NgspiceWrapper another;
      wrong += static_cast<int>(another.loadNetlistFromString(DIVIDER) !=
                                NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE);
    }
    return wrong;
  };
  EXPECT_EXIT(std::_Exit(loadAndGoOn("quits\nV1 a 0 1\nR1 a 0 1k\n.control\nquit\n.endc\n.end\n")),
              ::testing::ExitedWithCode(0), "");
  EXPECT_EXIT(std::_Exit(loadAndGoOn("undefined parameter\nV1 a 0 1\nR1 a 0 {nosuch}\n.end\n")),
              ::testing::ExitedWithCode(0), "");
}

/* ----------------------------- What libngspice Is Left Holding ----------------------------- */

/** @test Leaves libngspice one plot of results however many analyses have run */
TEST_F(NgspiceWrapperTest, EarlierAnalysesLeaveNoPlotBehind) {
#if APEX_HAS_LIBNGSPICE
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlistFromString(CHARGING_RC), NgspiceStatus::OK);
  for (int i = 0; i < 5; ++i) {
    ASSERT_EQ(wrapper.runDcOperatingPoint(), NgspiceStatus::OK);
    ASSERT_EQ(wrapper.runTransient(1.0e-6, 1.0e-8), NgspiceStatus::OK);
  }
  std::size_t plots = 0;
  for (char** plot = ngSpice_AllPlots(); plot != nullptr && *plot != nullptr; ++plot) {
    ++plots;
  }
  // The plot of ngspice's constants, and the last analysis's.
  EXPECT_EQ(plots, 2U);
#endif
}

/**
 * @test Keeps no memory for a wrapper that is gone or a circuit that was replaced: two
 *       thousand wrappers, each loading and solving a netlist, grow the process by less
 *       than 8 MiB
 *
 * libngspice keeps about a kibibyte of its own for each. A wrapper that initialized the
 * library again would keep over 200 MiB here, and one that left its circuit loaded 40 MiB.
 */
TEST_F(NgspiceWrapperTest, WrappersAndLoadsDoNotAccumulate) {
#if APEX_HAS_LIBNGSPICE
  if (KEEPS_FREED_MEMORY) {
    GTEST_SKIP() << "a sanitizer keeps freed memory, which the measure would count";
  }
  {
    NgspiceWrapper first;
    solveDivider(first);
  }
  const long before = residentKiB();
  ASSERT_GT(before, 0);
  for (int i = 0; i < 2000; ++i) {
    NgspiceWrapper wrapper;
    solveDivider(wrapper);
  }
  EXPECT_LT(residentKiB() - before, 8L * 1024L);
#endif
}

/* ----------------------------- Clear ----------------------------- */

/** @test clear() drops the results and the circuit: nothing to read, and no analysis runs */
TEST_F(NgspiceWrapperTest, ClearDropsTheCircuitAndItsResults) {
  NgspiceWrapper wrapper;
  ASSERT_EQ(wrapper.loadNetlistFromString(CHARGING_RC), NgspiceStatus::OK);
  ASSERT_EQ(wrapper.runTransient(1.0e-6, 1.0e-8), NgspiceStatus::OK);
  ASSERT_FALSE(wrapper.getAllNodeVoltages().empty());
  wrapper.clear();
  expectNothingLoaded(wrapper);
  solveDivider(wrapper);
}
