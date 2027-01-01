/**
 * @file MnaSystemSparse_uTest.cpp
 * @brief Unit tests for sparse MNA solver.
 *
 * Covers stamping, factorize/solve, what factorize() reuses of an earlier
 * factorization and what it does not, the right-hand-side-only path
 * (tripletsMatch, updateRhs), and accessor invariants.
 *
 * Tests are platform-agnostic: they assert circuit invariants (KCL,
 * superposition) rather than exact KLU internals.
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;

/* ----------------------------- Helper ----------------------------- */

static constexpr double TOL = 1e-9;

/* ----------------------------- Basic Stamping ----------------------------- */

/**
 * @test MnaSystemSparse_VoltageDivider_MatchesExpected
 * @brief 10V supply with 10 ohm and 20 ohm resistors in series.
 *        Current: I = 10V / 30 ohm = 0.333A
 *        V_middle = I * R1 = 0.333A * 10 ohm = 3.33V
 */
TEST(MnaSystemSparseTest, VoltageDivider_MatchesExpected) {
  // 3 nets: ground (0), middle (1), top (2)
  MnaSystemSparse mna(3);

  // 10 ohm from ground to middle
  mna.addConductance(0, 1, 1.0 / 10.0);

  // 20 ohm from middle to top
  mna.addConductance(1, 2, 1.0 / 20.0);

  // 10V source between ground and top
  mna.addVoltageSource(2, 0, 10.0);

  // Factorize and solve
  ASSERT_TRUE(mna.factorize());
  auto result = mna.solve();

  ASSERT_TRUE(result.success) << result.errorMessage;
  ASSERT_EQ(result.nodeVoltages.size(), 3u);

  // Check voltages
  EXPECT_NEAR(result.nodeVoltages[0], 0.0, TOL);                // Ground
  EXPECT_NEAR(result.nodeVoltages[1], 10.0 * 10.0 / 30.0, TOL); // Middle: 3.33V
  EXPECT_NEAR(result.nodeVoltages[2], 10.0, TOL);               // Top
}

/**
 * @test MnaSystemSparse_SimplestCircuit_OneResistor
 * @brief Single 10 ohm resistor between 5V supply and ground.
 *        Expected current: 5V / 10 ohm = 0.5A (negative = into voltage source)
 */
TEST(MnaSystemSparseTest, SimplestCircuit_OneResistor) {
  // 2 nets: ground (0), top (1)
  MnaSystemSparse mna(2);

  // 10 ohm resistor between ground and top
  mna.addConductance(0, 1, 1.0 / 10.0);

  // 5V source
  mna.addVoltageSource(1, 0, 5.0);

  ASSERT_TRUE(mna.factorize());
  auto result = mna.solve();

  ASSERT_TRUE(result.success);
  EXPECT_NEAR(result.nodeVoltages[0], 0.0, TOL);
  EXPECT_NEAR(result.nodeVoltages[1], 5.0, TOL);

  // Check current through voltage source (negative = flowing into source)
  ASSERT_EQ(result.branchCurrents.size(), 1u);
  EXPECT_NEAR(result.branchCurrents[0], -0.5, TOL); // I = -V/R = -5/10 = -0.5A
}

/**
 * @test MnaSystemSparse_ParallelResistors_EquivalentConductance
 * @brief Two 10 ohm resistors in parallel (equivalent 5 ohm) with 10V supply.
 *        Total current: 10V / 5 ohm = 2A (negative = into source)
 */
TEST(MnaSystemSparseTest, ParallelResistors_EquivalentConductance) {
  // 2 nets: ground (0), top (1)
  MnaSystemSparse mna(2);

  // Two 10 ohm resistors in parallel
  mna.addConductance(0, 1, 1.0 / 10.0);
  mna.addConductance(0, 1, 1.0 / 10.0);

  // 10V source
  mna.addVoltageSource(1, 0, 10.0);

  ASSERT_TRUE(mna.factorize());
  auto result = mna.solve();

  ASSERT_TRUE(result.success);
  EXPECT_NEAR(result.nodeVoltages[1], 10.0, TOL);

  // Total current: -10V / 5 ohm (equivalent resistance) = -2A
  EXPECT_NEAR(result.branchCurrents[0], -2.0, TOL);
}

/* ----------------------------- Current Injection ----------------------------- */

/**
 * @test MnaSystemSparse_CurrentSource_ComputesVoltage
 * @brief 1A current source through 10 ohm resistor.
 *        addCurrent(0, 1, 1.0) means +1A into node 0, -1A into node 1.
 *        This drives current from ground into node 1, making V[1] negative.
 */
TEST(MnaSystemSparseTest, CurrentSource_ComputesVoltage) {
  // 2 nets: ground (0), top (1)
  MnaSystemSparse mna(2);

  // 10 ohm resistor
  mna.addConductance(0, 1, 1.0 / 10.0);

  // 1A current injection: +1A into node 0, -1A into node 1
  // Negative: convention is node 0 to node 1, so V[1] = -I*R = -10V
  mna.addCurrent(0, 1, 1.0);

  ASSERT_TRUE(mna.factorize());
  auto result = mna.solve();

  ASSERT_TRUE(result.success);
  EXPECT_NEAR(result.nodeVoltages[0], 0.0, TOL);
  EXPECT_NEAR(result.nodeVoltages[1], -10.0, TOL);
}

/**
 * @test A current added into each of two nets one at a time solves to the voltages of the
 *       same currents added as two sources from ground: 2 mA into net 1, in two parts
 *       that add, and 3 mA out of net 2 of three 1 kilohm resistors, which is 1/3 V and
 *       -4/3 V.
 */
TEST(MnaSystemSparseTest, CurrentIntoOneNetIsACurrentSourceFromGround) {
  const auto LOAD = [](MnaSystemSparse& mna) {
    mna.addConductance(1, 0, 1.0e-3);
    mna.addConductance(1, 2, 1.0e-3);
    mna.addConductance(2, 0, 1.0e-3);
  };
  MnaSystemSparse sources(3);
  LOAD(sources);
  sources.addCurrent(1, 0, 2.0e-3);
  sources.addCurrent(2, 0, -3.0e-3);
  ASSERT_TRUE(sources.factorize());
  const auto SOURCES = sources.solve();
  ASSERT_TRUE(SOURCES.success);

  MnaSystemSparse into(3);
  LOAD(into);
  into.addCurrentInto(1, 0.5e-3);
  into.addCurrentInto(1, 1.5e-3);
  into.addCurrentInto(2, -3.0e-3);
  ASSERT_TRUE(into.factorize());
  const auto INTO = into.solve();
  ASSERT_TRUE(INTO.success);

  // Net 1: (2 * 2 mA - 3 mA) / 3 mS; net 2: (2 mA - 2 * 3 mA) / 3 mS.
  EXPECT_NEAR(INTO.nodeVoltages[1], 1.0 / 3.0, TOL);
  EXPECT_NEAR(INTO.nodeVoltages[2], -4.0 / 3.0, TOL);
  EXPECT_NEAR(INTO.nodeVoltages[1], SOURCES.nodeVoltages[1], TOL);
  EXPECT_NEAR(INTO.nodeVoltages[2], SOURCES.nodeVoltages[2], TOL);
}

/* ----------------------------- Comparison with Dense ----------------------------- */

/**
 * @test MnaSystemSparse_MatchesDense_VoltageDivider
 * @brief Sparse and dense MNA solvers should produce identical results.
 */
