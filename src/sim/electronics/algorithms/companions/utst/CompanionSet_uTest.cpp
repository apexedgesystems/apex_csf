/**
 * @file CompanionSet_uTest.cpp
 * @brief Unit tests for the CompanionSet aggregate.
 *
 * CompanionSet manages a collection of CapacitorCompanion and
 * InductorCompanion records and exposes bulk stamp / update / reset
 * operations used by the transient solver.
 *
 * Notes:
 *  - Tests use a small dense MnaSystem so we can read back individual
 *    matrix / RHS entries and compare against the per-device formulas
 *    already verified in CompanionModels_uTest.
 */

#include "src/sim/electronics/algorithms/companions/inc/CompanionModels.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using sim::electronics::algorithms::companions::CompanionSet;
using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::transient::IntegrationMethod;

namespace {

constexpr double TOL = 1e-12;

// Read G[row, col] from a flat row-major MNA conductance matrix.
double g(const MnaSystem& mna, std::size_t row, std::size_t col) {
  return mna.conductanceMatrix()[row * mna.netCount() + col];
}

double rhs(const MnaSystem& mna, std::size_t row) { return mna.currentVector()[row]; }

} // namespace

/* ----------------------------- Default Construction ----------------------------- */

/** @test Default-constructed CompanionSet is empty */
TEST(CompanionSetDefaultTest, DefaultIsEmpty) {
  const CompanionSet SET{};
  EXPECT_EQ(SET.capacitorCount(), 0u);
  EXPECT_EQ(SET.inductorCount(), 0u);
}

/* ----------------------------- API Tests ----------------------------- */

/** @test addCapacitor stores parameters and returns sequential index */
TEST(CompanionSetTest, AddCapacitorReturnsSequentialIndex) {
  CompanionSet set;
  EXPECT_EQ(set.addCapacitor(/*posNet=*/1, /*negNet=*/2, /*capacitance=*/1e-6), 0u);
  EXPECT_EQ(set.addCapacitor(/*posNet=*/3, /*negNet=*/0, /*capacitance=*/2e-6), 1u);
  EXPECT_EQ(set.capacitorCount(), 2u);

  const auto& C0 = set.capacitor(0);
  EXPECT_EQ(C0.posNet, 1u);
  EXPECT_EQ(C0.negNet, 2u);
  EXPECT_DOUBLE_EQ(C0.capacitance, 1e-6);
}

/** @test addInductor stores parameters and returns sequential index */
TEST(CompanionSetTest, AddInductorReturnsSequentialIndex) {
  CompanionSet set;
  EXPECT_EQ(set.addInductor(/*posNet=*/1, /*negNet=*/2, /*inductance=*/1e-3), 0u);
  EXPECT_EQ(set.addInductor(/*posNet=*/4, /*negNet=*/0, /*inductance=*/5e-3), 1u);
  EXPECT_EQ(set.inductorCount(), 2u);

  const auto& I1 = set.inductor(1);
  EXPECT_EQ(I1.posNet, 4u);
  EXPECT_EQ(I1.negNet, 0u);
  EXPECT_DOUBLE_EQ(I1.inductance, 5e-3);
}

/* ----------------------------- stampAll ----------------------------- */

/** @test stampAll writes capacitor Geq + Ieq into the MNA system */
TEST(CompanionSetTest, StampAllStampsCapacitorBackwardEuler) {
  CompanionSet set;
  set.addCapacitor(/*posNet=*/1, /*negNet=*/0, /*capacitance=*/1e-6);
  set.capacitor(0).prevVoltage = 0.5;

  MnaSystem mna(/*netCount=*/2);
  const double DT = 1e-3;
  set.stampAll(mna, DT, IntegrationMethod::BACKWARD_EULER);

  const double EXPECTED_G = 1e-6 / DT;
  const double EXPECTED_I = 1e-6 * 0.5 / DT;
  EXPECT_NEAR(g(mna, 1, 1), EXPECTED_G, TOL);
  EXPECT_NEAR(rhs(mna, 1), EXPECTED_I, TOL);
}

/** @test stampAll writes inductor Geq + Ieq into the MNA system */
TEST(CompanionSetTest, StampAllStampsInductorBackwardEuler) {
  CompanionSet set;
  set.addInductor(/*posNet=*/1, /*negNet=*/0, /*inductance=*/1e-3);
  set.inductor(0).prevCurrent = 0.05; // 50 mA

  MnaSystem mna(/*netCount=*/2);
  const double DT = 1e-6;
  set.stampAll(mna, DT, IntegrationMethod::BACKWARD_EULER);

  const double EXPECTED_G = DT / 1e-3;
  EXPECT_NEAR(g(mna, 1, 1), EXPECTED_G, TOL);
  // Inductor stamps current into negNet (0 = ground); pos receives -Ieq.
  EXPECT_NEAR(rhs(mna, 1), -0.05, TOL);
}

/* ----------------------------- stampConductanceAll / stampCurrentAll -----------------------------
 */

/** @test Conductance-only and current-only stamps reconstruct full stamp */
TEST(CompanionSetTest, ConductanceAndCurrentDecompositionMatchesFullStamp) {
  CompanionSet set;
  set.addCapacitor(/*posNet=*/1, /*negNet=*/0, /*capacitance=*/1e-6);
  set.addInductor(/*posNet=*/2, /*negNet=*/0, /*inductance=*/1e-3);
  set.capacitor(0).prevVoltage = 0.7;
  set.inductor(0).prevCurrent = 0.02;

  const double DT = 1e-4;
  MnaSystem fullMna(/*netCount=*/3);
  MnaSystem splitMna(/*netCount=*/3);

  set.stampAll(fullMna, DT, IntegrationMethod::BACKWARD_EULER);
  set.stampConductanceAll(splitMna, DT, IntegrationMethod::BACKWARD_EULER);
  set.stampCurrentAll(splitMna, DT, IntegrationMethod::BACKWARD_EULER);

  for (std::size_t i = 1; i < 3; ++i) {
    EXPECT_NEAR(g(fullMna, i, i), g(splitMna, i, i), TOL);
    EXPECT_NEAR(rhs(fullMna, i), rhs(splitMna, i), TOL);
  }
}

/* ----------------------------- Kept Factors ----------------------------- */

#if COMPAT_HAVE_LAPACKE
/**
 * @test Factors kept across steps, with the right-hand side rebuilt each
 *       step, give the voltages of a system stamped and solved anew.
 *
 * 5 V on net 1, 1 kohm to net 2, 1 kohm and 1 uF from net 2 to ground. The
 * voltage source is stamped before the factorization and again, in the same
 * place, for each right-hand side. Factors are kept while the step length
 * and the conductance factor stay: once for backward Euler and the
 * trapezoidal rule, twice for GEAR2 (its first step, then the rest).
 */
