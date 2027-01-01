/**
 * @file NetRecorder_uTest.cpp
 * @brief Unit tests for TransientObserver reporting and NetRecorder.
 *
 * The circuits are the ratioed inverter chain of
 * NonlinearStepConvergence_uTest.cpp (whose outcomes that file establishes)
 * and a divider; what is tested here is that the solver reports each step
 * as it ended and that the recorder keeps what it was told.
 */

#include "src/sim/electronics/algorithms/transient/inc/NetRecorder.hpp"
#include "src/sim/electronics/algorithms/transient/inc/TransientSolver.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::algorithms::transient::NetRecorder;
using sim::electronics::algorithms::transient::StepOutcome;
using sim::electronics::algorithms::transient::TransientSolver;
using sim::electronics::algorithms::transient::TransientState;
using sim::electronics::algorithms::transient::TransientStatus;
using sim::electronics::devices::nonlinear::MosfetLevel1;
using sim::electronics::devices::nonlinear::MosfetLevel1Params;

namespace {

constexpr double DT = 25e-9;
constexpr NetID SUPPLY = 1;
constexpr NetID INPUT = 2;
constexpr std::size_t STAGES = 8;

/** @brief Stamp an N-channel device linearized at @p v, positions fixed to its terminals. */
void stampFet(MnaSystemSparse& mna, NetID drain, NetID gate, NetID source,
              const MosfetLevel1Params& params, const std::vector<double>& v) {
  const bool NORMAL = v[drain] >= v[source];
  const double VGS = NORMAL ? v[gate] - v[source] : v[gate] - v[drain];
  const double VDS = std::abs(v[drain] - v[source]);
  const auto SV = MosfetLevel1::stampValues(VGS, VDS, params);
  const double IEQ = SV.id - SV.gm * VGS - SV.gds * VDS;
  const double GM_N = NORMAL ? SV.gm : 0.0;
  const double GM_R = NORMAL ? 0.0 : SV.gm;
  mna.addConductance(drain, source, std::max(SV.gds, 1e-12));
  mna.addMatrixEntry(drain, drain, GM_R);
  mna.addMatrixEntry(source, source, GM_N);
  mna.addMatrixEntry(drain, gate, GM_N - GM_R);
  mna.addMatrixEntry(drain, source, -GM_N);
  mna.addMatrixEntry(source, gate, GM_R - GM_N);
  mna.addMatrixEntry(source, drain, -GM_R);
  mna.addCurrent(drain, source, NORMAL ? -IEQ : IEQ);
}

/**
 * @brief A chain of eight ratioed inverters on the nonlinear sparse path,
 *        every output starting at 0.8 V.
 *
 * Without step cutting none of its steps converges; with it all do.
 */
struct ChainRig {
  TransientSolver solver{STAGES + 3};
  TransientState state;

  explicit ChainRig(bool stepCutting) {
    const MosfetLevel1Params DRIVER{.Kp = 0.0162, .Vth = 1.17, .lambda = 0.03};
    const MosfetLevel1Params LOAD{.Kp = 0.00162, .Vth = 1.17, .lambda = 0.03};
    solver.setSparse(true);
    solver.setAlwaysReanalyze(true);
    solver.setStepCutting(stepCutting);
    solver.setStatefulStampCallbackSparse(
        [DRIVER, LOAD](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& v) {
          mna.addVoltageSource(SUPPLY, 0, 5.0);
          mna.addVoltageSource(INPUT, 0, 5.0);
          for (std::size_t k = 0; k < STAGES; ++k) {
            const auto OUT = static_cast<NetID>(3 + k);
            const auto GATE = static_cast<NetID>(k == 0 ? INPUT : 2 + k);
            stampFet(mna, SUPPLY, SUPPLY, OUT, LOAD, v);
            stampFet(mna, OUT, GATE, 0, DRIVER, v);
          }
        });
    std::vector<double> start(STAGES + 3, 0.8);
    start[0] = 0.0;
    start[SUPPLY] = 5.0;
    start[INPUT] = 5.0;
    for (std::size_t k = 0; k < STAGES; ++k) {
      solver.companions().addCapacitor(static_cast<NetID>(3 + k), 0, 10e-15);
    }
    solver.prevVoltages() = start;
    solver.companions().initializeFromDC(start);
    state.resize(STAGES + 3, 2);
    state.nodeVoltages = start;
  }
};

} // namespace