TEST(MnaSystemSparseTest, MatchesDense_VoltageDivider) {
  // Build same circuit with sparse and dense
  MnaSystemSparse sparse(3);
  MnaSystem dense(3);

  // Same topology: voltage divider
  sparse.addConductance(0, 1, 1.0 / 10.0);
  sparse.addConductance(1, 2, 1.0 / 20.0);
  sparse.addVoltageSource(2, 0, 10.0);

  dense.addConductance(0, 1, 1.0 / 10.0);
  dense.addConductance(1, 2, 1.0 / 20.0);
  dense.addVoltageSource(2, 0, 10.0);

  // Solve both
  ASSERT_TRUE(sparse.factorize());
  auto sparseResult = sparse.solve();
  auto denseResult = dense.solve();

  ASSERT_TRUE(sparseResult.success);
  ASSERT_TRUE(denseResult.success);

  // Compare voltages
  ASSERT_EQ(sparseResult.nodeVoltages.size(), denseResult.nodeVoltages.size());
  for (std::size_t i = 0; i < sparseResult.nodeVoltages.size(); ++i) {
    EXPECT_NEAR(sparseResult.nodeVoltages[i], denseResult.nodeVoltages[i], TOL)
        << "Mismatch at node " << i;
  }

  // Compare currents
  ASSERT_EQ(sparseResult.branchCurrents.size(), denseResult.branchCurrents.size());
  for (std::size_t i = 0; i < sparseResult.branchCurrents.size(); ++i) {
    EXPECT_NEAR(sparseResult.branchCurrents[i], denseResult.branchCurrents[i], TOL)
        << "Mismatch in branch current " << i;
  }
}

/* ----------------------------- Workflow ----------------------------- */

/**
 * @test MnaSystemSparse_SolveWithoutFactorize_Fails
 * @brief Calling solve() before factorize() should fail gracefully.
 */
TEST(MnaSystemSparseTest, SolveWithoutFactorize_Fails) {
  MnaSystemSparse mna(2);
  mna.addConductance(0, 1, 1.0 / 10.0);
  mna.addVoltageSource(1, 0, 5.0);

  // Try to solve without factorizing
  auto result = mna.solve();
  EXPECT_FALSE(result.success);
  EXPECT_FALSE(result.errorMessage.empty());
}

/* ----------------------------- RT-safe solveInto ----------------------------- */

/**
 * @test MnaSystemSparse_SolveInto_WritesToBuffers
 * @brief solveInto() should write results to pre-allocated buffers.
 */
TEST(MnaSystemSparseTest, SolveInto_WritesToBuffers) {
  MnaSystemSparse mna(3);
  mna.addConductance(0, 1, 1.0 / 10.0);
  mna.addConductance(1, 2, 1.0 / 20.0);
  mna.addVoltageSource(2, 0, 10.0);

  ASSERT_TRUE(mna.factorize());

  // Pre-allocate buffers
  std::vector<double> voltages(3);
  std::vector<double> currents(1);

  ASSERT_TRUE(mna.solveInto(voltages.data(), currents.data()));

  EXPECT_NEAR(voltages[0], 0.0, TOL);
  EXPECT_NEAR(voltages[1], 10.0 * 10.0 / 30.0, TOL); // 3.33V
  EXPECT_NEAR(voltages[2], 10.0, TOL);
}

/* ----------------------------- Sparsity Metrics ----------------------------- */

/**
 * @test MnaSystemSparse_NnzCount_ReflectsStamps
 * @brief nnz() should return number of non-zero entries stamped.
 */
TEST(MnaSystemSparseTest, NnzCount_ReflectsStamps) {
  MnaSystemSparse mna(3);

  // Initial: 0 entries
  EXPECT_EQ(mna.nnz(), 0u);

  // Add one conductance: 4 entries (a-a, b-b, a-b, b-a)
  mna.addConductance(0, 1, 1.0 / 10.0);
  EXPECT_EQ(mna.nnz(), 4u);

  // Add another: 8 entries total
  mna.addConductance(1, 2, 1.0 / 20.0);
  EXPECT_EQ(mna.nnz(), 8u);

  // Clear resets
  mna.clear();
  EXPECT_EQ(mna.nnz(), 0u);
}

/* ----------------------------- Right-Hand Side Only ----------------------------- */

/**
 * @test tripletsMatch() is true after factorize when stamps are unchanged,
 *       and false before any factorization, with stamps or without.
 */
TEST(MnaSystemSparseTest, TripletsMatchAfterFactorize) {
  MnaSystemSparse unstamped(3);
  EXPECT_FALSE(unstamped.tripletsMatch());

  MnaSystemSparse mna(3);
  mna.addConductance(1, 2, 1.0 / 1000.0);
  mna.addConductance(2, 0, 1.0 / 1000.0);
  mna.addVoltageSource(1, 0, 5.0);
  EXPECT_FALSE(mna.tripletsMatch());
  ASSERT_TRUE(mna.factorize());

  EXPECT_TRUE(mna.tripletsMatch());

  // Re-stamping with the exact same values keeps the match true.
  mna.clearStamps();
  mna.addConductance(1, 2, 1.0 / 1000.0);
  mna.addConductance(2, 0, 1.0 / 1000.0);
  mna.addVoltageSource(1, 0, 5.0);
  EXPECT_TRUE(mna.tripletsMatch());
}

/** @test tripletsMatch() becomes false when conductance values change. */
TEST(MnaSystemSparseTest, TripletsMatchFalseAfterValueChange) {
  MnaSystemSparse mna(3);
  mna.addConductance(1, 2, 1.0 / 1000.0);
  mna.addConductance(2, 0, 1.0 / 1000.0);
  mna.addVoltageSource(1, 0, 5.0);
  ASSERT_TRUE(mna.factorize());

  // Change one value -- triplet vector now differs from the cached copy.
  mna.clearStamps();
  mna.addConductance(1, 2, 1.0 / 1000.0);
  mna.addConductance(2, 0, 1.0 / 2000.0);
  mna.addVoltageSource(1, 0, 5.0);
  EXPECT_FALSE(mna.tripletsMatch());
}

/** @test updateRhs() reuses LU factors to apply a new RHS without re-factorization. */
TEST(MnaSystemSparseTest, UpdateRhsReusesFactors) {
  MnaSystemSparse mna(3);
  mna.addConductance(1, 2, 1.0 / 1000.0);
  mna.addConductance(2, 0, 1.0 / 1000.0);
  mna.addVoltageSource(1, 0, 10.0);
  ASSERT_TRUE(mna.factorize());
  const auto AT_10V = mna.solve();
  ASSERT_TRUE(AT_10V.success);

  // Same matrix, different supply -- only the RHS changes. Voltage-source
  // values affect b_, not the triplet matrix A_, so tripletsMatch() must
  // remain true (the precondition for updateRhs).
  mna.clearStamps();
  mna.addConductance(1, 2, 1.0 / 1000.0);
  mna.addConductance(2, 0, 1.0 / 1000.0);
  mna.addVoltageSource(1, 0, 20.0);
  ASSERT_TRUE(mna.tripletsMatch());
  mna.updateRhs();
  EXPECT_TRUE(mna.isFactorized());

  const auto AT_20V = mna.solve();
  ASSERT_TRUE(AT_20V.success);

  // Linear: doubling the supply doubles every node voltage.
  for (std::size_t i = 0; i < AT_10V.nodeVoltages.size(); ++i) {
    EXPECT_NEAR(AT_20V.nodeVoltages[i], 2.0 * AT_10V.nodeVoltages[i], TOL);
  }
}

/* ----------------------------- Factor Reuse ----------------------------- */

