/**
 * @file Companions_pTest.cpp
 * @brief Performance tests for reactive element companion models.
 *
 * Companion models discretize capacitors and inductors for transient simulation.
 * Each timestep evaluates geq (equivalent conductance) and ieq (equivalent current)
 * then stamps into the MNA system. This is the per-timestep overhead for reactive
 * elements.
 *
 * Usage:
 *   ./Companions_PTEST --csv results.csv
 *   ./Companions_PTEST --quick
 */

#include "src/bench/inc/Perf.hpp"
#include "src/sim/electronics/algorithms/companions/inc/CompanionModels.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace ub = vernier::bench;
using sim::electronics::algorithms::companions::CapacitorCompanion;
using sim::electronics::algorithms::companions::CompanionSet;
using sim::electronics::algorithms::companions::InductorCompanion;
using sim::electronics::algorithms::transient::IntegrationMethod;

/* ----------------------------- Companion Evaluation ----------------------------- */

/**
 * @brief Capacitor companion geq+ieq evaluation throughput.
 *
 * Simulates 100 capacitors being evaluated at each timestep (typical for a
 * medium-complexity circuit with decoupling caps).
 */
PERF_TEST(CompanionPerf, CapacitorGeqIeq_100) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 100;
  const double DT = 1e-6;
  std::vector<CapacitorCompanion> caps(COUNT);
  for (std::size_t i = 0; i < COUNT; ++i) {
    caps[i].posNet = static_cast<uint32_t>(i + 1);
    caps[i].negNet = 0;
    caps[i].capacitance = 1e-6 * (1.0 + static_cast<double>(i) * 0.01);
    caps[i].prevVoltage = 2.5;
  }

  volatile double sink = 0.0;

  std::printf("\n=== Capacitor Companion geq+ieq (%zu caps, BE) ===\n", COUNT);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      double sum = 0.0;
      for (auto& c : caps) {
        sum += c.geq(DT, IntegrationMethod::BACKWARD_EULER);
        sum += c.ieq(DT, IntegrationMethod::BACKWARD_EULER);
      }
      sink = sum;
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        double sum = 0.0;
        for (auto& c : caps) {
          sum += c.geq(DT, IntegrationMethod::BACKWARD_EULER);
          sum += c.ieq(DT, IntegrationMethod::BACKWARD_EULER);
        }
        sink = sum;
      },
      "cap_geq_ieq_100");

  double perCap = result.stats.median * 1000.0 / COUNT;
  std::printf("  %zu caps: %8.0f batches/s  (%.1f ns/cap)\n", COUNT, result.callsPerSecond, perCap);
}

/**
 * @brief CompanionSet stamp throughput (caps + inductors into MNA).
 */
PERF_TEST(CompanionPerf, CompanionSetStamp_50) {
  UB_PERF_GUARD(perf);

  const std::size_t NUM_CAPS = 40;
  const std::size_t NUM_INDS = 10;
  const double DT = 1e-6;

  CompanionSet set;
  for (std::size_t i = 0; i < NUM_CAPS; ++i) {
    set.addCapacitor(static_cast<uint32_t>(i + 1), 0, 1e-6);
    set.capacitor(i).prevVoltage = 2.5;
  }
  for (std::size_t i = 0; i < NUM_INDS; ++i) {
    set.addInductor(static_cast<uint32_t>(NUM_CAPS + i + 1), 0, 1e-3);
    set.inductor(i).prevCurrent = 0.1;
  }

  volatile double sink = 0.0;

  std::printf("\n=== CompanionSet stamp (%zu caps + %zu inductors, BE) ===\n", NUM_CAPS, NUM_INDS);

  sim::electronics::algorithms::mna::MnaSystem mna(NUM_CAPS + NUM_INDS + 1);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      mna.clear();
      set.stampAll(mna, DT, IntegrationMethod::BACKWARD_EULER);
      sink = 1.0;
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        mna.clear();
        set.stampAll(mna, DT, IntegrationMethod::BACKWARD_EULER);
        sink = 1.0;
      },
      "set_stamp_50");

  double perElement = result.stats.median * 1000.0 / (NUM_CAPS + NUM_INDS);
  std::printf("  %zu elements: %8.0f batches/s  (%.1f ns/element)\n", NUM_CAPS + NUM_INDS,
              result.callsPerSecond, perElement);
}

/* ----------------------------- Stamping Into a Sparse System ----------------------------- */