/* ----------------------------- Step Reports ----------------------------- */

/** @test Every step is reported once, converged, with its iterations and the voltages it left */
TEST(NetRecorderTest, ReportsEachConvergedStepWithItsIterationsAndVoltages) {
  ChainRig rig(true);
  NetRecorder recorder;
  const std::size_t FIRST = recorder.watch("first", 3).value();
  const std::size_t LAST = recorder.watch("last", static_cast<NetID>(2 + STAGES)).value();
  rig.solver.setObserver(&recorder);

  for (int k = 0; k < 5; ++k) {
    ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
    ASSERT_EQ(recorder.samples().size(), static_cast<std::size_t>(k + 1));
    const NetRecorder::Sample& SAMPLE = recorder.samples().back();
    EXPECT_EQ(SAMPLE.outcome, StepOutcome::CONVERGED);
    EXPECT_DOUBLE_EQ(SAMPLE.time, rig.solver.time());
    EXPECT_DOUBLE_EQ(SAMPLE.values[FIRST], rig.state.nodeVoltages[3]);
    EXPECT_DOUBLE_EQ(SAMPLE.values[LAST], rig.state.nodeVoltages[2 + STAGES]);
  }
  EXPECT_NEAR(rig.solver.time(), 5.0 * DT, 1e-18);

  EXPECT_EQ(recorder.stepCount(), 5U);
  EXPECT_EQ(recorder.convergedCount(), 5U);
  EXPECT_EQ(recorder.unconvergedCount(), 0U);
  EXPECT_EQ(recorder.failedCount(), 0U);
  // The recorder's totals are the solver's own.
  EXPECT_EQ(recorder.newtonIterationCount(), rig.solver.newtonIterationCount());
  EXPECT_EQ(recorder.rejectedAttemptCount(), rig.solver.rejectedAttemptCount());
  EXPECT_GT(recorder.rejectedAttemptCount(), 0U);
  std::size_t fromSamples = 0;
  for (const NetRecorder::Sample& sample : recorder.samples()) {
    fromSamples += sample.newtonIterations;
  }
  EXPECT_EQ(fromSamples, rig.solver.newtonIterationCount());
}

/** @test A step accepted with the Newton loop out of iterations is reported unconverged */
TEST(NetRecorderTest, ReportsUnconvergedSteps) {
  ChainRig rig(false);
  NetRecorder recorder;
  rig.solver.setObserver(&recorder);
  for (int k = 0; k < 4; ++k) {
    ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  }
  EXPECT_EQ(recorder.unconvergedCount(), 4U);
  EXPECT_EQ(recorder.convergedCount(), 0U);
  EXPECT_EQ(recorder.rejectedAttemptCount(), 0U);
  for (const NetRecorder::Sample& sample : recorder.samples()) {
    EXPECT_EQ(sample.outcome, StepOutcome::UNCONVERGED);
    EXPECT_EQ(sample.newtonIterations, 10U);
  }
}

/** @test A step that returns an error is reported failed, at the time it started from */
TEST(NetRecorderTest, ReportsAFailedStep) {
  // Two ideal sources on one net: no factorization.
  TransientSolver solver(2);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addVoltageSource(1, 0, 5.0);
        mna.addVoltageSource(1, 0, 3.0);
      });
  TransientState state;
  state.resize(2, 2);
  NetRecorder recorder;
  solver.setObserver(&recorder);

  EXPECT_NE(solver.step(DT, state), TransientStatus::SUCCESS);
  ASSERT_EQ(recorder.samples().size(), 1U);
  EXPECT_EQ(recorder.samples()[0].outcome, StepOutcome::FAILED);
  EXPECT_DOUBLE_EQ(recorder.samples()[0].time, 0.0);
  EXPECT_EQ(recorder.failedCount(), 1U);
}