namespace {

/** @brief 10 V -- R1 -- net 2 -- R2 -- ground. Net 2 sits at 10 * R2 / (R1 + R2). */
void stampDivider(MnaSystemSparse& mna, double r1, double r2) {
  mna.addConductance(1, 2, 1.0 / r1);
  mna.addConductance(2, 0, 1.0 / r2);
  mna.addVoltageSource(1, 0, 10.0);
}

// Circuits of four nets (0 is ground) with 10 V held on net 1. Ladders A and
// C stamp sixteen conductance entries each, at different positions; divider B
// stamps twelve.

/** @brief R(1,2), R(2,0), R(2,3), R(3,0) at 1 kohm: net 2 at 4 V, net 3 at 2 V. */
template <class System> void stampLadderA(System& mna) {
  mna.addConductance(1, 2, 1e-3);
  mna.addConductance(2, 0, 1e-3);
  mna.addConductance(2, 3, 1e-3);
  mna.addConductance(3, 0, 1e-3);
  mna.addVoltageSource(1, 0, 10.0);
}

/** @brief R(1,3) = 1 kohm over R(3,0) = 3 kohm, R(2,0) = 2 kohm alone: net 3 at 7.5 V, net 2 at 0
 * V. */
template <class System> void stampDividerB(System& mna) {
  mna.addConductance(1, 3, 1e-3);
  mna.addConductance(3, 0, 1.0 / 3000.0);
  mna.addConductance(2, 0, 0.5e-3);
  mna.addVoltageSource(1, 0, 10.0);
}

/** @brief R(1,3), R(3,0), R(3,2) at 1 kohm, R(2,0) = 0.5 kohm: net 3 at 3.75 V, net 2 at 1.25 V. */
template <class System> void stampLadderC(System& mna) {
  mna.addConductance(1, 3, 1e-3);
  mna.addConductance(3, 0, 1e-3);
  mna.addConductance(3, 2, 1e-3);
  mna.addConductance(2, 0, 2e-3);
  mna.addVoltageSource(1, 0, 10.0);
}

constexpr double SWITCH_CLOSED_SIEMENS = 1.0;
constexpr double SWITCH_OPEN_SIEMENS = 1e-9;

// Net 2 of the switched ladder sees 1 mS to the source, the switch to ground
// and 0.5 mS to ground through R(2,3) and R(3,0) in series.
constexpr double SWITCH_CLOSED_VOLTS = 10.0 * 1e-3 / (1e-3 + SWITCH_CLOSED_SIEMENS + 0.5e-3);
constexpr double SWITCH_OPEN_VOLTS = 10.0 * 1e-3 / (1e-3 + SWITCH_OPEN_SIEMENS + 0.5e-3);

/** @brief Ladder A with R(2,0) replaced by a switch: 1 S closed, 1 nS open. */
template <class System> void stampSwitched(System& mna, bool closed) {
  mna.addConductance(1, 2, 1e-3);
  mna.addConductance(2, 0, closed ? SWITCH_CLOSED_SIEMENS : SWITCH_OPEN_SIEMENS);
  mna.addConductance(2, 3, 1e-3);
  mna.addConductance(3, 0, 1e-3);
  mna.addVoltageSource(1, 0, 10.0);
}

/**
 * @brief Expects `voltages` to be what a new sparse system and the dense
 *        system give for the same stamps.
 */
template <class Stamp>
void expectMatchesFreshAndDense(const std::vector<double>& voltages, Stamp stamp) {
  MnaSystemSparse fresh(4);
  stamp(fresh);
  ASSERT_TRUE(fresh.factorize());
  const auto FRESH = fresh.solve();
  ASSERT_TRUE(FRESH.success) << FRESH.errorMessage;

  MnaSystem dense(4);
  stamp(dense);
  const auto DENSE = dense.solve();
  ASSERT_TRUE(DENSE.success) << DENSE.errorMessage;

  ASSERT_EQ(voltages.size(), 4U);
  ASSERT_EQ(FRESH.nodeVoltages.size(), 4U);
  ASSERT_EQ(DENSE.nodeVoltages.size(), 4U);
  for (std::size_t net = 0; net < 4; ++net) {
    EXPECT_NEAR(voltages[net], FRESH.nodeVoltages[net], TOL) << "net " << net << ", new sparse";
    EXPECT_NEAR(voltages[net], DENSE.nodeVoltages[net], TOL) << "net " << net << ", dense";
  }
}

} // namespace

/** @test factorize() after clear() and a different circuit solves that circuit. */
TEST(MnaSystemSparseTest, FactorizeAfterTopologyChangeMatchesFresh) {
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  EXPECT_FALSE(mna.isPatternAnalyzed());
  ASSERT_TRUE(mna.factorize());
  EXPECT_TRUE(mna.isPatternAnalyzed());

  mna.clear();
  stampDividerB(mna);
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;

  EXPECT_NEAR(RESULT.nodeVoltages[2], 0.0, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[3], 7.5, TOL);
  expectMatchesFreshAndDense(RESULT.nodeVoltages, [](auto& system) { stampDividerB(system); });
}

/** @test factorize() with as many entries at other positions solves the new matrix. */
TEST(MnaSystemSparseTest, FactorizeWithEntriesMovedDoesNotReuseFactors) {
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());
  const std::size_t ENTRIES = mna.nnz();

  mna.clear();
  stampLadderC(mna);
  ASSERT_EQ(mna.nnz(), ENTRIES);
  ASSERT_FALSE(mna.tripletsMatch());
  ASSERT_TRUE(mna.factorize());

  std::vector<double> voltages(4);
  std::vector<double> currents(1);
  ASSERT_TRUE(mna.solveInto(voltages.data(), currents.data()));

  EXPECT_NEAR(voltages[2], 1.25, TOL);
  EXPECT_NEAR(voltages[3], 3.75, TOL);
  expectMatchesFreshAndDense(voltages, [](auto& system) { stampLadderC(system); });
}

/** @test factorize() after a voltage source was added solves the larger system. */
TEST(MnaSystemSparseTest, FactorizeAfterVoltageSourceAddedSolvesNewSystem) {
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());

  // Net 3 is now held at 1 V: net 2 sits at (10 + 1) / 3 V.
  const auto WITH_SECOND_SOURCE = [](auto& system) {
    stampLadderA(system);
    system.addVoltageSource(3, 0, 1.0);
  };
  mna.clearStamps();
  WITH_SECOND_SOURCE(mna);
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;

  EXPECT_NEAR(RESULT.nodeVoltages[2], 11.0 / 3.0, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[3], 1.0, TOL);
  expectMatchesFreshAndDense(RESULT.nodeVoltages, WITH_SECOND_SOURCE);
}

/**
 * @test tripletsMatch() follows the factors in hand through a factorization
 *       that kept the pivot order, across nine decades in one conductance.
 */
TEST(MnaSystemSparseTest, TripletsMatchFollowsTheFactorsAfterAKeptOrder) {
  MnaSystemSparse mna(4);
  stampSwitched(mna, true);
  ASSERT_TRUE(mna.factorize());
  ASSERT_TRUE(mna.tripletsMatch());

  // Opened: same pattern, so the pivot order of the closed switch is kept.
  mna.clearStamps();
  stampSwitched(mna, false);
  ASSERT_FALSE(mna.tripletsMatch());
  ASSERT_TRUE(mna.factorize());
  const auto OPEN = mna.solve();
  ASSERT_TRUE(OPEN.success) << OPEN.errorMessage;
  EXPECT_NEAR(OPEN.nodeVoltages[2], SWITCH_OPEN_VOLTS, TOL);
  expectMatchesFreshAndDense(OPEN.nodeVoltages, [](auto& system) { stampSwitched(system, false); });

  // Open again: the factors in hand are the open switch's, and a new
  // right-hand side is all it takes.
  mna.clearStamps();
  stampSwitched(mna, false);
  ASSERT_TRUE(mna.tripletsMatch());
  mna.updateRhs();
  const auto OPEN_AGAIN = mna.solve();
  ASSERT_TRUE(OPEN_AGAIN.success) << OPEN_AGAIN.errorMessage;
  EXPECT_NEAR(OPEN_AGAIN.nodeVoltages[2], SWITCH_OPEN_VOLTS, TOL);

  // Closed again. The stamps are those of the first factorization; the
  // factors in hand are the open switch's. The choice below is a caller's:
  // a new right-hand side alone for an unchanged matrix, new factors otherwise.
  mna.clearStamps();
  stampSwitched(mna, true);
  EXPECT_FALSE(mna.tripletsMatch());
  if (mna.tripletsMatch()) {
    mna.updateRhs();
  } else {
    ASSERT_TRUE(mna.factorize());
  }
  const auto CLOSED = mna.solve();
  ASSERT_TRUE(CLOSED.success) << CLOSED.errorMessage;
  EXPECT_NEAR(CLOSED.nodeVoltages[2], SWITCH_CLOSED_VOLTS, TOL);
  expectMatchesFreshAndDense(CLOSED.nodeVoltages,
                             [](auto& system) { stampSwitched(system, true); });
}