namespace {

using sim::electronics::algorithms::mna::MnaSystemSparse;

/**
 * @brief Whether a companion set stamps a sparse system through declared entries.
 *
 * Asked so that the file also builds against a library without that member:
 * one source then measures a build with it against one without.
 */
template <typename Set>
constexpr bool HAS_DECLARED_STAMP =
    requires(Set& set, MnaSystemSparse& mna) { set.stampAllDeclared(mna, 1e-6); };

/**
 * @brief A sparse system assembled from a companion set alone, factorized
 *        and solved, on every pass.
 *
 * Net `nets - 1` is held by a source whose value differs on every pass. A
 * capacitor of 1 nF joins each net to the next and each of nets 1 to
 * `nets - 2` to ground; every tenth net down from the source has an inductor
 * of 1 mH to ground. `declared`: the set stamps through entries it declares
 * on its first pass; otherwise through triplets the system sorts into its
 * matrix on every pass. Every pass is checked: it solved and the source's
 * net holds the value it was given.
 */
template <typename Set>
void runSparseStampCase(std::size_t nets, bool declared, const char* label) {
  if constexpr (!HAS_DECLARED_STAMP<Set>) {
    if (declared) {
      GTEST_SKIP() << "This companion set has no stamp through declared entries.";
    }
  }
  UB_PERF_GUARD(perf);
  constexpr double STEP = 1e-6;
  const auto SOURCE_NET = static_cast<std::uint32_t>(nets - 1);
  Set set;
  for (std::uint32_t net = 1; net < SOURCE_NET; ++net) {
    set.capacitor(set.addCapacitor(net, net + 1, 1e-9)).prevVoltage = 0.25;
    set.capacitor(set.addCapacitor(net, 0, 1e-9)).prevVoltage = 2.5;
    if (net % 10 == 0) {
      set.inductor(set.addInductor(net, 0, 1e-3)).prevCurrent = 0.001;
    }
  }
  MnaSystemSparse mna(nets);
  std::vector<double> nodeV(nets, 0.0);
  std::vector<double> branchI(1, 0.0);

  std::size_t count = 0;
  std::size_t failed = 0;
  double worst = 0.0;
  const auto PASS = [&](double supply) {
    mna.clear();
    if constexpr (HAS_DECLARED_STAMP<Set>) {
      if (declared) {
        set.stampAllDeclared(mna, STEP, IntegrationMethod::TRAPEZOIDAL);
      } else {
        set.stampAll(mna, STEP, IntegrationMethod::TRAPEZOIDAL);
      }
    } else {
      set.stampAll(mna, STEP, IntegrationMethod::TRAPEZOIDAL);
    }
    mna.addVoltageSource(SOURCE_NET, 0, supply);
    return mna.factorize() && mna.solveInto(nodeV.data(), branchI.data());
  };
  const auto BODY = [&] {
    const double SUPPLY = 5.0 + 0.001 * static_cast<double>(count % 1000);
    failed += PASS(SUPPLY) ? 0U : 1U;
    worst = std::max(worst, std::fabs(nodeV[SOURCE_NET] - SUPPLY));
    ++count;
  };

  perf.warmup(BODY);
  const auto RESULT = perf.throughputLoop(BODY, label);

  EXPECT_EQ(failed, 0U);
  EXPECT_LT(worst, 1e-9);
  EXPECT_TRUE(PASS(5.0));
  std::printf("  %s: %8.0f passes/s  (%.3f us/pass); %zu elements, %zu passes, %zu failed; "
              "at 5 V: V(1) %.17g\n",
              label, RESULT.callsPerSecond, 1e6 / RESULT.callsPerSecond,
              set.capacitorCount() + set.inductorCount(), count, failed, nodeV[1]);
}

} // namespace

/** @brief A 150-net system assembled from the set through triplets. */
PERF_TEST(CompanionSparseStamp, Triplets_150net) {
  std::printf(
      "\n=== CompanionSet into a sparse system: stamp, factorize, solve (trapezoidal) ===\n");
  runSparseStampCase<CompanionSet>(150, /*declared=*/false, "set_sparse_triplets_150");
}

/** @brief A 150-net system assembled from the set through declared entries. */
PERF_TEST(CompanionSparseStamp, DeclaredEntries_150net) {
  runSparseStampCase<CompanionSet>(150, /*declared=*/true, "set_sparse_entries_150");
}

/** @brief A 1024-net system assembled from the set through triplets. */
PERF_TEST(CompanionSparseStamp, Triplets_1024net) {
  runSparseStampCase<CompanionSet>(1024, /*declared=*/false, "set_sparse_triplets_1024");
}

/** @brief A 1024-net system assembled from the set through declared entries. */
PERF_TEST(CompanionSparseStamp, DeclaredEntries_1024net) {
  runSparseStampCase<CompanionSet>(1024, /*declared=*/true, "set_sparse_entries_1024");
}

PERF_MAIN()
