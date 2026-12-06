/**
 * @file MnaAllocation_uTest.cpp
 * @brief The solves documented as allocation-free allocate nothing, from the
 *        first one after their setup.
 *
 * The global operator new of this binary counts while a test has it armed.
 * These tests are a binary of their own for that reason.
 *
 * Notes:
 *  - The thread sanitizer supplies the global allocation functions of every
 *    binary it instruments, and a second definition does not link. In that
 *    build the replacement is absent, allocationCountAvailable() is false
 *    and every case skips.
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include "src/sim/electronics/algorithms/mna/utst/support/CountedAllocation.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

using sim::electronics::algorithms::mna::MnaSolveWorkspace;
using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::testing::AllocationCount;
using sim::electronics::testing::allocationCountAvailable;

namespace {

/** @brief A ladder of `nets` nets: 1 kohm between neighbours and 2 kohm to ground, a source on
 * net 1. */
template <class System> void stampLadder(System& mna, std::size_t nets, double volts) {
  for (unsigned net = 1; net < nets; ++net) {
    if (net + 1 < nets) {
      mna.addConductance(net, net + 1, 1e-3);
    }
    mna.addConductance(net, 0, 0.5e-3);
  }
  mna.addVoltageSource(1, 0, volts);
}

constexpr std::size_t NETS = 40;

} // namespace

/* ----------------------------- Tests ----------------------------- */

/**
 * @test After one factorize(), restamping the same matrix with another
 *       supply, matching it, rebuilding the right-hand side and solving
 *       allocate nothing, the first time as the second.
 */
TEST(MnaAllocationTest, SparseRightHandSidePathAllocatesNothingFromTheFirstSolve) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  MnaSystemSparse mna(NETS);
  stampLadder(mna, NETS, 10.0);
  ASSERT_TRUE(mna.factorize());
  std::vector<double> voltages(NETS);
  std::vector<double> currents(1);

  for (const double VOLTS : {20.0, 5.0}) {
    AllocationCount count;
    mna.clearStamps();
    stampLadder(mna, NETS, VOLTS);
    const bool MATCHED = mna.tripletsMatch();
    if (MATCHED) {
      mna.updateRhs();
    }
    const bool SOLVED = MATCHED && mna.solveInto(voltages.data(), currents.data());
    const std::size_t COUNT = AllocationCount::stop();

    ASSERT_TRUE(MATCHED);
    ASSERT_TRUE(SOLVED);
    EXPECT_EQ(COUNT, 0U) << "supply " << VOLTS;
    EXPECT_NEAR(voltages[1], VOLTS, 1e-9);
  }
}

#if COMPAT_HAVE_LAPACKE
/**
 * @test With LAPACKE, clearing, stamping and solving a dense system into a
 *       prepared workspace allocate nothing, the first time as the second.
 */
TEST(MnaAllocationTest, DenseSolveIntoPreparedWorkspaceAllocatesNothing) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  MnaSystem mna(NETS);
  MnaSolveWorkspace workspace;
  workspace.prepare(NETS + 1);
  std::vector<double> voltages(NETS);
  std::vector<double> currents(1);
  // Stamped once in setup, so that the list of sources has its storage.
  stampLadder(mna, NETS, 10.0);

  for (const double VOLTS : {20.0, 5.0}) {
    AllocationCount count;
    mna.clear();
    stampLadder(mna, NETS, VOLTS);
    const bool SOLVED = mna.solveInto(workspace, voltages.data(), currents.data());
    const std::size_t COUNT = AllocationCount::stop();

    ASSERT_TRUE(SOLVED);
    EXPECT_EQ(COUNT, 0U) << "supply " << VOLTS;
    EXPECT_NEAR(voltages[1], VOLTS, 1e-9);
  }
}
#endif