TEST(CompanionSetTest, KeptFactorsWithRebuiltRightHandSideMatchOneShotSolves) {
  using sim::electronics::algorithms::mna::MnaFactorizedWorkspace;
  constexpr double DT = 1e-5;
  const auto STAMP_RESISTORS = [](MnaSystem& mna) {
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 0, 1e-3);
  };
  const auto STAMP_SOURCES = [](MnaSystem& mna) { mna.addVoltageSource(1, 0, 5.0); };

  struct Case {
    IntegrationMethod method;
    int factorizations;
  };
  for (const Case& CASE :
       {Case{IntegrationMethod::BACKWARD_EULER, 1}, Case{IntegrationMethod::TRAPEZOIDAL, 1},
        Case{IntegrationMethod::GEAR2, 2}}) {
    SCOPED_TRACE(static_cast<int>(CASE.method));
    CompanionSet kept;
    CompanionSet anew;
    kept.addCapacitor(/*posNet=*/2, /*negNet=*/0, /*capacitance=*/1e-6);
    anew.addCapacitor(/*posNet=*/2, /*negNet=*/0, /*capacitance=*/1e-6);

    MnaSystem mna(/*netCount=*/3);
    MnaFactorizedWorkspace factors;
    factors.prepare(/*maxSize=*/4);
    std::vector<double> voltages(3);
    std::vector<double> currents(1);
    double factoredStep = 0.0;
    double factoredFactor = 0.0;
    int factorizations = 0;

    for (int step = 0; step < 6; ++step) {
      const double FACTOR = kept.conductanceFactor(DT, CASE.method);
      if (!factors.isFactorized() || DT != factoredStep || FACTOR != factoredFactor) {
        mna.clear();
        STAMP_RESISTORS(mna);
        kept.stampConductanceAll(mna, DT, CASE.method);
        STAMP_SOURCES(mna);
        ASSERT_TRUE(mna.factorize(factors));
        factoredStep = DT;
        factoredFactor = FACTOR;
        ++factorizations;
      }
      mna.clearRHS();
      STAMP_SOURCES(mna);
      kept.stampCurrentAll(mna, DT, CASE.method);
      ASSERT_TRUE(mna.solveFactorized(factors, voltages.data(), currents.data()));
      kept.updateAll(voltages, DT, CASE.method);

      MnaSystem fresh(/*netCount=*/3);
      STAMP_RESISTORS(fresh);
      STAMP_SOURCES(fresh);
      anew.stampAll(fresh, DT, CASE.method);
      const auto RESULT = fresh.solve();
      ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
      anew.updateAll(RESULT.nodeVoltages, DT, CASE.method);

      EXPECT_NEAR(voltages[1], 5.0, TOL) << "step " << step;
      EXPECT_NEAR(voltages[2], RESULT.nodeVoltages[2], TOL) << "step " << step;
      EXPECT_GT(voltages[2], 0.0) << "step " << step;
    }
    EXPECT_EQ(factorizations, CASE.factorizations);
  }
}
#endif

/* ----------------------------- updateAll ----------------------------- */

/**
 * @test updateAll gives every element its voltage from the solved nets and
 *       the method the step was stamped with.
 *
 * 1 uF from net 2 to net 1 and 1 mH from net 3 to ground, from rest; the
 * nets solve to 0.2 V, 0.7 V and 0.1 V after a step of 1 ms, and to 0.1 V,
 * 0.9 V and 0.3 V after a second. C/dt is 1 mS and dt/L is 1 S.
 *
 * First step, capacitor at 0.5 V from 0 and inductor with 0.1 V from rest:
 * - backward Euler: C/dt * 0.5; dt/L * 0.1
 * - trapezoidal: twice the capacitor's, half the inductor's
 * - GEAR2: backward Euler's, its first step
 *
 * Second step, capacitor at 0.8 V and inductor with 0.3 V. Here the three
 * methods differ in both elements:
 * - backward Euler: C/dt * (0.8 - 0.5); 0.1 + dt/L * 0.3
 * - trapezoidal: 2C/dt * (0.8 - 0.5) - 1 mA; 0.05 + dt/2L * (0.3 + 0.1)
 * - GEAR2: C/dt * (1.5 * 0.8 - 2 * 0.5 + 0.5 * 0);
 *   (4 * 0.1 - 0) / 3 + 2dt/3L * 0.3
 */
TEST(CompanionSetTest, UpdateAllAdvancesEveryElementByTheMethod) {
  struct Case {
    IntegrationMethod method;
    double capacitorAmperes;
    double inductorAmperes;
    double capacitorAmperesSecond;
    double inductorAmperesSecond;
  };
  for (const Case& CASE : {Case{IntegrationMethod::BACKWARD_EULER, 5e-4, 0.1, 3e-4, 0.4},
                           Case{IntegrationMethod::TRAPEZOIDAL, 1e-3, 0.05, -4e-4, 0.25},
                           Case{IntegrationMethod::GEAR2, 5e-4, 0.1, 2e-4, 1.0 / 3.0}}) {
    SCOPED_TRACE(static_cast<int>(CASE.method));
    CompanionSet set;
    set.addCapacitor(/*posNet=*/2, /*negNet=*/1, /*capacitance=*/1e-6);
    set.addInductor(/*posNet=*/3, /*negNet=*/0, /*inductance=*/1e-3);

    const std::vector<double> V = {0.0, 0.2, 0.7, 0.1};
    set.updateAll(V, 1e-3, CASE.method);

    EXPECT_DOUBLE_EQ(set.capacitor(0).prevVoltage, 0.5);
    EXPECT_NEAR(set.capacitor(0).current, CASE.capacitorAmperes, 1e-15);
    EXPECT_DOUBLE_EQ(set.inductor(0).voltage, 0.1);
    EXPECT_NEAR(set.inductor(0).prevCurrent, CASE.inductorAmperes, 1e-15);

    const std::vector<double> SECOND = {0.0, 0.1, 0.9, 0.3};
    set.updateAll(SECOND, 1e-3, CASE.method);

    EXPECT_DOUBLE_EQ(set.capacitor(0).prevVoltage, 0.8);
    EXPECT_NEAR(set.capacitor(0).current, CASE.capacitorAmperesSecond, 1e-15);
    EXPECT_DOUBLE_EQ(set.inductor(0).voltage, 0.3);
    EXPECT_NEAR(set.inductor(0).prevCurrent, CASE.inductorAmperesSecond, 1e-15);
  }
}

/**
 * @test The set gives each element Gear's weights of its own last step,
 *       though it works them out once for a run of equal ones.
 *
 * Three capacitors and three inductors, each to ground on its own net. In
 * each kind the first two have taken a step of 2 ms, the third one of
 * 0.5 ms, so for the step of 1 ms that follows the weights are those of a
 * ratio of 1/2 twice and then of 2. What the set stamps and what it leaves
 * in each element after updateAll equal what the element gives by itself.
 */