/** @test Factorizing the same matrix again leaves it matched, with a new right-hand side solved */
TEST(MnaSystemSparseTest, FactorizingTheSameMatrixAgainKeepsTheMatch) {
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());
  mna.clearStamps();
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());

  // Three more passes with other supplies: the matrix is the factorized one
  // each time, and net 2 sits at four tenths of the supply.
  for (const double SUPPLY : {10.0, 20.0, -5.0}) {
    mna.clearStamps();
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 0, 1e-3);
    mna.addConductance(2, 3, 1e-3);
    mna.addConductance(3, 0, 1e-3);
    mna.addVoltageSource(1, 0, SUPPLY);
    ASSERT_TRUE(mna.tripletsMatch()) << "supply " << SUPPLY;
    mna.updateRhs();
    const auto RESULT = mna.solve();
    ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
    EXPECT_NEAR(RESULT.nodeVoltages[2], 0.4 * SUPPLY, TOL);
  }
}

/**
 * @test A stamp added after the factorization is not part of the factorized
 *       matrix, and a pass that leaves a stamp out is not that matrix.
 */
TEST(MnaSystemSparseTest, StampAddedAfterFactorizationIsNotMatched) {
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());
  ASSERT_TRUE(mna.tripletsMatch());

  mna.addConductance(3, 0, 1e-3);
  EXPECT_FALSE(mna.tripletsMatch());

  // Cleared and stamped as it was factorized, it matches again: what was
  // added later was not kept with the factors' stamps.
  mna.clearStamps();
  stampLadderA(mna);
  EXPECT_TRUE(mna.tripletsMatch());
  mna.clearStamps();
  stampLadderA(mna);
  mna.addConductance(3, 0, 1e-3);
  EXPECT_FALSE(mna.tripletsMatch());

  // The ladder's first three conductances and its source: every stamp of
  // this pass equals the factorized one at its place, and one is missing.
  mna.clearStamps();
  mna.addConductance(1, 2, 1e-3);
  mna.addConductance(2, 0, 1e-3);
  mna.addConductance(2, 3, 1e-3);
  mna.addVoltageSource(1, 0, 10.0);
  EXPECT_FALSE(mna.tripletsMatch());
}

/**
 * @test A kept pivot order under which U grows past the floor is given up,
 *       though no pivot is zero; one above the floor is kept.
 *
 * [[1, 1], [1, 2]] is pivoted on its diagonal. [[e, 1], [1, 1]] at the same
 * positions is well conditioned (about 4) for any small e, with the solution
 * v1 = 1 / (1 - e), v2 = (1 - 2e) / (1 - e) for the right-hand side [1, 2].
 * On the kept order its first pivot is e and U's last entry is 1 - 1/e, a
 * reciprocal growth of about e. With e = 1e-20 that order returns
 * v = [0, 1]. e = 1e-20 and e = 1e-9 are below the floor and are pivoted
 * anew: both are held to 1e-12. e = 1e-6 is above it and keeps its order:
 * it is held to 1e-8, which is what this case is asked for, not what the
 * floor promises of any other matrix.
 */
TEST(MnaSystemSparseTest, FactorizeRepivotsWhenKeptOrderGrowsItsPivots) {
  const auto STAMP = [](auto& system, double first, double last) {
    system.addMatrixEntry(1, 1, first);
    system.addMatrixEntry(1, 2, 1.0);
    system.addMatrixEntry(2, 1, 1.0);
    system.addMatrixEntry(2, 2, last);
    system.addCurrent(1, 0, 1.0);
    system.addCurrent(2, 0, 2.0);
  };
  struct Case {
    double first;
    double tolerance;
  };
  for (const Case CASE : {Case{1e-20, 1e-12}, Case{1e-9, 1e-12}, Case{1e-6, 1e-8}}) {
    SCOPED_TRACE(CASE.first);
    MnaSystemSparse mna(3);
    STAMP(mna, 1.0, 2.0);
    ASSERT_TRUE(mna.factorize());

    mna.clearStamps();
    STAMP(mna, CASE.first, 1.0);
    ASSERT_TRUE(mna.factorize());
    const auto RESULT = mna.solve();
    ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
    EXPECT_NEAR(RESULT.nodeVoltages[1], 1.0 / (1.0 - CASE.first), CASE.tolerance);
    EXPECT_NEAR(RESULT.nodeVoltages[2], (1.0 - 2.0 * CASE.first) / (1.0 - CASE.first),
                CASE.tolerance);

    // The residual of each row, and a system that never held other factors.
    EXPECT_NEAR(CASE.first * RESULT.nodeVoltages[1] + RESULT.nodeVoltages[2], 1.0, CASE.tolerance);
    EXPECT_NEAR(RESULT.nodeVoltages[1] + RESULT.nodeVoltages[2], 2.0, CASE.tolerance);
    MnaSystemSparse fresh(3);
    STAMP(fresh, CASE.first, 1.0);
    ASSERT_TRUE(fresh.factorize());
    const auto FRESH = fresh.solve();
    ASSERT_TRUE(FRESH.success);
    EXPECT_NEAR(RESULT.nodeVoltages[1], FRESH.nodeVoltages[1], CASE.tolerance);
    EXPECT_NEAR(RESULT.nodeVoltages[2], FRESH.nodeVoltages[2], CASE.tolerance);
  }
}

/**
 * @test factorize(GrowthCheck::LATER) leaves the growth of a kept pivot order
 *       to confirmFactors(), which gives up factors that fail it.
 *
 * The matrices are those of the test above. With e = 1e-20 the kept order
 * returns v = [0, 1] for [1, 1]: that is what an unmeasured factorization
 * can hand back, and why confirmFactors() is owed. It refuses those factors:
 * no solve succeeds until the next factorize(), which pivots anew. With
 * e = 1e-6 the kept order passes and stays.
 */