/** @test An attempt the bound discards is reported like one that did not converge */
TEST(NetRecorderTest, CountsAttemptsTheBoundDiscards) {
  // 1 nF at 5 V with 1 kOhm to ground, one step of the time constant under a bound of 1 V:
  // the whole step and the 0.32 of it tried next each move the net further than that.
  TransientSolver solver(2);
  solver.setSparse(true);
  solver.setAlwaysReanalyze(true);
  solver.setStepCutting(true);
  solver.setMaxVoltageStep(1.0);
  solver.setStatefulStampCallbackSparse(
      [](MnaSystemSparse& mna, double /*time*/, const std::vector<double>& /*v*/) {
        mna.addConductance(1, 0, 1e-3);
      });
  solver.companions().addCapacitor(1, 0, 1e-9);
  const std::vector<double> START = {0.0, 5.0};
  solver.prevVoltages() = START;
  solver.companions().initializeFromDC(START);
  TransientState state;
  state.resize(2, 0);
  state.nodeVoltages = START;
  NetRecorder recorder;
  solver.setObserver(&recorder);

  ASSERT_EQ(solver.step(1e-6, state), TransientStatus::SUCCESS);
  EXPECT_EQ(solver.voltageStepRejectionCount(), 2U);
  EXPECT_EQ(solver.rejectedAttemptCount(), 0U);
  EXPECT_EQ(recorder.rejectedAttemptCount(), 2U);
}

/** @test A detached observer hears nothing more */
TEST(NetRecorderTest, DetachedObserverIsNotCalled) {
  ChainRig rig(true);
  NetRecorder recorder;
  rig.solver.setObserver(&recorder);
  ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  rig.solver.setObserver(nullptr);
  ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  EXPECT_EQ(recorder.stepCount(), 1U);
}

/* ----------------------------- Sampling ----------------------------- */

/** @test Sampling keeps every n-th step and every marked step; every step is counted */
TEST(NetRecorderTest, SamplesEveryNthAndMarkedSteps) {
  ChainRig rig(true);
  NetRecorder recorder;
  ASSERT_TRUE(recorder.watch("first", 3).has_value());
  recorder.sampleEvery(4);
  rig.solver.setObserver(&recorder);

  for (int step = 1; step <= 10; ++step) {
    if (step == 6) {
      recorder.mark("edge");
    }
    ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  }

  // Steps 4 and 8 by count, step 6 by its mark.
  ASSERT_EQ(recorder.samples().size(), 3U);
  EXPECT_NEAR(recorder.samples()[0].time, 4.0 * DT, 1e-18);
  EXPECT_NEAR(recorder.samples()[1].time, 6.0 * DT, 1e-18);
  EXPECT_NEAR(recorder.samples()[2].time, 8.0 * DT, 1e-18);
  EXPECT_EQ(recorder.samples()[0].mark, "");
  EXPECT_EQ(recorder.samples()[1].mark, "edge");
  EXPECT_EQ(recorder.samples()[2].mark, "");
  EXPECT_EQ(recorder.stepCount(), 10U);
}

/** @test With sampling off only marked steps are kept */
TEST(NetRecorderTest, SampleEveryZeroKeepsMarkedStepsOnly) {
  ChainRig rig(true);
  NetRecorder recorder;
  ASSERT_TRUE(recorder.watch("first", 3).has_value());
  recorder.sampleEvery(0);
  rig.solver.setObserver(&recorder);
  ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  recorder.mark("second");
  ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  ASSERT_EQ(recorder.samples().size(), 1U);
  EXPECT_EQ(recorder.samples()[0].mark, "second");
  EXPECT_EQ(recorder.stepCount(), 3U);
}

/** @test clear() forgets samples and counts and keeps the watched nets */
TEST(NetRecorderTest, ClearKeepsWatchedNets) {
  ChainRig rig(true);
  NetRecorder recorder;
  ASSERT_TRUE(recorder.watch("first", 3).has_value());
  rig.solver.setObserver(&recorder);
  ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  recorder.clear();
  EXPECT_TRUE(recorder.samples().empty());
  EXPECT_EQ(recorder.stepCount(), 0U);
  EXPECT_EQ(recorder.newtonIterationCount(), 0U);

  ASSERT_EQ(rig.solver.step(DT, rig.state), TransientStatus::SUCCESS);
  ASSERT_EQ(recorder.samples().size(), 1U);
  ASSERT_EQ(recorder.samples()[0].values.size(), 1U);
  EXPECT_DOUBLE_EQ(recorder.samples()[0].values[0], rig.state.nodeVoltages[3]);
}