TEST(CompanionSetTest, ElementsWithDifferentLastStepsGetTheirOwnWeights) {
  constexpr double DT = 1e-3;
  constexpr IntegrationMethod GEAR = IntegrationMethod::GEAR2;
  CompanionSet set;
  for (std::uint32_t k = 0; k < 3; ++k) {
    set.addCapacitor(/*posNet=*/1 + k, /*negNet=*/0, /*capacitance=*/1e-6 * (1 + k));
    set.addInductor(/*posNet=*/4 + k, /*negNet=*/0, /*inductance=*/1e-3 * (1 + k));
  }
  for (std::size_t k = 0; k < 3; ++k) {
    const double BEFORE = (k < 2) ? 2e-3 : 0.5e-3;
    set.capacitor(k).update(0.1 * static_cast<double>(k + 1), BEFORE, GEAR);
    set.capacitor(k).update(0.3 * static_cast<double>(k + 1), BEFORE, GEAR);
    set.inductor(k).update(0.2 * static_cast<double>(k + 1), BEFORE, GEAR);
    set.inductor(k).update(0.1 * static_cast<double>(k + 1), BEFORE, GEAR);
  }
  ASSERT_NE(set.capacitor(1).terms(DT, GEAR).geq * 3.0, set.capacitor(2).terms(DT, GEAR).geq * 2.0)
      << "the two last steps give the same weights: the case tells nothing";

  // Stamped: each element alone on its net, so its terms are the net's entries.
  MnaSystem mna(/*netCount=*/7);
  set.stampAll(mna, DT, GEAR);
  MnaSystem conductances(/*netCount=*/7);
  MnaSystem currents(/*netCount=*/7);
  set.stampConductanceAll(conductances, DT, GEAR);
  set.stampCurrentAll(currents, DT, GEAR);
  for (std::uint32_t k = 0; k < 3; ++k) {
    SCOPED_TRACE(k);
    const auto CAP = set.capacitor(k).terms(DT, GEAR);
    const auto IND = set.inductor(k).terms(DT, GEAR);
    EXPECT_DOUBLE_EQ(g(mna, 1 + k, 1 + k), CAP.geq);
    EXPECT_DOUBLE_EQ(rhs(mna, 1 + k), CAP.ieq);
    EXPECT_DOUBLE_EQ(g(mna, 4 + k, 4 + k), IND.geq);
    EXPECT_DOUBLE_EQ(rhs(mna, 4 + k), -IND.ieq);
    EXPECT_DOUBLE_EQ(g(conductances, 1 + k, 1 + k), CAP.geq);
    EXPECT_DOUBLE_EQ(rhs(currents, 1 + k), CAP.ieq);
    EXPECT_DOUBLE_EQ(g(conductances, 4 + k, 4 + k), IND.geq);
    EXPECT_DOUBLE_EQ(rhs(currents, 4 + k), -IND.ieq);
  }

  // Updated: the set against a copy of each element updated by itself.
  const std::vector<double> V = {0.0, 0.5, 0.7, 0.9, 0.05, 0.07, 0.09};
  CompanionSet alone = set;
  for (std::uint32_t k = 0; k < 3; ++k) {
    alone.capacitor(k).update(V[1 + k], DT, GEAR);
    alone.inductor(k).update(V[4 + k], DT, GEAR);
  }
  set.updateAll(V, DT, GEAR);
  for (std::size_t k = 0; k < 3; ++k) {
    SCOPED_TRACE(k);
    EXPECT_DOUBLE_EQ(set.capacitor(k).current, alone.capacitor(k).current);
    EXPECT_DOUBLE_EQ(set.inductor(k).prevCurrent, alone.inductor(k).prevCurrent);
  }
}

/* ----------------------------- conductanceFactor ----------------------------- */

/**
 * @test The factor on C/dt is 1, 2 and, for GEAR2, 1 on a first step and 3/2
 *       from then on until the step length changes.
 */
TEST(CompanionSetTest, ConductanceFactorFollowsTheMethodAndTheStepBefore) {
  CompanionSet set;
  set.addCapacitor(/*posNet=*/1, /*negNet=*/0, /*capacitance=*/1e-6);
  const std::vector<double> V = {0.0, 1.0};

  EXPECT_DOUBLE_EQ(set.conductanceFactor(1e-3, IntegrationMethod::BACKWARD_EULER), 1.0);
  EXPECT_DOUBLE_EQ(set.conductanceFactor(1e-3, IntegrationMethod::TRAPEZOIDAL), 2.0);
  EXPECT_DOUBLE_EQ(set.conductanceFactor(1e-3, IntegrationMethod::GEAR2), 1.0);

  // After a step of 1 ms: 3/2 for another of 1 ms, 4/3 for one of 0.5 ms.
  set.updateAll(V, 1e-3, IntegrationMethod::GEAR2);
  EXPECT_DOUBLE_EQ(set.conductanceFactor(1e-3, IntegrationMethod::GEAR2), 1.5);
  EXPECT_DOUBLE_EQ(set.conductanceFactor(0.5e-3, IntegrationMethod::GEAR2), 4.0 / 3.0);

  // It is the factor of what is stamped.
  EXPECT_DOUBLE_EQ(set.capacitor(0).geq(0.5e-3, IntegrationMethod::GEAR2),
                   (4.0 / 3.0) * 1e-6 / 0.5e-3);

  // A set of inductors answers by its inductors.
  CompanionSet coils;
  coils.addInductor(/*posNet=*/1, /*negNet=*/0, /*inductance=*/1e-3);
  coils.updateAll(V, 1e-3, IntegrationMethod::GEAR2);
  EXPECT_DOUBLE_EQ(coils.conductanceFactor(0.5e-3, IntegrationMethod::GEAR2), 4.0 / 3.0);
}

/* ----------------------------- reset ----------------------------- */

/** @test reset zeros every companion's history */
TEST(CompanionSetTest, ResetZerosAllHistory) {
  CompanionSet set;
  set.addCapacitor(/*posNet=*/1, /*negNet=*/0, /*capacitance=*/1e-6);
  set.addInductor(/*posNet=*/2, /*negNet=*/0, /*inductance=*/1e-3);
  set.capacitor(0).prevVoltage = 1.0;
  set.capacitor(0).lastCharge = 0.5e-6;
  set.capacitor(0).current = 1e-3;
  set.inductor(0).prevCurrent = 0.05;
  set.inductor(0).prev2Current = 0.02;
  set.inductor(0).voltage = 0.1;
  set.capacitor(0).prevStep = 1e-3;
  set.inductor(0).prevStep = 1e-3;

  set.reset();

  EXPECT_DOUBLE_EQ(set.capacitor(0).prevVoltage, 0.0);
  EXPECT_DOUBLE_EQ(set.capacitor(0).lastCharge, 0.0);
  EXPECT_DOUBLE_EQ(set.capacitor(0).current, 0.0);
  EXPECT_DOUBLE_EQ(set.inductor(0).prevCurrent, 0.0);
  EXPECT_DOUBLE_EQ(set.inductor(0).prev2Current, 0.0);
  EXPECT_DOUBLE_EQ(set.inductor(0).voltage, 0.0);
  EXPECT_DOUBLE_EQ(set.capacitor(0).prevStep, 0.0);
  EXPECT_DOUBLE_EQ(set.inductor(0).prevStep, 0.0);
}

/* ----------------------------- initializeFromDC ----------------------------- */