TEST(MnaSystemSparseTest, GrowthLeftForLaterIsMeasuredByConfirmFactors) {
  const auto STAMP = [](auto& system, double first, double last) {
    system.addMatrixEntry(1, 1, first);
    system.addMatrixEntry(1, 2, 1.0);
    system.addMatrixEntry(2, 1, 1.0);
    system.addMatrixEntry(2, 2, last);
    system.addCurrent(1, 0, 1.0);
    system.addCurrent(2, 0, 2.0);
  };
  using GrowthCheck = MnaSystemSparse::GrowthCheck;

  // Below the floor: usable unmeasured, wrong, and refused when measured.
  {
    MnaSystemSparse mna(3);
    EXPECT_TRUE(mna.confirmFactors()) << "nothing factored, nothing to measure";
    STAMP(mna, 1.0, 2.0);
    ASSERT_TRUE(mna.factorize(GrowthCheck::LATER));
    EXPECT_TRUE(mna.confirmFactors()) << "pivoted anew, nothing to measure";

    mna.clearStamps();
    STAMP(mna, 1e-20, 1.0);
    ASSERT_TRUE(mna.factorize(GrowthCheck::LATER));
    EXPECT_FALSE(mna.tripletsMatch()) << "unmeasured factors are not offered for reuse";
    const auto UNMEASURED = mna.solve();
    ASSERT_TRUE(UNMEASURED.success);
    EXPECT_NEAR(UNMEASURED.nodeVoltages[1], 0.0, 1e-12);

    EXPECT_FALSE(mna.confirmFactors());
    EXPECT_FALSE(mna.isFactorized());
    EXPECT_FALSE(mna.solve().success);
    EXPECT_TRUE(mna.confirmFactors()) << "the refused factors are gone";

    // The stamps are still those of the refused factors.
    ASSERT_TRUE(mna.factorize(GrowthCheck::LATER));
    EXPECT_TRUE(mna.confirmFactors());
    const auto RESULT = mna.solve();
    ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
    EXPECT_NEAR(RESULT.nodeVoltages[1], 1.0, 1e-12);
    EXPECT_NEAR(RESULT.nodeVoltages[2], 1.0, 1e-12);
  }

  // Above the floor: measured once, kept.
  {
    MnaSystemSparse mna(3);
    STAMP(mna, 1.0, 2.0);
    ASSERT_TRUE(mna.factorize());
    mna.clearStamps();
    STAMP(mna, 1e-6, 1.0);
    ASSERT_TRUE(mna.factorize(GrowthCheck::LATER));
    EXPECT_TRUE(mna.confirmFactors());
    EXPECT_TRUE(mna.isFactorized());
    EXPECT_TRUE(mna.tripletsMatch());
    const auto RESULT = mna.solve();
    ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
    EXPECT_NEAR(RESULT.nodeVoltages[1], 1.0 / (1.0 - 1e-6), 1e-8);
  }

  // Measured at once, the default, the same values are pivoted anew.
  {
    MnaSystemSparse mna(3);
    STAMP(mna, 1.0, 2.0);
    ASSERT_TRUE(mna.factorize());
    mna.clearStamps();
    STAMP(mna, 1e-20, 1.0);
    ASSERT_TRUE(mna.factorize());
    EXPECT_TRUE(mna.confirmFactors());
    EXPECT_NEAR(mna.solve().nodeVoltages[1], 1.0, 1e-12);
  }

  // Factors pivoted anew owe no measurement, whatever was left before them:
  // a kept order left unmeasured, then another pattern, which is analysed
  // and pivoted.
  {
    MnaSystemSparse mna(3);
    STAMP(mna, 1.0, 2.0);
    ASSERT_TRUE(mna.factorize());
    mna.clearStamps();
    STAMP(mna, 1e-6, 1.0);
    ASSERT_TRUE(mna.factorize(GrowthCheck::LATER));
    ASSERT_FALSE(mna.tripletsMatch());
    mna.clearStamps();
    STAMP(mna, 1e-6, 1.0);
    mna.addVoltageSource(2, 0, 1.0);
    ASSERT_TRUE(mna.factorize(GrowthCheck::LATER));
    EXPECT_TRUE(mna.tripletsMatch());
  }
}

/**
 * @test clearToStart() returns to the stamps held by holdStampsAsStart(),
 *       of every kind, and what is stamped after adds to them as it would
 *       have after stamping them again.
 *
 * The held part is a source, a resistor stamped directly, one through
 * declared entries and a current; the part that changes is a conductance
 * through an entry declared after the hold, and a current. Three passes
 * with different values are solved beside a system that clears to nothing
 * and stamps both parts each time. The sums are formed in the same order,
 * so the voltages are equal to the last bit.
 */
TEST(MnaSystemSparseTest, ClearToStartReturnsToTheHeldStamps) {
  MnaSystemSparse anew(4);
  MnaSystemSparse held(4);
  const auto UPPER_ANEW = anew.declareConductance(2, 3);
  const auto UPPER_HELD = held.declareConductance(2, 3);
  const auto CONSTANT = [](MnaSystemSparse& mna, const MnaSystemSparse::ConductanceEntries& upper) {
    mna.addVoltageSource(1, 0, 10.0);
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(upper, 5e-4);
    mna.addCurrent(3, 0, 1e-4);
  };

  held.clear();
  CONSTANT(held, UPPER_HELD);
  held.holdStampsAsStart();
  const auto LOWER_ANEW = anew.declareConductance(3, 0);
  const auto LOWER_HELD = held.declareConductance(3, 0);

  for (const double G : {1e-3, 3e-3, 2.5e-4}) {
    SCOPED_TRACE(G);
    anew.clear();
    CONSTANT(anew, UPPER_ANEW);
    anew.addConductance(LOWER_ANEW, G);
    anew.addCurrent(2, 0, G);
    ASSERT_TRUE(anew.factorize());
    const auto EXPECTED = anew.solve();
    ASSERT_TRUE(EXPECTED.success);

    held.clearToStart();
    EXPECT_FALSE(held.isFactorized());
    held.addConductance(LOWER_HELD, G);
    held.addCurrent(2, 0, G);
    ASSERT_TRUE(held.factorize());
    const auto RESULT = held.solve();
    ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
    for (std::size_t net = 1; net < 4; ++net) {
      EXPECT_EQ(RESULT.nodeVoltages[net], EXPECTED.nodeVoltages[net]) << "net " << net;
    }
    EXPECT_EQ(RESULT.branchCurrents[0], EXPECTED.branchCurrents[0]);
  }
  // The circuit is not trivial: the nets sit apart.
  EXPECT_GT(std::abs(held.solve().nodeVoltages[2] - held.solve().nodeVoltages[3]), 1e-2);
}

/**
 * @test clear() goes to nothing whatever is held, a second hold replaces
 *       the first, and with nothing held clearToStart() is clear().
 */
TEST(MnaSystemSparseTest, HeldStartIsReplacedAndLeftAloneByClear) {
  MnaSystemSparse mna(3);
  mna.addVoltageSource(1, 0, 10.0);
  mna.addConductance(1, 2, 1e-3);
  mna.clearToStart();
  EXPECT_EQ(mna.nnz(), 0U);
  EXPECT_EQ(mna.voltageSourceCount(), 0U);

  // Held: 10 V over two equal resistors. The tap is at 5 V.
  stampDivider(mna, 1000.0, 1000.0);
  mna.holdStampsAsStart();
  mna.clearToStart();
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 5.0, TOL);

  // clear() does not bring it back: the same circuit with 3 kOhm below.
  mna.clear();
  EXPECT_EQ(mna.voltageSourceCount(), 0U);
  stampDivider(mna, 1000.0, 3000.0);
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 7.5, TOL);

  // Held again, this circuit replaces the first.
  mna.holdStampsAsStart();
  mna.clearToStart();
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 7.5, TOL);
}

/**
 * @test After clearToStart(), tripletsMatch() holds the new stamps against
 *       those the factors were computed from: as many stamps with another
 *       value are not a match, and the factors' stamps again are.
 */
TEST(MnaSystemSparseTest, TripletsMatchAfterClearToStartComparesWithTheFactorsStamps) {
  MnaSystemSparse mna(3);
  mna.addVoltageSource(1, 0, 10.0);
  mna.addConductance(1, 2, 1e-3);
  mna.holdStampsAsStart();

  mna.clearToStart();
  mna.addConductance(2, 0, 1e-3);
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 5.0, TOL);

  // As many stamps, another value below the tap.
  mna.clearToStart();
  mna.addConductance(2, 0, 1.0 / 3000.0);
  EXPECT_FALSE(mna.tripletsMatch());

  // The stamps of the factors again.
  mna.clearToStart();
  mna.addConductance(2, 0, 1e-3);
  EXPECT_TRUE(mna.tripletsMatch());
}

