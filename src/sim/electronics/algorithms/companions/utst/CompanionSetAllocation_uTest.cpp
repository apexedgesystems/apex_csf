/**
 * @file CompanionSetAllocation_uTest.cpp
 * @brief What the companion set documents as allocation-free allocates
 *        nothing under the conditions its notes give.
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

#include "src/sim/electronics/algorithms/companions/inc/CompanionModels.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include "src/sim/electronics/algorithms/mna/utst/support/CountedAllocation.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

using sim::electronics::algorithms::companions::CompanionSet;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::testing::AllocationCount;
using sim::electronics::testing::allocationCountAvailable;

namespace {

constexpr std::size_t NETS = 12;
constexpr double DT = 1e-6;

/** @brief A capacitor from each net but the last to the next and an inductor from each to ground.
 */
CompanionSet chain() {
  CompanionSet set;
  for (unsigned net = 1; net + 1 < NETS; ++net) {
    set.addCapacitor(net, net + 1, 1e-9);
    set.addInductor(net, 0, 1e-3);
  }
  return set;
}

} // namespace

/* ----------------------------- Tests ----------------------------- */

/**
 * @test After its first call for a system, stampAllDeclared allocates
 *       nothing while no companion is moved; the call after one is moved
 *       to nets it has no entries between declares them, which allocates.
 */
TEST(CompanionSetAllocationTest, DeclaredStampAllocatesOnlyWhenItDeclares) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  CompanionSet set = chain();
  MnaSystemSparse mna(NETS);
  set.stampAllDeclared(mna, DT);

  for (int pass = 0; pass < 2; ++pass) {
    mna.clear();
    AllocationCount count;
    set.stampAllDeclared(mna, DT);
    EXPECT_EQ(AllocationCount::stop(), 0U) << "pass " << pass;
  }

  set.capacitor(0).negNet = NETS - 1;
  mna.clear();
  {
    AllocationCount count;
    set.stampAllDeclared(mna, DT);
    EXPECT_GT(AllocationCount::stop(), 0U);
  }
  mna.clear();
  AllocationCount count;
  set.stampAllDeclared(mna, DT);
  EXPECT_EQ(AllocationCount::stop(), 0U);
}

/**
 * @test Into a system with room for the stamps, stampAllHeld allocates on
 *       its first call, for its record, and on none after it; updateAllHeld
 *       allocates nothing.
 */
TEST(CompanionSetAllocationTest, HeldStampAndUpdateAllocateNothingOnceTheRecordHasRoom) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  CompanionSet set = chain();
  MnaSystemSparse mna(NETS);
  // The stamps go by net: one pass gives the system room for them.
  set.stampAll(mna, DT);
  const std::vector<double> SOLVED(NETS, 1.0);

  mna.clear();
  {
    AllocationCount count;
    set.stampAllHeld(mna, DT);
    EXPECT_GT(AllocationCount::stop(), 0U);
  }
  for (int pass = 0; pass < 2; ++pass) {
    AllocationCount count;
    set.updateAllHeld(SOLVED);
    mna.clear();
    set.stampAllHeld(mna, DT);
    EXPECT_EQ(AllocationCount::stop(), 0U) << "pass " << pass;
  }
}

/**
 * @test stampAllDeclaredHeld allocates on its first call, for its record
 *       and its entries, and on none after it while no companion is moved;
 *       updateAllHeld allocates nothing.
 */
TEST(CompanionSetAllocationTest, DeclaredHeldStampAllocatesOnlyOnItsFirstCall) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  CompanionSet set = chain();
  MnaSystemSparse mna(NETS);
  const std::vector<double> SOLVED(NETS, 1.0);
  {
    AllocationCount count;
    set.stampAllDeclaredHeld(mna, DT);
    EXPECT_GT(AllocationCount::stop(), 0U);
  }
  for (int pass = 0; pass < 2; ++pass) {
    AllocationCount count;
    set.updateAllHeld(SOLVED);
    mna.clear();
    set.stampAllDeclaredHeld(mna, DT);
    EXPECT_EQ(AllocationCount::stop(), 0U) << "pass " << pass;
  }
}

/**
 * @test A held stamp after a companion is added allocates, for the record's and the
 *       entries' growth, and the ones after it do not.
 */
TEST(CompanionSetAllocationTest, HeldStampsAllocateAgainOnlyForACompanionAdded) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  CompanionSet set = chain();
  MnaSystemSparse mna(NETS);
  const std::vector<double> SOLVED(NETS, 1.0);
  set.stampAllDeclaredHeld(mna, DT);
  set.updateAllHeld(SOLVED);

  set.addCapacitor(1, NETS - 1, 1e-9);
  mna.clear();
  {
    AllocationCount count;
    set.stampAllDeclaredHeld(mna, DT);
    EXPECT_GT(AllocationCount::stop(), 0U);
  }
  for (int pass = 0; pass < 2; ++pass) {
    AllocationCount count;
    set.updateAllHeld(SOLVED);
    mna.clear();
    set.stampAllDeclaredHeld(mna, DT);
    EXPECT_EQ(AllocationCount::stop(), 0U) << "pass " << pass;
  }
}

/**
 * @test keepHistory allocates on its first call and on the first after a companion is
 *       added, and on none between; restoreHistory allocates nothing.
 */
TEST(CompanionSetAllocationTest, KeptHistoryAllocatesOnlyWhenTheSetHasGrown) {
  if (!allocationCountAvailable()) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  CompanionSet set = chain();
  {
    AllocationCount count;
    set.keepHistory();
    EXPECT_GT(AllocationCount::stop(), 0U);
  }
  for (int pass = 0; pass < 2; ++pass) {
    AllocationCount count;
    set.restoreHistory();
    set.keepHistory();
    EXPECT_EQ(AllocationCount::stop(), 0U) << "pass " << pass;
  }
  // Room for the companion is made before the count starts: only the keep is measured.
  for (unsigned extra = 0; extra < 64; ++extra) {
    set.addCapacitor(1, 2, 1e-9);
  }
  {
    AllocationCount count;
    set.keepHistory();
    EXPECT_GT(AllocationCount::stop(), 0U);
  }
  AllocationCount count;
  set.restoreHistory();
  set.keepHistory();
  EXPECT_EQ(AllocationCount::stop(), 0U);
}