/** @test initializeFromDC leaves each capacitor at rest at the voltage between its nets */
TEST(CompanionSetTest, InitializeFromDCSeedsCapacitorVoltage) {
  CompanionSet set;
  set.addCapacitor(/*posNet=*/2, /*negNet=*/1, /*capacitance=*/1e-6);
  set.capacitor(0).current = 1e-4;      // what an earlier run left
  set.capacitor(0).lastCharge = 0.3e-6; // likewise
  set.capacitor(0).prevStep = 1e-3;     // likewise

  const std::vector<double> V_DC = {0.0, 0.7, 1.5}; // node 0=GND, 1=0.7V, 2=1.5V
  set.initializeFromDC(V_DC);

  // V_pos - V_neg = 1.5 - 0.7 = 0.8, with no charge moved and no current.
  EXPECT_DOUBLE_EQ(set.capacitor(0).prevVoltage, 0.8);
  EXPECT_DOUBLE_EQ(set.capacitor(0).lastCharge, 0.0);
  EXPECT_DOUBLE_EQ(set.capacitor(0).current, 0.0);
  EXPECT_DOUBLE_EQ(set.capacitor(0).prevStep, 0.0);
}

/** @test initializeFromDC gives each inductor the current its stand-in conductance carried */
TEST(CompanionSetTest, InitializeFromDCSeedsInductorCurrent) {
  CompanionSet set;
  set.addInductor(/*posNet=*/2, /*negNet=*/1, /*inductance=*/1e-3);
  set.inductor(0).prevCurrent = 4.74e-3; // what an earlier run left
  set.inductor(0).voltage = 0.2;

  // 50 uV across a stand-in of 1000 S: 50 mA.
  const std::vector<double> V_DC = {0.0, 1.0, 1.00005};
  set.initializeFromDC(V_DC, 1000.0);
  EXPECT_NEAR(set.inductor(0).prevCurrent, 50e-3, 1e-12);
  EXPECT_NEAR(set.inductor(0).prev2Current, 50e-3, 1e-12);
  EXPECT_DOUBLE_EQ(set.inductor(0).voltage, 0.0);
  EXPECT_DOUBLE_EQ(set.inductor(0).prevStep, 0.0);

  // Without a stand-in conductance the inductor starts without current.
  set.initializeFromDC(V_DC);
  EXPECT_DOUBLE_EQ(set.inductor(0).prevCurrent, 0.0);
}

/* ----------------------------- Determinism Tests ----------------------------- */

/** @test stampAll is deterministic across repeated calls */
TEST(CompanionSetDeterminismTest, StampAllIsRepeatable) {
  CompanionSet set;
  set.addCapacitor(/*posNet=*/1, /*negNet=*/0, /*capacitance=*/2e-9);
  set.capacitor(0).prevVoltage = 0.3;

  const double DT = 1e-6;
  MnaSystem first(/*netCount=*/2);
  set.stampAll(first, DT, IntegrationMethod::TRAPEZOIDAL);

  for (int i = 0; i < 5; ++i) {
    MnaSystem repeat(/*netCount=*/2);
    set.stampAll(repeat, DT, IntegrationMethod::TRAPEZOIDAL);
    EXPECT_DOUBLE_EQ(g(first, 1, 1), g(repeat, 1, 1));
    EXPECT_DOUBLE_EQ(rhs(first, 1), rhs(repeat, 1));
  }
}

/* ----------------------------- Declared Entries ----------------------------- */

namespace {

/** @brief 10 V through 1 kOhm onto a net, solved with the companions stamped by @p stamp. */
template <typename Stamp> std::vector<double> solveDivider(Stamp stamp) {
  sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
  mna.addVoltageSource(1, 0, 10.0);
  mna.addConductance(1, 2, 1e-3);
  mna.addConductance(2, 3, 1e-3);
  stamp(mna);
  EXPECT_TRUE(mna.factorize());
  return mna.solve().nodeVoltages;
}

} // namespace

/**
 * @test Stamping through declared entries solves to the same voltages as stamping directly.
 *
 * A capacitor to ground and one between two nets, an inductor to ground
 * and one between two nets, each with a history, at one step length.
 */
TEST(CompanionSetTest, DeclaredEntriesStampLikeDirectStamps) {
  CompanionSet set;
  set.addCapacitor(2, 0, 1e-9);
  set.addCapacitor(2, 3, 2e-9);
  set.addInductor(3, 0, 1e-3);
  set.addInductor(2, 3, 2e-3);
  set.capacitor(0).prevVoltage = 2.0;
  set.capacitor(1).prevVoltage = -1.0;
  set.inductor(0).prevCurrent = 1e-3;
  set.inductor(1).prevCurrent = -2e-3;
  const double DT = 1e-6;

  const auto DIRECT = solveDivider(
      [&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) { set.stampAll(mna, DT); });
  const auto DECLARED = solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
    set.stampAllDeclared(mna, DT);
  });
  ASSERT_EQ(DIRECT.size(), DECLARED.size());
  for (std::size_t n = 0; n < DIRECT.size(); ++n) {
    EXPECT_NEAR(DECLARED[n], DIRECT[n], 1e-12) << "net " << n;
  }
  // The circuit is not trivial: the two free nets sit at different voltages.
  EXPECT_GT(std::abs(DIRECT[2] - DIRECT[3]), 1e-3);
}

/**
 * @test By each method, declared entries stamp what direct stamps do for
 *       elements with two steps of history and a step of another length.
 *
 * The step that follows two of 1 us is 0.25 us, so GEAR2 stamps with the
 * weights of a changed step and the trapezoidal rule with each element's
 * kept current.
 */
TEST(CompanionSetTest, DeclaredEntriesStampLikeDirectStampsByEveryMethod) {
  for (const IntegrationMethod METHOD :
       {IntegrationMethod::BACKWARD_EULER, IntegrationMethod::TRAPEZOIDAL,
        IntegrationMethod::GEAR2}) {
    SCOPED_TRACE(static_cast<int>(METHOD));
    CompanionSet set;
    set.addCapacitor(2, 0, 1e-9);
    set.addCapacitor(2, 3, 2e-9);
    set.addInductor(3, 0, 1e-3);
    set.addInductor(2, 3, 2e-3);
    set.updateAll({0.0, 5.0, 2.0, -1.0}, 1e-6, METHOD);
    set.updateAll({0.0, 5.0, 2.5, -0.5}, 1e-6, METHOD);
    const double DT = 2.5e-7;

    const auto DIRECT = solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
      set.stampAll(mna, DT, METHOD);
    });
    const auto DECLARED =
        solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
          set.stampAllDeclared(mna, DT, METHOD);
        });
    ASSERT_EQ(DIRECT.size(), DECLARED.size());
    for (std::size_t n = 0; n < DIRECT.size(); ++n) {
      EXPECT_NEAR(DECLARED[n], DIRECT[n], 1e-12) << "net " << n;
    }
    EXPECT_GT(std::abs(DIRECT[2] - DIRECT[3]), 1e-3);
  }
}

/**
 * @test A companion added after the entries were declared is stamped from
 *       the next call on, in the system the set already stamped.
 */