/** @test The same conductances with the voltage source on another net are another matrix. */
TEST(MnaSystemSparseTest, TripletsMatchFalseWhenVoltageSourceMoved) {
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());

  // 10 V on net 3 in place of net 1. Net 1 then hangs on net 2 alone, and
  // net 2 sits halfway between net 3 and ground.
  const auto SOURCE_ON_NET_3 = [](auto& system) {
    system.addConductance(1, 2, 1e-3);
    system.addConductance(2, 0, 1e-3);
    system.addConductance(2, 3, 1e-3);
    system.addConductance(3, 0, 1e-3);
    system.addVoltageSource(3, 0, 10.0);
  };
  mna.clearStamps();
  SOURCE_ON_NET_3(mna);
  EXPECT_FALSE(mna.tripletsMatch());
  if (mna.tripletsMatch()) {
    mna.updateRhs();
  } else {
    ASSERT_TRUE(mna.factorize());
  }
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;

  EXPECT_NEAR(RESULT.nodeVoltages[1], 5.0, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[2], 5.0, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[3], 10.0, TOL);
  expectMatchesFreshAndDense(RESULT.nodeVoltages, SOURCE_ON_NET_3);
}

/** @test The same conductances with one more voltage source, or one fewer, are another matrix. */
TEST(MnaSystemSparseTest, TripletsMatchFalseWhenVoltageSourceAddedOrRemoved) {
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());

  mna.clearStamps();
  stampLadderA(mna);
  mna.addVoltageSource(3, 0, 1.0);
  EXPECT_FALSE(mna.tripletsMatch());
  ASSERT_TRUE(mna.factorize());
  ASSERT_TRUE(mna.tripletsMatch());

  mna.clearStamps();
  stampLadderA(mna);
  EXPECT_FALSE(mna.tripletsMatch());
}

/** @test A pivot that is zero for the new values under the kept pivot order is pivoted anew. */
TEST(MnaSystemSparseTest, FactorizePivotsAnewWhenKeptOrderMeetsZeroPivot) {
  // Nets 1 and 2 with all four entries stamped. The first matrix is
  // diagonally dominant, so its pivots are the diagonal entries.
  const auto STAMP = [](MnaSystemSparse& system, double diagonal, double offDiagonal) {
    system.addMatrixEntry(1, 1, diagonal);
    system.addMatrixEntry(1, 2, offDiagonal);
    system.addMatrixEntry(2, 1, offDiagonal);
    system.addMatrixEntry(2, 2, diagonal);
    system.addCurrent(1, 0, 3.0);
    system.addCurrent(2, 0, 5.0);
  };
  MnaSystemSparse mna(3);
  STAMP(mna, 1.0, 0.5);
  ASSERT_TRUE(mna.factorize());

  // Same pattern with a zero diagonal: v2 = 3 and v1 = 5, reached only by
  // exchanging the rows.
  mna.clearStamps();
  STAMP(mna, 0.0, 1.0);
  ASSERT_TRUE(mna.factorize());
  EXPECT_TRUE(mna.tripletsMatch());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
  EXPECT_NEAR(RESULT.nodeVoltages[1], 5.0, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[2], 3.0, TOL);
}

/** @test Singular values under the factorized pattern are refused, and the system no longer reads
 * as factorized. */
TEST(MnaSystemSparseTest, FactorizeRefusesSingularValuesUnderSamePattern) {
  const auto STAMP = [](MnaSystemSparse& system, double diagonal, double offDiagonal) {
    system.addMatrixEntry(1, 1, diagonal);
    system.addMatrixEntry(1, 2, offDiagonal);
    system.addMatrixEntry(2, 1, offDiagonal);
    system.addMatrixEntry(2, 2, diagonal);
    system.addCurrent(1, 0, 3.0);
    system.addCurrent(2, 0, 5.0);
  };
  MnaSystemSparse mna(3);
  STAMP(mna, 1.0, 0.5);
  ASSERT_TRUE(mna.factorize());

  // Two equal rows: no pivot order factorizes it.
  mna.clearStamps();
  STAMP(mna, 1.0, 1.0);
  ASSERT_TRUE(mna.isFactorized());
  EXPECT_FALSE(mna.factorize());
  EXPECT_FALSE(mna.isFactorized());
  EXPECT_FALSE(mna.tripletsMatch());
  EXPECT_FALSE(mna.solve().success);

  // The first matrix again: its factors went with the refused
  // factorization, so its stamps match nothing.
  mna.clearStamps();
  STAMP(mna, 1.0, 0.5);
  EXPECT_FALSE(mna.tripletsMatch());
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
  // [1 0.5; 0.5 1] v = [3; 5]: v1 = 2/3, v2 = 14/3.
  EXPECT_NEAR(RESULT.nodeVoltages[1], 2.0 / 3.0, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[2], 14.0 / 3.0, TOL);
}

/** @test A floating net is refused, new or after a factorization, and the next circuit solves. */
TEST(MnaSystemSparseTest, FactorizeRefusesFloatingNetAndRecovers) {
  // Net 3 has no entry at all.
  const auto NET_3_FLOATING = [](MnaSystemSparse& system) {
    system.addConductance(1, 2, 1e-3);
    system.addConductance(2, 0, 1e-3);
    system.addVoltageSource(1, 0, 10.0);
  };
  MnaSystemSparse fresh(4);
  NET_3_FLOATING(fresh);
  EXPECT_FALSE(fresh.factorize());
  EXPECT_FALSE(fresh.isFactorized());

  // clearStamps() leaves the system reading as factorized until the refusal.
  MnaSystemSparse mna(4);
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());
  mna.clearStamps();
  NET_3_FLOATING(mna);
  ASSERT_TRUE(mna.isFactorized());
  EXPECT_FALSE(mna.factorize());
  EXPECT_FALSE(mna.isFactorized());
  EXPECT_FALSE(mna.tripletsMatch());
  EXPECT_FALSE(mna.solve().success);

  mna.clear();
  stampLadderA(mna);
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
  EXPECT_NEAR(RESULT.nodeVoltages[2], 4.0, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[3], 2.0, TOL);
}

/* ----------------------------- Declared Entries ----------------------------- */

/** @test A circuit stamped through declared entries solves as the same circuit stamped directly */
TEST(MnaSystemSparseTest, DeclaredEntriesSolveAsDirectStamps) {
  // 12 V -- 1k -- net 2 -- 2k -- net 3 -- 3k -- ground, with a controlled
  // source: 1 mS times the voltage of net 2, drawn from net 3 to ground.
  const auto DIRECT = [](MnaSystemSparse& mna, double gm) {
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 3, 5e-4);
    mna.addConductance(3, 0, 1.0 / 3000.0);
    mna.addMatrixEntry(3, 2, gm);
    mna.addVoltageSource(1, 0, 12.0);
  };

  MnaSystemSparse direct(4);
  MnaSystemSparse declared(4);
  const auto G12 = declared.declareConductance(1, 2);
  const auto G23 = declared.declareConductance(2, 3);
  const auto G30 = declared.declareConductance(3, 0);
  const auto GM = declared.declareEntry(3, 2);

  // The first pass factorizes in full and the second, with another gm,
  // keeps the pivot order. The third repeats the second's values: after a
  // kept order the entry values are not held for comparison, so it is
  // factorized again and does not take updateRhs().
  int pass = 0;
  for (const double GM_VALUE : {1e-3, 2e-3, 2e-3}) {
    direct.clearStamps();
    DIRECT(direct, GM_VALUE);
    ASSERT_TRUE(direct.factorize());
    const auto EXPECTED = direct.solve();
    ASSERT_TRUE(EXPECTED.success);

    declared.clearStamps();
    declared.addConductance(G12, 1e-3);
    declared.addConductance(G23, 5e-4);
    declared.addConductance(G30, 1.0 / 3000.0);
    declared.addToEntry(GM, GM_VALUE);
    declared.addVoltageSource(1, 0, 12.0);
    EXPECT_FALSE(declared.tripletsMatch()) << "pass " << pass;
    ASSERT_TRUE(declared.factorize());
    ++pass;
    const auto RESULT = declared.solve();
    ASSERT_TRUE(RESULT.success);
    for (std::size_t net = 1; net < 4; ++net) {
      EXPECT_NEAR(RESULT.nodeVoltages[net], EXPECTED.nodeVoltages[net], TOL) << "gm " << GM_VALUE;
    }
  }
}