/** @test clear() forgets every count and a mark no step has taken */
TEST(NetRecorderTest, ClearForgetsEveryCountAndAPendingMark) {
  NetRecorder recorder;
  ASSERT_TRUE(recorder.watch("out", 1).has_value());
  recorder.onStep(1.0, 1.0, StepOutcome::CONVERGED, 2, {0.0, 1.0});
  recorder.onStep(2.0, 1.0, StepOutcome::UNCONVERGED, 10, {0.0, 1.0});
  recorder.onStep(3.0, 1.0, StepOutcome::FAILED, 4, {0.0, 1.0});
  recorder.onAttemptRejected(3.0, 0.5);
  recorder.mark("pending");
  ASSERT_EQ(recorder.convergedCount(), 1U);
  ASSERT_EQ(recorder.unconvergedCount(), 1U);
  ASSERT_EQ(recorder.failedCount(), 1U);
  ASSERT_EQ(recorder.rejectedAttemptCount(), 1U);

  recorder.clear();
  EXPECT_EQ(recorder.stepCount(), 0U);
  EXPECT_EQ(recorder.convergedCount(), 0U);
  EXPECT_EQ(recorder.unconvergedCount(), 0U);
  EXPECT_EQ(recorder.failedCount(), 0U);
  EXPECT_EQ(recorder.rejectedAttemptCount(), 0U);
  EXPECT_EQ(recorder.newtonIterationCount(), 0U);

  recorder.onStep(4.0, 1.0, StepOutcome::CONVERGED, 1, {0.0, 1.0});
  ASSERT_EQ(recorder.samples().size(), 1U);
  EXPECT_EQ(recorder.samples()[0].mark, "");
}

/* ----------------------------- Output ----------------------------- */

/**
 * @test The CSV has a header naming each net and one row per sample, with every digit of a
 * value; a net outside the circuit reads 0, and the stream's precision is as it was after.
 */
TEST(NetRecorderTest, WritesCsv) {
  NetRecorder recorder;
  ASSERT_TRUE(recorder.watch("out", 1).has_value());
  ASSERT_TRUE(recorder.watch("nowhere", 99).has_value());
  recorder.mark("start");
  recorder.onStep(0.25, 0.25, StepOutcome::CONVERGED, 3, {0.0, 1.25});
  recorder.onStep(0.5, 0.25, StepOutcome::UNCONVERGED, 10, {0.0, 0.5});
  recorder.onStep(0.75, 0.25, StepOutcome::FAILED, 0, {0.0, 0.1 + 0.2});

  std::ostringstream out;
  const auto PRECISION = out.precision();
  recorder.writeCsv(out);
  EXPECT_EQ(out.str(), "time,outcome,newton_iterations,mark,out,nowhere\n"
                       "0.25,converged,3,start,1.25,0\n"
                       "0.5,unconverged,10,,0.5,0\n"
                       "0.75,failed,0,,0.30000000000000004,0\n");
  EXPECT_EQ(out.precision(), PRECISION);
}

namespace {

/** @brief A locale's numbers with a comma for the decimal mark and digits grouped in threes. */
struct CommaAndGroups final : std::numpunct<char> {
  char do_decimal_point() const override { return ','; }
  char do_thousands_sep() const override { return '.'; }
  std::string do_grouping() const override { return "\3"; }
};

/** @brief The fields of each line of a CSV text. */
std::vector<std::vector<std::string>> rowsOf(const std::string& csv) {
  std::vector<std::vector<std::string>> rows;
  std::istringstream lines(csv);
  for (std::string line; std::getline(lines, line);) {
    std::vector<std::string> fields;
    std::istringstream cells(line);
    for (std::string cell; std::getline(cells, cell, ',');) {
      fields.push_back(cell);
    }
    if (!line.empty() && line.back() == ',') {
      fields.emplace_back();
    }
    rows.push_back(fields);
  }
  return rows;
}

} // namespace

/**
 * @test The CSV's numbers do not depend on what the stream is set to, and the stream is
 * left as it was.
 *
 * A time, a count above a thousand and voltages down to 1e-20 V are written to a stream
 * as it comes, to one set to fixed notation with two digits, to one whose locale writes a
 * decimal comma and groups digits, and to one with a field width and a fill: the text is
 * the same each time, every row has the header's number of fields, and every number reads
 * back as the value recorded. Flags, precision and locale are the stream's own afterwards.
 */