TEST(CompanionSetTest, DeclaredEntriesFollowAddedCompanions) {
  CompanionSet set;
  set.addCapacitor(2, 0, 1e-9);
  const double DT = 1e-6;
  sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
  const auto SOLVE_DECLARED = [&] {
    mna.clear();
    mna.addVoltageSource(1, 0, 10.0);
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 3, 1e-3);
    set.stampAllDeclared(mna, DT);
    EXPECT_TRUE(mna.factorize());
    return mna.solve().nodeVoltages;
  };
  (void)SOLVE_DECLARED();

  set.addCapacitor(3, 0, 5e-9);
  set.capacitor(1).prevVoltage = 4.0;
  const auto DECLARED = SOLVE_DECLARED();
  const auto DIRECT = solveDivider(
      [&](sim::electronics::algorithms::mna::MnaSystemSparse& other) { set.stampAll(other, DT); });
  ASSERT_EQ(DIRECT.size(), DECLARED.size());
  for (std::size_t n = 0; n < DIRECT.size(); ++n) {
    EXPECT_NEAR(DECLARED[n], DIRECT[n], 1e-12) << "net " << n;
  }
  EXPECT_GT(std::abs(DIRECT[2] - DIRECT[3]), 1e-3);
}

/**
 * @test A companion moved to another net after its entries were declared is
 *       stamped at the net it is on.
 *
 * Nets 1 and 2 each have 1 S to ground and 1 A driven into them. A
 * capacitor of 1 F over a backward Euler step of 1 s is 1 S more, with no
 * source from rest. On net 1 it leaves 1 / 2 V there and 1 V on net 2;
 * moved to net 2, 1 V on net 1 and 1 / 2 V on net 2.
 */
TEST(CompanionSetTest, DeclaredEntriesFollowACompanionMovedToAnotherNet) {
  CompanionSet set;
  set.addCapacitor(1, 0, 1.0);
  sim::electronics::algorithms::mna::MnaSystemSparse mna(3);
  const auto SOLVE_DECLARED = [&] {
    mna.clear();
    for (const std::uint32_t NET : {1U, 2U}) {
      mna.addConductance(NET, 0, 1.0);
      mna.addCurrent(NET, 0, 1.0);
    }
    set.stampAllDeclared(mna, 1.0);
    EXPECT_TRUE(mna.factorize());
    return mna.solve().nodeVoltages;
  };
  const auto BEFORE = SOLVE_DECLARED();
  EXPECT_NEAR(BEFORE[1], 0.5, 1e-12);
  EXPECT_NEAR(BEFORE[2], 1.0, 1e-12);

  set.capacitor(0).posNet = 2;
  const auto MOVED = SOLVE_DECLARED();
  EXPECT_NEAR(MOVED[1], 1.0, 1e-12);
  EXPECT_NEAR(MOVED[2], 0.5, 1e-12);
}

/**
 * @test Each end of a capacitor and of an inductor is followed by itself:
 *       with one end of each of four companions moved, declared entries
 *       stamp what direct stamps do.
 */
TEST(CompanionSetTest, DeclaredEntriesFollowEitherEndOfEitherKind) {
  CompanionSet set;
  set.addCapacitor(2, 0, 1e-9);
  set.addCapacitor(2, 3, 2e-9);
  set.addInductor(3, 0, 1e-3);
  set.addInductor(2, 3, 2e-3);
  set.capacitor(0).prevVoltage = 2.0;
  set.capacitor(1).prevVoltage = -1.0;
  set.inductor(0).prevCurrent = 1e-3;
  set.inductor(1).prevCurrent = -2e-3;
  const double DT = 1e-6;
  sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
  const auto SOLVE_DECLARED = [&] {
    mna.clear();
    mna.addVoltageSource(1, 0, 10.0);
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 3, 1e-3);
    set.stampAllDeclared(mna, DT);
    EXPECT_TRUE(mna.factorize());
    return mna.solve().nodeVoltages;
  };
  const auto BEFORE = SOLVE_DECLARED();

  set.capacitor(0).posNet = 3;
  set.capacitor(1).negNet = 0;
  set.inductor(0).posNet = 2;
  set.inductor(1).negNet = 0;
  const auto DECLARED = SOLVE_DECLARED();
  const auto DIRECT = solveDivider(
      [&](sim::electronics::algorithms::mna::MnaSystemSparse& other) { set.stampAll(other, DT); });
  ASSERT_EQ(DIRECT.size(), DECLARED.size());
  for (std::size_t n = 0; n < DIRECT.size(); ++n) {
    EXPECT_NEAR(DECLARED[n], DIRECT[n], 1e-12) << "net " << n;
  }
  // The moves matter: the nets are elsewhere than before them.
  EXPECT_GT(std::abs(DECLARED[2] - BEFORE[2]), 1e-3);
  EXPECT_GT(std::abs(DECLARED[3] - BEFORE[3]), 1e-3);
}

/**
 * @test A companion moved from between nets 3 and 0 to between nets 1 and 2 is followed: the two
 *       pairs have the same bits set between them, so nets compared as one number must keep each
 *       in a place of its own.
 */
TEST(CompanionSetTest, DeclaredEntriesFollowAMoveBetweenPairsWithTheSameBits) {
  CompanionSet set;
  set.addCapacitor(3, 0, 1.0);
  sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
  const auto SOLVE_DECLARED = [&] {
    mna.clear();
    for (const std::uint32_t NET : {1U, 2U, 3U}) {
      mna.addConductance(NET, 0, 1.0);
      mna.addCurrent(NET, 0, 1.0);
    }
    set.stampAllDeclared(mna, 1.0);
    EXPECT_TRUE(mna.factorize());
    return mna.solve().nodeVoltages;
  };
  // Backward Euler at dt = 1 makes the capacitor a 1 S conductance: net 3 sees 2 S to ground.
  const auto BEFORE = SOLVE_DECLARED();
  EXPECT_NEAR(BEFORE[1], 1.0, 1e-12);
  EXPECT_NEAR(BEFORE[2], 1.0, 1e-12);
  EXPECT_NEAR(BEFORE[3], 0.5, 1e-12);

  // Between nets 1 and 2, which are both at 1 V, it carries nothing: every net is at 1 V.
  set.capacitor(0).posNet = 1;
  set.capacitor(0).negNet = 2;
  const auto MOVED = SOLVE_DECLARED();
  EXPECT_NEAR(MOVED[1], 1.0, 1e-12);
  EXPECT_NEAR(MOVED[2], 1.0, 1e-12);
  EXPECT_NEAR(MOVED[3], 1.0, 1e-12);
}

/**
 * @test A set that declared its entries in one system declares them anew in
 *       another, where the same positions have other handles.
 *
 * The second system has entries of its own declared before the set stamps
 * it, so the handles the set got from the first system name other
 * positions there.
 */
TEST(CompanionSetTest, DeclaredEntriesAreDeclaredAnewInAnotherSystem) {
  CompanionSet set;
  set.addCapacitor(2, 0, 1e-9);
  set.addCapacitor(2, 3, 2e-9);
  set.addInductor(3, 0, 1e-3);
  set.capacitor(0).prevVoltage = 2.0;
  set.capacitor(1).prevVoltage = -1.0;
  const double DT = 1e-6;
  (void)solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
    set.stampAllDeclared(mna, DT);
  });

  const auto DIRECT = solveDivider(
      [&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) { set.stampAll(mna, DT); });
  const auto DECLARED = solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
    (void)mna.declareConductance(1, 3);
    set.stampAllDeclared(mna, DT);
  });
  ASSERT_EQ(DIRECT.size(), DECLARED.size());
  for (std::size_t n = 0; n < DIRECT.size(); ++n) {
    EXPECT_NEAR(DECLARED[n], DIRECT[n], 1e-12) << "net " << n;
  }
  EXPECT_GT(std::abs(DIRECT[2] - DIRECT[3]), 1e-3);
}