/** @test Declared and direct stamps on the same position add up */
TEST(MnaSystemSparseTest, DeclaredAndDirectStampsAddUp) {
  // Divider with its lower leg split in two halves of conductance.
  MnaSystemSparse mna(3);
  const auto LOWER = mna.declareConductance(2, 0);
  for (int pass = 0; pass < 2; ++pass) {
    mna.clearStamps();
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 0, 5e-4);
    mna.addConductance(LOWER, 5e-4);
    mna.addVoltageSource(1, 0, 10.0);
    ASSERT_TRUE(mna.factorize());
    const auto RESULT = mna.solve();
    ASSERT_TRUE(RESULT.success);
    EXPECT_NEAR(RESULT.nodeVoltages[2], 5.0, TOL) << "pass " << pass;
  }
}

/** @test The same position declared twice is one entry; a position on ground is discarded */
TEST(MnaSystemSparseTest, DeclareEntryMergesPositionsAndDiscardsGround) {
  MnaSystemSparse mna(3);
  const auto FIRST = mna.declareEntry(1, 2);
  EXPECT_EQ(mna.declareEntry(1, 2), FIRST);
  EXPECT_NE(mna.declareEntry(2, 1), FIRST);
  EXPECT_EQ(mna.nnz(), 2U);

  const auto ON_GROUND = mna.declareEntry(0, 2);
  EXPECT_EQ(mna.declareEntry(2, 0), ON_GROUND);
  EXPECT_EQ(mna.nnz(), 2U);
}

/** @test An entry declared after a factorization joins the pattern */
TEST(MnaSystemSparseTest, EntryDeclaredAfterFactorizationJoinsPattern) {
  MnaSystemSparse mna(4);
  const auto STAMP_CHAIN = [&mna] {
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(2, 0, 1e-3);
    mna.addConductance(3, 0, 1e-3);
    mna.addVoltageSource(1, 0, 9.0);
  };
  STAMP_CHAIN();
  ASSERT_TRUE(mna.factorize());

  // Net 3 now also hangs on net 2: three equal resistors meet there.
  const auto BRIDGE = mna.declareConductance(2, 3);
  mna.clearStamps();
  STAMP_CHAIN();
  mna.addConductance(BRIDGE, 1e-3);
  ASSERT_TRUE(mna.factorize());
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success);
  // Net 2 sees 1k to the source and 1k parallel 2k to ground: 9 * 2/5.
  EXPECT_NEAR(RESULT.nodeVoltages[2], 3.6, TOL);
  EXPECT_NEAR(RESULT.nodeVoltages[3], 1.8, TOL);
}

/** @test A changed entry value is a changed matrix; unchanged ones leave the factors to serve a new
 * right-hand side */
TEST(MnaSystemSparseTest, TripletsMatchSeesDeclaredEntryValues) {
  MnaSystemSparse mna(3);
  const auto LOWER = mna.declareConductance(2, 0);
  const auto STAMP = [&](double g, double volts) {
    mna.clearStamps();
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(LOWER, g);
    mna.addVoltageSource(1, 0, volts);
  };
  STAMP(1e-3, 10.0);
  ASSERT_TRUE(mna.factorize());
  STAMP(1e-3, 10.0);
  EXPECT_TRUE(mna.tripletsMatch());
  // The same matrix with another source value: the factors serve, and the
  // equal divider puts the tap at half of it.
  STAMP(1e-3, 4.0);
  ASSERT_TRUE(mna.tripletsMatch());
  mna.updateRhs();
  const auto RESULT = mna.solve();
  ASSERT_TRUE(RESULT.success) << RESULT.errorMessage;
  EXPECT_NEAR(RESULT.nodeVoltages[2], 2.0, TOL);
  STAMP(3e-3, 10.0);
  EXPECT_FALSE(mna.tripletsMatch());
}

/**
 * @test A conductance from a net to itself stamps nothing, declared or
 *       stamped by its nets: it carries no current, so the tap it sits on
 *       stays at the source's voltage.
 */
TEST(MnaSystemSparseTest, ConductanceFromANetToItselfStampsNothing) {
  const auto TAP = [](bool declared) {
    MnaSystemSparse mna(3);
    mna.addVoltageSource(1, 0, 10.0);
    mna.addConductance(1, 2, 1e-3);
    if (declared) {
      mna.addConductance(mna.declareConductance(2, 2), 1e-3);
    } else {
      mna.addConductance(2, 2, 1e-3);
    }
    EXPECT_TRUE(mna.factorize());
    return mna.solve().nodeVoltages[2];
  };
  // Loaded as by 1 kohm to ground the tap would be at 5 V.
  EXPECT_NEAR(TAP(false), 10.0, TOL);
  EXPECT_NEAR(TAP(true), 10.0, TOL);
}

/**
 * @test The matrix-vector product takes declared entries with the stamps:
 *       a divider whose lower resistor is declared multiplies as one
 *       stamped by its nets does.
 */
TEST(MnaSystemSparseTest, MatvecIncludesDeclaredEntries) {
  const auto PRODUCT = [](bool declared) {
    MnaSystemSparse mna(3);
    mna.addConductance(1, 2, 1e-3);
    if (declared) {
      mna.addConductance(mna.declareConductance(2, 0), 3e-3);
    } else {
      mna.addConductance(2, 0, 3e-3);
    }
    mna.addVoltageSource(1, 0, 10.0);
    const std::vector<double> X = {0.0, 10.0, 2.5, -7.5e-3};
    std::vector<double> ax(4, 0.0);
    mna.computeMatvec(X.data(), ax.data(), ax.size());
    return ax;
  };
  const auto BY_NETS = PRODUCT(false);
  const auto DECLARED = PRODUCT(true);
  ASSERT_EQ(BY_NETS.size(), DECLARED.size());
  for (std::size_t i = 0; i < BY_NETS.size(); ++i) {
    EXPECT_DOUBLE_EQ(DECLARED[i], BY_NETS[i]) << "row " << i;
  }
  // Net 2's row: -1 mS * 10 V + (1 mS + 3 mS) * 2.5 V.
  EXPECT_NEAR(DECLARED[2], 0.0, 1e-15);
  EXPECT_NEAR(BY_NETS[2], 0.0, 1e-15);
}

/**
 * @test After a factorization that kept its pivot order, stamps equal to
 *       those of the full factorization before it do not match: the factors
 *       in hand are of the values between.
 */
TEST(MnaSystemSparseTest, KeptOrderFactorsDoNotMatchEarlierEntryValues) {
  MnaSystemSparse mna(3);
  const auto LOWER = mna.declareConductance(2, 0);
  const auto STAMP = [&](double g) {
    mna.clearStamps();
    mna.addConductance(1, 2, 1e-3);
    mna.addConductance(LOWER, g);
    mna.addVoltageSource(1, 0, 10.0);
  };
  STAMP(1e-3);
  ASSERT_TRUE(mna.factorize());
  STAMP(3e-3);
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 2.5, TOL);

  STAMP(1e-3);
  EXPECT_FALSE(mna.tripletsMatch());
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 5.0, TOL);
}

/**
 * @test An entry declared after stamps were held starts each pass from
 *       zero: what one pass stamped through it is not in the next.
 */
TEST(MnaSystemSparseTest, EntryDeclaredSinceTheHoldStartsFromZero) {
  MnaSystemSparse mna(3);
  mna.addConductance(1, 2, 1e-3);
  mna.addVoltageSource(1, 0, 10.0);
  mna.holdStampsAsStart();
  const auto LOWER = mna.declareConductance(2, 0);

  mna.clearToStart();
  mna.addConductance(LOWER, 1e-3);
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 5.0, TOL);

  mna.clearToStart();
  mna.addConductance(LOWER, 3e-3);
  ASSERT_TRUE(mna.factorize());
  EXPECT_NEAR(mna.solve().nodeVoltages[2], 2.5, TOL);
}