TEST(NetRecorderTest, CsvNumbersDoNotDependOnTheStream) {
  NetRecorder recorder;
  ASSERT_TRUE(recorder.watch("small", 1).has_value());
  ASSERT_TRUE(recorder.watch("third", 2).has_value());
  const std::vector<double> VOLTS = {0.0, 1.0e-20, 1.0 / 3.0};
  recorder.onStep(0.1, 0.1, StepOutcome::CONVERGED, 1234567, VOLTS);
  recorder.onStep(1.5e-9, 0.1, StepOutcome::CONVERGED, 3, {0.0, -2.5e300, 5.0});

  std::ostringstream plain;
  recorder.writeCsv(plain);
  const std::string TEXT = plain.str();
  EXPECT_EQ(TEXT, "time,outcome,newton_iterations,mark,small,third\n"
                  "0.10000000000000001,converged,1234567,,9.9999999999999995e-21,"
                  "0.33333333333333331\n"
                  "1.5e-09,converged,3,,-2.5000000000000001e+300,5\n");

  std::ostringstream fixed;
  fixed << std::fixed << std::setprecision(2);
  recorder.writeCsv(fixed);
  EXPECT_EQ(fixed.str(), TEXT);
  EXPECT_EQ(fixed.flags() & std::ios_base::floatfield, std::ios_base::fixed);
  EXPECT_EQ(fixed.precision(), 2);

  std::ostringstream comma;
  const std::locale COMMA(std::locale::classic(), new CommaAndGroups);
  comma.imbue(COMMA);
  recorder.writeCsv(comma);
  EXPECT_EQ(comma.str(), TEXT);
  EXPECT_EQ(comma.getloc(), COMMA);

  std::ostringstream padded;
  padded << std::setw(12) << std::setfill('*');
  recorder.writeCsv(padded);
  EXPECT_EQ(padded.str(), TEXT);

  const auto ROWS = rowsOf(TEXT);
  ASSERT_EQ(ROWS.size(), 3U);
  for (const auto& ROW : ROWS) {
    EXPECT_EQ(ROW.size(), 6U);
  }
  EXPECT_EQ(std::strtod(ROWS[1][0].c_str(), nullptr), 0.1);
  EXPECT_EQ(std::strtod(ROWS[1][4].c_str(), nullptr), 1.0e-20);
  EXPECT_EQ(std::strtod(ROWS[1][5].c_str(), nullptr), 1.0 / 3.0);
  EXPECT_EQ(std::strtod(ROWS[2][0].c_str(), nullptr), 1.5e-9);
  EXPECT_EQ(std::strtod(ROWS[2][4].c_str(), nullptr), -2.5e300);
}

/**
 * @test The watched nets are chosen before the first sample: while the recorder holds
 * samples a further net is refused and nothing changes, so every row has the header's
 * fields. After clear() a net can be added, and the samples from then on have it. Steps
 * that left no sample do not close the list.
 */
TEST(NetRecorderTest, NetIsNotAddedWhileSamplesAreHeld) {
  NetRecorder recorder;
  ASSERT_EQ(recorder.watch("a", 1), std::optional<std::size_t>{0});
  recorder.onStep(0.25, 0.25, StepOutcome::CONVERGED, 3, {0.0, 1.25});

  EXPECT_FALSE(recorder.watch("b", 0).has_value());
  EXPECT_EQ(recorder.labels(), std::vector<std::string>{"a"});
  recorder.onStep(0.5, 0.25, StepOutcome::CONVERGED, 3, {0.0, 1.5});
  std::ostringstream out;
  recorder.writeCsv(out);
  for (const auto& ROW : rowsOf(out.str())) {
    EXPECT_EQ(ROW.size(), 5U);
  }

  recorder.clear();
  EXPECT_EQ(recorder.watch("b", 0), std::optional<std::size_t>{1});
  recorder.onStep(0.75, 0.25, StepOutcome::CONVERGED, 3, {0.0, 1.75});
  ASSERT_EQ(recorder.samples().size(), 1U);
  EXPECT_EQ(recorder.samples()[0].values, (std::vector<double>{1.75, 0.0}));
  std::ostringstream again;
  recorder.writeCsv(again);
  EXPECT_EQ(again.str(), "time,outcome,newton_iterations,mark,a,b\n0.75,converged,3,,1.75,0\n");

  NetRecorder marksOnly;
  marksOnly.sampleEvery(0);
  marksOnly.onStep(0.25, 0.25, StepOutcome::CONVERGED, 3, {0.0, 1.25});
  ASSERT_EQ(marksOnly.stepCount(), 1U);
  EXPECT_EQ(marksOnly.watch("a", 1), std::optional<std::size_t>{0});
}