/* ----------------------------- Held Stamps ----------------------------- */

namespace {

/** @brief A capacitor between nets 2 and 3 and an inductor from net 3 to ground, two steps of 1 us
 * behind them. */
CompanionSet setWithHistory(IntegrationMethod method) {
  CompanionSet set;
  set.addCapacitor(2, 3, 2e-9);
  set.addInductor(3, 0, 1e-3);
  set.updateAll({0.0, 5.0, 2.0, -1.0}, 1e-6, method);
  set.updateAll({0.0, 5.0, 2.5, -0.5}, 1e-6, method);
  return set;
}

/** @brief The history of @p actual 's first capacitor and inductor is that of @p expected 's. */
void expectSameHistory(const CompanionSet& actual, const CompanionSet& expected) {
  EXPECT_DOUBLE_EQ(actual.capacitor(0).prevVoltage, expected.capacitor(0).prevVoltage);
  EXPECT_DOUBLE_EQ(actual.capacitor(0).prev2Voltage, expected.capacitor(0).prev2Voltage);
  EXPECT_DOUBLE_EQ(actual.capacitor(0).lastCharge, expected.capacitor(0).lastCharge);
  EXPECT_DOUBLE_EQ(actual.capacitor(0).current, expected.capacitor(0).current);
  EXPECT_DOUBLE_EQ(actual.capacitor(0).prevStep, expected.capacitor(0).prevStep);
  EXPECT_DOUBLE_EQ(actual.inductor(0).prevCurrent, expected.inductor(0).prevCurrent);
  EXPECT_DOUBLE_EQ(actual.inductor(0).prev2Current, expected.inductor(0).prev2Current);
  EXPECT_DOUBLE_EQ(actual.inductor(0).voltage, expected.inductor(0).voltage);
  EXPECT_DOUBLE_EQ(actual.inductor(0).prevStep, expected.inductor(0).prevStep);
}

} // namespace

/**
 * @test By each method, stampAllHeld stamps what stampAll does and
 *       updateAllHeld leaves the history updateAll does, for elements with
 *       two steps behind them and a step of another length.
 */
TEST(CompanionSetTest, HeldStampsStampAndUpdateLikeStampAllAndUpdateAll) {
  for (const IntegrationMethod METHOD :
       {IntegrationMethod::BACKWARD_EULER, IntegrationMethod::TRAPEZOIDAL,
        IntegrationMethod::GEAR2}) {
    SCOPED_TRACE(static_cast<int>(METHOD));
    CompanionSet direct = setWithHistory(METHOD);
    CompanionSet held = setWithHistory(METHOD);
    const double DT = 2.5e-7;

    const auto DIRECT = solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
      direct.stampAll(mna, DT, METHOD);
    });
    const auto HELD = solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
      held.stampAllHeld(mna, DT, METHOD);
    });
    ASSERT_EQ(DIRECT.size(), HELD.size());
    for (std::size_t n = 0; n < DIRECT.size(); ++n) {
      EXPECT_DOUBLE_EQ(HELD[n], DIRECT[n]) << "net " << n;
    }
    EXPECT_GT(std::abs(DIRECT[2] - DIRECT[3]), 1e-3);

    direct.updateAll(DIRECT, DT, METHOD);
    held.updateAllHeld(HELD);
    expectSameHistory(held, direct);
    EXPECT_DOUBLE_EQ(held.capacitor(0).prevStep, DT);
  }
}

/**
 * @test updateAllHeld takes the step from what was stamped: what is written
 *       to the set between the stamp and the update does not enter it.
 *
 * After the stamp each element is given another value, another net and
 * another history, and a capacitor is added. The update leaves the
 * history of a set nothing was written to, between the nets that were
 * stamped; the new values and nets stay for the next stamp, and the added
 * capacitor is as it was added.
 */
TEST(CompanionSetTest, HeldStampsTakeTheStepFromWhatWasStamped) {
  for (const IntegrationMethod METHOD :
       {IntegrationMethod::BACKWARD_EULER, IntegrationMethod::TRAPEZOIDAL,
        IntegrationMethod::GEAR2}) {
    SCOPED_TRACE(static_cast<int>(METHOD));
    CompanionSet untouched = setWithHistory(METHOD);
    CompanionSet written = setWithHistory(METHOD);
    const double DT = 2.5e-7;
    const std::vector<double> SOLVED = {0.0, 5.0, 3.0, 0.25};
    sim::electronics::algorithms::mna::MnaSystemSparse mna(4);

    untouched.stampAllHeld(mna, DT, METHOD);
    untouched.updateAllHeld(SOLVED);

    mna.clear();
    written.stampAllHeld(mna, DT, METHOD);
    written.capacitor(0).capacitance = 6e-9;
    written.capacitor(0).posNet = 1;
    written.capacitor(0).prevVoltage = 9.0;
    written.capacitor(0).current = 7.0;
    written.capacitor(0).prevStep = 3.0;
    written.inductor(0).inductance = 3e-3;
    written.inductor(0).negNet = 1;
    written.inductor(0).prevCurrent = 9.0;
    written.inductor(0).voltage = 7.0;
    written.inductor(0).prevStep = 3.0;
    written.addCapacitor(1, 0, 1e-9);
    written.updateAllHeld(SOLVED);

    expectSameHistory(written, untouched);
    // The step was taken between the stamped nets: 3 V and 0.25 V.
    EXPECT_DOUBLE_EQ(written.capacitor(0).prevVoltage, 2.75);
    EXPECT_DOUBLE_EQ(written.inductor(0).voltage, 0.25);
    EXPECT_DOUBLE_EQ(written.capacitor(0).capacitance, 6e-9);
    EXPECT_EQ(written.capacitor(0).posNet, 1U);
    EXPECT_DOUBLE_EQ(written.inductor(0).inductance, 3e-3);
    EXPECT_EQ(written.inductor(0).negNet, 1U);
    EXPECT_DOUBLE_EQ(written.capacitor(1).prevVoltage, 0.0);
    EXPECT_DOUBLE_EQ(written.capacitor(1).current, 0.0);
    EXPECT_DOUBLE_EQ(written.capacitor(1).prevStep, 0.0);
  }
}

/**
 * @test By each method, stampAllDeclaredHeld stamps what stampAll does and
 *       updateAllHeld leaves the history updateAll does, on the first call
 *       for a system and on one that declares nothing.
 */