/**
 * @test Every system has a serial of its own, one built where another was
 *       destroyed included, and none has 0.
 */
TEST(MnaSystemSparseTest, SerialTellsSystemsApart) {
  std::vector<std::uint64_t> serials;
  for (int i = 0; i < 3; ++i) {
    // Each of these is built in the storage the one before it left.
    const MnaSystemSparse SYSTEM(3);
    serials.push_back(SYSTEM.serial());
  }
  const MnaSystemSparse OTHER(3);
  serials.push_back(OTHER.serial());
  for (std::size_t a = 0; a < serials.size(); ++a) {
    EXPECT_NE(serials[a], 0U);
    for (std::size_t b = a + 1; b < serials.size(); ++b) {
      EXPECT_NE(serials[a], serials[b]) << a << " and " << b;
    }
  }
}

/* ----------------------------- Row Scaling and Factor Statistics ----------------------------- */

/**
 * @test The divider solves to the same voltage with each row scaling.
 *
 * 10 V across 1 kOhm and 3 kOhm: the tap is at 7.5 V, by the divider rule.
 */
TEST(MnaSystemSparseTest, EveryRowScalingSolvesTheDivider) {
  for (const auto SCALING :
       {MnaSystemSparse::RowScaling::NONE, MnaSystemSparse::RowScaling::ROW_SUM,
        MnaSystemSparse::RowScaling::ROW_MAX}) {
    MnaSystemSparse mna(3);
    mna.setRowScaling(SCALING);
    stampDivider(mna, 1000.0, 3000.0);
    ASSERT_TRUE(mna.factorize());
    const auto RESULT = mna.solve();
    ASSERT_TRUE(RESULT.success);
    EXPECT_NEAR(RESULT.nodeVoltages[2], 7.5, TOL);
  }
}

/**
 * @test Row scaling keeps a row of small entries beside a row with a large
 *       one, and without it that row is lost: the setting reaches KLU.
 *
 * [[1, 1e20], [1, 1]] with the right-hand side [1e20 + 1, 2] has the
 * solution [1, 1]. Unscaled, the first column's pivot is taken from the
 * first row, the second row becomes [0, 1 - 1e20] and its own entries are
 * below the rounding of that: the answer is [0, 1], which satisfies the
 * first row and misses the second by 1. With either scaling the first row
 * is divided down, the pivot comes from the second row and the answer is
 * [1, 1]. The unscaled result is asserted because it is what tells the
 * settings apart, not as a behaviour to keep. The two scalings are not
 * told apart from each other here.
 */
TEST(MnaSystemSparseTest, RowScalingKeepsASmallRowBesideALargeOne) {
  const auto SOLVE = [](MnaSystemSparse::RowScaling scaling) {
    MnaSystemSparse mna(3);
    mna.setRowScaling(scaling);
    mna.addMatrixEntry(1, 1, 1.0);
    mna.addMatrixEntry(1, 2, 1e20);
    mna.addMatrixEntry(2, 1, 1.0);
    mna.addMatrixEntry(2, 2, 1.0);
    mna.addCurrent(1, 0, 1e20 + 1.0);
    mna.addCurrent(2, 0, 2.0);
    EXPECT_TRUE(mna.factorize());
    return mna.solve().nodeVoltages;
  };
  for (const auto SCALING :
       {MnaSystemSparse::RowScaling::ROW_SUM, MnaSystemSparse::RowScaling::ROW_MAX}) {
    const auto V = SOLVE(SCALING);
    EXPECT_NEAR(V[1], 1.0, 1e-12);
    EXPECT_NEAR(V[2], 1.0, 1e-12);
  }
  const auto UNSCALED = SOLVE(MnaSystemSparse::RowScaling::NONE);
  EXPECT_NEAR(UNSCALED[1], 0.0, 1e-12);
  EXPECT_NEAR(UNSCALED[2], 1.0, 1e-12);
}

/**
 * @test Changing the scaling after a factorization takes effect on the next
 *       one, which pivots under the new setting.
 *
 * The matrix of RowScalingKeepsASmallRowBesideALargeOne, factorized scaled
 * and then unscaled in one system. The second factorization gives the
 * unscaled answer [0, 1], as a system that never scaled does; the pivot
 * order chosen under scaling would have given [1, 1] again. The unscaled
 * result is asserted because it tells the two apart.
 */
TEST(MnaSystemSparseTest, RowScalingChangedBetweenFactorizations) {
  MnaSystemSparse mna(3);
  const auto STAMP = [&mna] {
    mna.clearStamps();
    mna.addMatrixEntry(1, 1, 1.0);
    mna.addMatrixEntry(1, 2, 1e20);
    mna.addMatrixEntry(2, 1, 1.0);
    mna.addMatrixEntry(2, 2, 1.0);
    mna.addCurrent(1, 0, 1e20 + 1.0);
    mna.addCurrent(2, 0, 2.0);
  };
  STAMP();
  ASSERT_TRUE(mna.factorize());
  const auto SCALED = mna.solve().nodeVoltages;
  EXPECT_NEAR(SCALED[1], 1.0, 1e-12);
  EXPECT_NEAR(SCALED[2], 1.0, 1e-12);

  mna.setRowScaling(MnaSystemSparse::RowScaling::NONE);
  STAMP();
  ASSERT_TRUE(mna.factorize());
  const auto UNSCALED = mna.solve().nodeVoltages;
  EXPECT_NEAR(UNSCALED[1], 0.0, 1e-12);
  EXPECT_NEAR(UNSCALED[2], 1.0, 1e-12);
}

/**
 * @test Factor statistics are zero before a factorization and describe the matrix after.
 *
 * The system has a row for each of its three nets, ground included, and
 * one for the source: four rows.
 */
TEST(MnaSystemSparseTest, FactorStatisticsDescribeTheFactoredMatrix) {
  MnaSystemSparse mna(3);
  EXPECT_EQ(mna.factorStatistics().dimension, 0U);

  stampDivider(mna, 1000.0, 3000.0);
  ASSERT_TRUE(mna.factorize());
  const auto STATS = mna.factorStatistics();
  EXPECT_EQ(STATS.dimension, 4U);
  // The ground row's diagonal, the four entries of the upper resistor (the
  // lower one adds to one of them), and the source's row and column.
  EXPECT_EQ(STATS.matrixEntries, 7U);
  EXPECT_GE(STATS.factorEntries, STATS.dimension);
  EXPECT_GE(STATS.blocks, 1U);
  EXPECT_LE(STATS.largestBlock, STATS.dimension);
}

/**
 * @test The factor entries count what lies between the diagonal blocks.
 *
 * Two nets with a unit diagonal each are three blocks of one row with
 * ground's. An entry from net 2 into net 1's row joins no block: it is one
 * more factor entry and nothing else changes.
 */
TEST(MnaSystemSparseTest, FactorStatisticsCountEntriesBetweenBlocks) {
  const auto STATISTICS = [](bool coupled) {
    MnaSystemSparse mna(3);
    mna.addMatrixEntry(1, 1, 1.0);
    mna.addMatrixEntry(2, 2, 1.0);
    if (coupled) {
      mna.addMatrixEntry(1, 2, 1.0);
    }
    EXPECT_TRUE(mna.factorize());
    return mna.factorStatistics();
  };
  const auto APART = STATISTICS(false);
  const auto COUPLED = STATISTICS(true);
  EXPECT_EQ(APART.blocks, 3U);
  EXPECT_EQ(COUPLED.blocks, 3U);
  EXPECT_EQ(COUPLED.largestBlock, 1U);
  EXPECT_EQ(COUPLED.matrixEntries, APART.matrixEntries + 1);
  EXPECT_EQ(COUPLED.factorEntries, APART.factorEntries + 1);
}