TEST(CompanionSetTest, DeclaredHeldStampsStampAndUpdateLikeStampAllAndUpdateAll) {
  for (const IntegrationMethod METHOD :
       {IntegrationMethod::BACKWARD_EULER, IntegrationMethod::TRAPEZOIDAL,
        IntegrationMethod::GEAR2}) {
    SCOPED_TRACE(static_cast<int>(METHOD));
    CompanionSet direct = setWithHistory(METHOD);
    CompanionSet held = setWithHistory(METHOD);
    sim::electronics::algorithms::mna::MnaSystemSparse directMna(4);
    sim::electronics::algorithms::mna::MnaSystemSparse heldMna(4);

    for (const double DT : {2.5e-7, 1e-6}) {
      SCOPED_TRACE(DT);
      const auto SOLVE = [](sim::electronics::algorithms::mna::MnaSystemSparse& mna) {
        mna.addVoltageSource(1, 0, 10.0);
        mna.addConductance(1, 2, 1e-3);
        mna.addConductance(2, 3, 1e-3);
        EXPECT_TRUE(mna.factorize());
        return mna.solve().nodeVoltages;
      };
      directMna.clear();
      direct.stampAll(directMna, DT, METHOD);
      const std::vector<double> DIRECT = SOLVE(directMna);
      heldMna.clear();
      held.stampAllDeclaredHeld(heldMna, DT, METHOD);
      const std::vector<double> HELD = SOLVE(heldMna);

      for (std::size_t n = 0; n < DIRECT.size(); ++n) {
        EXPECT_NEAR(HELD[n], DIRECT[n], 1e-12 * std::abs(DIRECT[n])) << "net " << n;
      }
      EXPECT_GT(std::abs(DIRECT[2] - DIRECT[3]), 1e-3);

      direct.updateAll(HELD, DT, METHOD);
      held.updateAllHeld(HELD);
      expectSameHistory(held, direct);
      EXPECT_DOUBLE_EQ(held.capacitor(0).prevStep, DT);
    }
  }
}

/**
 * @test updateAllHeld takes the step from what stampAllDeclaredHeld
 *       stamped: an element written to after the stamp, and one moved to
 *       other nets, leave the history of a set nothing was written to, and
 *       the next stamp is between the new nets.
 */
TEST(CompanionSetTest, DeclaredHeldStampsTakeTheStepFromWhatWasStamped) {
  for (const IntegrationMethod METHOD :
       {IntegrationMethod::BACKWARD_EULER, IntegrationMethod::TRAPEZOIDAL,
        IntegrationMethod::GEAR2}) {
    SCOPED_TRACE(static_cast<int>(METHOD));
    CompanionSet untouched = setWithHistory(METHOD);
    CompanionSet written = setWithHistory(METHOD);
    const double DT = 2.5e-7;
    const std::vector<double> SOLVED = {0.0, 5.0, 3.0, 0.25};
    sim::electronics::algorithms::mna::MnaSystemSparse untouchedMna(4);
    sim::electronics::algorithms::mna::MnaSystemSparse mna(4);

    untouched.stampAllDeclaredHeld(untouchedMna, DT, METHOD);
    untouched.updateAllHeld(SOLVED);

    written.stampAllDeclaredHeld(mna, DT, METHOD);
    written.capacitor(0).capacitance = 6e-9;
    written.capacitor(0).posNet = 1;
    written.capacitor(0).prevVoltage = 9.0;
    written.inductor(0).inductance = 3e-3;
    written.inductor(0).negNet = 1;
    written.inductor(0).prevCurrent = 9.0;
    written.addCapacitor(1, 0, 1e-9);
    written.updateAllHeld(SOLVED);

    expectSameHistory(written, untouched);
    EXPECT_DOUBLE_EQ(written.capacitor(0).prevVoltage, 2.75);
    EXPECT_DOUBLE_EQ(written.inductor(0).voltage, 0.25);
    EXPECT_DOUBLE_EQ(written.capacitor(1).prevStep, 0.0);

    // The next stamp is the moved set's own: it solves as a direct stamp of it does.
    CompanionSet direct = written;
    const auto DIRECT = solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& m) {
      direct.stampAll(m, DT, METHOD);
    });
    const auto HELD = solveDivider([&](sim::electronics::algorithms::mna::MnaSystemSparse& m) {
      written.stampAllDeclaredHeld(m, DT, METHOD);
    });
    ASSERT_EQ(DIRECT.size(), HELD.size());
    for (std::size_t n = 0; n < DIRECT.size(); ++n) {
      EXPECT_NEAR(HELD[n], DIRECT[n], 1e-12 * std::abs(DIRECT[n]) + 1e-15) << "net " << n;
    }
  }
}

/**
 * @test What stampAllHeld holds is used by one update: a second without a
 *       stamp between changes nothing, and neither does one before any
 *       stamp.
 */
TEST(CompanionSetTest, HeldStampsAreUsedByOneUpdate) {
  CompanionSet set = setWithHistory(IntegrationMethod::GEAR2);
  const CompanionSet BEFORE_ANY = set;
  set.updateAllHeld({0.0, 5.0, 3.0, 0.25});
  expectSameHistory(set, BEFORE_ANY);

  sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
  set.stampAllHeld(mna, 2.5e-7, IntegrationMethod::GEAR2);
  set.updateAllHeld({0.0, 5.0, 3.0, 0.25});
  const CompanionSet ONCE = set;
  EXPECT_DOUBLE_EQ(ONCE.capacitor(0).prevVoltage, 2.75);

  set.updateAllHeld({0.0, 5.0, 4.0, 1.0});
  expectSameHistory(set, ONCE);
}

/**
 * @test A stamp replaces a record no update used, as a step that is refused
 *       leaves one: the update takes the step of the last stamp alone.
 */
TEST(CompanionSetTest, HeldStampsReplaceARecordNoUpdateUsed) {
  for (const IntegrationMethod METHOD :
       {IntegrationMethod::TRAPEZOIDAL, IntegrationMethod::GEAR2}) {
    SCOPED_TRACE(static_cast<int>(METHOD));
    CompanionSet once = setWithHistory(METHOD);
    CompanionSet twice = setWithHistory(METHOD);
    const std::vector<double> SOLVED = {0.0, 5.0, 3.0, 0.25};
    sim::electronics::algorithms::mna::MnaSystemSparse mna(4);

    once.stampAllHeld(mna, 2.5e-7, METHOD);
    once.updateAllHeld(SOLVED);

    mna.clear();
    twice.stampAllHeld(mna, 1e-6, METHOD);
    mna.clear();
    twice.stampAllHeld(mna, 2.5e-7, METHOD);
    twice.updateAllHeld(SOLVED);
    expectSameHistory(twice, once);
  }
}

/**
 * @test A record no update has used goes with the set that is moved or
 *       copied: the set constructed from a moved one takes the step once, a
 *       copy and its source each take it, and the set moved from, which is
 *       empty, has no record and is a set to build again.
 */
TEST(CompanionSetTest, HeldRecordGoesWithASetMovedOrCopied) {
  for (const IntegrationMethod METHOD :
       {IntegrationMethod::TRAPEZOIDAL, IntegrationMethod::GEAR2}) {
    SCOPED_TRACE(static_cast<int>(METHOD));
    const std::vector<double> SOLVED = {0.0, 5.0, 3.0, 0.25};
    const double DT = 2.5e-7;
    sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
    CompanionSet stepped = setWithHistory(METHOD);
    stepped.stampAllHeld(mna, DT, METHOD);
    stepped.updateAllHeld(SOLVED);

    CompanionSet source = setWithHistory(METHOD);
    mna.clear();
    source.stampAllHeld(mna, DT, METHOD);

    CompanionSet copy = source;
    copy.updateAllHeld(SOLVED);
    expectSameHistory(copy, stepped);

    CompanionSet moved(std::move(source));
    moved.updateAllHeld(SOLVED);
    expectSameHistory(moved, stepped);
    moved.updateAllHeld({0.0, 5.0, 4.0, 1.0});
    expectSameHistory(moved, stepped);

    // A vector that was moved from by construction is empty.
    ASSERT_EQ(source.capacitorCount(), 0U);
    ASSERT_EQ(source.inductorCount(), 0U);
    source.updateAllHeld(SOLVED);
    source.addCapacitor(2, 3, 2e-9);
    source.addInductor(3, 0, 1e-3);
    source.updateAll({0.0, 5.0, 2.0, -1.0}, 1e-6, METHOD);
    source.updateAll({0.0, 5.0, 2.5, -0.5}, 1e-6, METHOD);
    mna.clear();
    source.stampAllHeld(mna, DT, METHOD);
    source.updateAllHeld(SOLVED);
    expectSameHistory(source, stepped);
  }
}

/**
 * @test Move assignment replaces the target's record by the source's: with
 *       the source's record the target takes the source's step, not the one
 *       it had stamped; from a source without a record the target has none.
 *       The source has none after either, and takes a set again.
 */
TEST(CompanionSetTest, HeldRecordIsReplacedByMoveAssignment) {
  const IntegrationMethod METHOD = IntegrationMethod::GEAR2;
  const std::vector<double> SOLVED = {0.0, 5.0, 3.0, 0.25};
  const double DT = 2.5e-7;
  sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
  CompanionSet stepped = setWithHistory(METHOD);
  stepped.stampAllHeld(mna, DT, METHOD);
  stepped.updateAllHeld(SOLVED);

  // Both hold a record; the target's is of a step of another length.
  CompanionSet target = setWithHistory(METHOD);
  mna.clear();
  target.stampAllHeld(mna, 1e-6, METHOD);
  CompanionSet source = setWithHistory(METHOD);
  mna.clear();
  source.stampAllHeld(mna, DT, METHOD);
  target = std::move(source);
  target.updateAllHeld(SOLVED);
  expectSameHistory(target, stepped);
  source.updateAllHeld(SOLVED);

  // The target holds a record, the source none.
  const CompanionSet UNSTEPPED = setWithHistory(METHOD);
  mna.clear();
  target.stampAllHeld(mna, DT, METHOD);
  source = setWithHistory(METHOD);
  target = std::move(source);
  target.updateAllHeld(SOLVED);
  expectSameHistory(target, UNSTEPPED);
  source.updateAllHeld(SOLVED);

  source = setWithHistory(METHOD);
  mna.clear();
  source.stampAllHeld(mna, DT, METHOD);
  source.updateAllHeld(SOLVED);
  expectSameHistory(source, stepped);
}

/**
 * @test A set moved onto itself has no record, whatever the library leaves
 *       of its elements: an update is safe, and the set takes a set again.
 */
TEST(CompanionSetTest, HeldRecordDoesNotOutliveAMoveOntoItself) {
  const IntegrationMethod METHOD = IntegrationMethod::GEAR2;
  const std::vector<double> SOLVED = {0.0, 5.0, 3.0, 0.25};
  const double DT = 2.5e-7;
  sim::electronics::algorithms::mna::MnaSystemSparse mna(4);
  CompanionSet stepped = setWithHistory(METHOD);
  stepped.stampAllHeld(mna, DT, METHOD);
  stepped.updateAllHeld(SOLVED);

  CompanionSet set = setWithHistory(METHOD);
  mna.clear();
  set.stampAllHeld(mna, DT, METHOD);
  CompanionSet& same = set;
  set = std::move(same);
  set.updateAllHeld(SOLVED);

  set = setWithHistory(METHOD);
  mna.clear();
  set.stampAllHeld(mna, DT, METHOD);
  set.updateAllHeld(SOLVED);
  expectSameHistory(set, stepped);
}

/* ----------------------------- Kept History ----------------------------- */

/**
 * @test restoreHistory gives every element the history keepHistory kept, and that alone: a
 *       value or a net written since stays, and so does a companion added since, as it
 *       was added. A set with nothing kept is left as it is.
 */
TEST(CompanionSetTest, RestoreGivesBackTheHistoryThatWasKeptAndNothingElse) {
  const IntegrationMethod METHOD = IntegrationMethod::GEAR2;
  const CompanionSet KEPT = setWithHistory(METHOD);
  CompanionSet set = setWithHistory(METHOD);

  CompanionSet untouched = setWithHistory(METHOD);
  untouched.capacitor(0).prevVoltage = 9.0;
  untouched.restoreHistory();
  EXPECT_DOUBLE_EQ(untouched.capacitor(0).prevVoltage, 9.0);

  set.keepHistory();
  set.capacitor(0).prevVoltage = 9.0;
  set.capacitor(0).prev2Voltage = 8.0;
  set.capacitor(0).current = 7.0;
  set.capacitor(0).prevStep = 6.0;
  set.capacitor(0).lastCharge = 5.0;
  set.inductor(0).prevCurrent = 9.0;
  set.inductor(0).prev2Current = 8.0;
  set.inductor(0).voltage = 7.0;
  set.inductor(0).prevStep = 6.0;
  set.capacitor(0).capacitance = 4e-9;
  set.capacitor(0).negNet = 1;
  set.inductor(0).inductance = 3e-3;
  set.inductor(0).posNet = 2;
  set.addCapacitor(1, 0, 1e-9);
  set.capacitor(1).prevVoltage = 0.75;
  set.addInductor(1, 0, 1e-6);
  set.inductor(1).prevCurrent = 0.5;

  set.restoreHistory();
  expectSameHistory(set, KEPT);
  EXPECT_DOUBLE_EQ(set.capacitor(0).capacitance, 4e-9);
  EXPECT_EQ(set.capacitor(0).negNet, 1U);
  EXPECT_DOUBLE_EQ(set.inductor(0).inductance, 3e-3);
  EXPECT_EQ(set.inductor(0).posNet, 2U);
  ASSERT_EQ(set.capacitorCount(), 2U);
  EXPECT_DOUBLE_EQ(set.capacitor(1).prevVoltage, 0.75);
  ASSERT_EQ(set.inductorCount(), 2U);
  EXPECT_DOUBLE_EQ(set.inductor(1).prevCurrent, 0.5);

  // A later keep is the one a restore gives back.
  set.capacitor(0).prevVoltage = 1.5;
  set.keepHistory();
  set.capacitor(0).prevVoltage = 2.5;
  set.capacitor(1).prevVoltage = 3.5;
  set.restoreHistory();
  EXPECT_DOUBLE_EQ(set.capacitor(0).prevVoltage, 1.5);
  EXPECT_DOUBLE_EQ(set.capacitor(1).prevVoltage, 0.75);
}
