/**
 * @file Mna_pTest.cpp
 * @brief Performance tests for MNA solvers using the benchmarking framework.
 *
 * Measures throughput and latency for:
 *  - Dense LAPACK solve (MnaSystem) at varying circuit sizes
 *  - Sparse KLU factorize + solve (MnaSystemSparse) at varying circuit sizes
 *  - RT-safe cached LU back-substitution
 *  - Stamping throughput (conductance stamp rate)
 *  - Dense vs sparse crossover point
 *
 * The production workload is the Intel 4004 circuit: ~150 nets, ~450 non-zeros
 * (~2% fill). Benchmarks cover 10-500 net circuits to show scaling behavior.
 *
 * Usage:
 *   ./Mna_PTEST --csv results.csv
 *   ./Mna_PTEST --quick --csv results.csv
 *   ./Mna_PTEST --profile perf --gtest_filter="*Sparse*"
 */

#include "src/bench/inc/Perf.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"

#include <atomic>
#include <thread>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace ub = vernier::bench;

/* ----------------------------- Test Data ----------------------------- */

/**
 * @brief Build a resistor ladder circuit of N nets.
 *
 * Creates a chain of resistors from ground to VDD with a voltage source.
 * This produces a tridiagonal conductance matrix -- sparse and representative
 * of real circuit topology (local connectivity, not random fill).
 *
 * @param N Number of nets (including ground).
 * @return Vector of (netA, netB, conductance) triplets.
 */
struct Stamp {
  std::uint32_t a;
  std::uint32_t b;
  double g;
};

static std::vector<Stamp> buildLadder(std::size_t N) {
  std::vector<Stamp> stamps;
  stamps.reserve(N * 2);

  std::mt19937 gen(42);
  std::uniform_real_distribution<double> dist(0.001, 1.0);

  // Chain: net[i] -- R -- net[i+1] for i in [0, N-2]
  for (std::size_t i = 0; i + 1 < N; ++i) {
    stamps.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i + 1), dist(gen)});
  }

  // Add some cross-connections for realistic sparsity (~3% fill)
  for (std::size_t i = 0; i + 3 < N; i += 3) {
    stamps.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i + 3), dist(gen)});
  }

  return stamps;
}

/* ----------------------------- Sparse KLU Solve ----------------------------- */

/**
 * @brief Sparse KLU factorize + solve at production circuit size (150 nets).
 *
 * This is the hot path for the Intel 4004 transistor simulation. Each NR
 * iteration stamps the circuit, factorizes, and solves. Factorize is the
 * dominant cost; solve is O(nnz) back-substitution.
 */
PERF_TEST(MnaSparse, FactorizeAndSolve_150net) {
  UB_PERF_GUARD(perf);

  const std::size_t N = 150;
  const auto STAMPS = buildLadder(N);

  std::printf("\n=== Sparse KLU Factorize + Solve (%zu nets, %zu stamps) ===\n", N, STAMPS.size());

  volatile double sink = 0.0;

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
      for (const auto& s : STAMPS) {
        mna.addConductance(s.a, s.b, s.g);
      }
      mna.addVoltageSource(N - 1, 0, 5.0);
      mna.factorize();
      auto result = mna.solve();
      sink = result.nodeVoltages[1];
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
        for (const auto& s : STAMPS) {
          mna.addConductance(s.a, s.b, s.g);
        }
        mna.addVoltageSource(N - 1, 0, 5.0);
        mna.factorize();
        auto r = mna.solve();
        sink = r.nodeVoltages[1];
      },
      "sparse_150");

  std::printf("  Sparse 150-net: %8.0f solves/s  (%.1f us/solve)\n", result.callsPerSecond,
              result.stats.median);
}

/**
 * @brief Sparse KLU solve-only (cached factorization) at 150 nets.
 *
 * After the first factorize(), subsequent solves with new RHS are O(nnz)
 * back-substitution. This is the RT-safe path used in transient simulation
 * where circuit topology doesn't change between time steps.
 */
PERF_TEST(MnaSparse, CachedSolveOnly_150net) {
  UB_PERF_GUARD(perf);

  const std::size_t N = 150;
  const auto STAMPS = buildLadder(N);

  // Pre-build and factorize once
  sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
  for (const auto& s : STAMPS) {
    mna.addConductance(s.a, s.b, s.g);
  }
  mna.addVoltageSource(N - 1, 0, 5.0);
  mna.factorize();

  std::vector<double> nodeV(N, 0.0);
  std::vector<double> branchI(1, 0.0);
  volatile double sink = 0.0;

  std::printf("\n=== Sparse KLU Cached Solve (back-sub only, %zu nets) ===\n", N);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      mna.solveInto(nodeV.data(), branchI.data());
      sink = nodeV[1];
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        mna.solveInto(nodeV.data(), branchI.data());
        sink = nodeV[1];
      },
      "cached_solve_150");

  std::printf("  Cached solve 150-net: %8.0f solves/s  (%.3f us/solve)\n", result.callsPerSecond,
              result.stats.median);
}

/* ----------------------------- Sparse KLU Reuse ----------------------------- */

namespace {

/**
 * @brief One pass of a caller that keeps a sparse system across solves:
 *        clear, stamp the ladder with its conductances scaled and a supply,
 *        take the right-hand side alone when the matrix is the factorized
 *        one and factorize otherwise, then solve into buffers.
 * @return Whether the pass solved.
 */
bool reusePass(sim::electronics::algorithms::mna::MnaSystemSparse& mna,
               const std::vector<Stamp>& stamps, double scale, double supply, std::size_t nets,
               std::vector<double>& nodeV, std::vector<double>& branchI) {
  mna.clearStamps();
  for (const auto& s : stamps) {
    mna.addConductance(s.a, s.b, s.g * scale);
  }
  mna.addVoltageSource(static_cast<std::uint32_t>(nets - 1), 0, supply);
  if (mna.tripletsMatch()) {
    mna.updateRhs();
  } else if (!mna.factorize()) {
    return false;
  }
  return mna.solveInto(nodeV.data(), branchI.data());
}

/**
 * @brief Run a reuse sequence on one persistent 150-net system.
 *
 * `scaleOf(pass)` gives the conductance scale of each measured pass; the
 * supply differs on every pass, so the right-hand side always does. `setup`
 * brings the system to the state the sequence starts from. Every pass is
 * checked: the source's net holds the supply it was given.
 */
template <typename Setup, typename ScaleOf>
void runReuseCase(vernier::bench::PerfCase& perf, const char* label, Setup setup, ScaleOf scaleOf) {
  const std::size_t N = 150;
  const auto STAMPS = buildLadder(N);
  sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
  std::vector<double> nodeV(N, 0.0);
  std::vector<double> branchI(1, 0.0);
  setup(mna, STAMPS, nodeV, branchI);

  std::size_t pass = 0;
  bool everySolved = true;
  double worst = 0.0;
  const auto BODY = [&] {
    const double SUPPLY = 5.0 + 0.001 * static_cast<double>(pass % 1000);
    everySolved = reusePass(mna, STAMPS, scaleOf(pass), SUPPLY, N, nodeV, branchI) && everySolved;
    worst = std::max(worst, std::fabs(nodeV[N - 1] - SUPPLY));
    ++pass;
  };

  perf.warmup(BODY);
  const auto RESULT = perf.throughputLoop(BODY, label);

  EXPECT_TRUE(everySolved);
  EXPECT_LT(worst, 1e-9);
  std::printf("  %s: %8.0f passes/s  (%.3f us/pass)\n", label, RESULT.callsPerSecond,
              1e6 / RESULT.callsPerSecond);
}

} // namespace

/**
 * @brief Same pattern, other values on every pass: each pass factorizes,
 *        keeping the pivot order where it suits. The Newton-iteration shape.
 */
PERF_TEST(MnaSparseReuse, ValuesChangeEveryPass_150net) {
  UB_PERF_GUARD(perf);
  std::printf("\n=== Sparse KLU reuse: values change every pass (150 nets) ===\n");
  runReuseCase(
      perf, "reuse_values_change",
      [](auto& mna, const auto& stamps, auto& nodeV, auto& branchI) {
        (void)reusePass(mna, stamps, 1.0, 5.0, 150, nodeV, branchI);
      },
      [](std::size_t pass) { return (pass % 2 == 0) ? 1.25 : 0.8; });
}

/**
 * @brief Values changed once, then the same matrix with a new right-hand
 *        side on every pass: a linear circuit after a switch has moved.
 */
PERF_TEST(MnaSparseReuse, ChangedOnceThenNewRhs_150net) {
  UB_PERF_GUARD(perf);
  std::printf("\n=== Sparse KLU reuse: changed once, then new RHS (150 nets) ===\n");
  runReuseCase(
      perf, "reuse_changed_once",
      [](auto& mna, const auto& stamps, auto& nodeV, auto& branchI) {
        (void)reusePass(mna, stamps, 1.0, 5.0, 150, nodeV, branchI);
        (void)reusePass(mna, stamps, 1.25, 5.0, 150, nodeV, branchI);
      },
      [](std::size_t /*pass*/) { return 1.25; });
}

/**
 * @brief The same matrix factorized twice, then a new right-hand side on
 *        every pass.
 */
PERF_TEST(MnaSparseReuse, SameMatrixFactorizedTwiceThenNewRhs_150net) {
  UB_PERF_GUARD(perf);
  std::printf("\n=== Sparse KLU reuse: factorized twice, then new RHS (150 nets) ===\n");
  runReuseCase(
      perf, "reuse_factorized_twice",
      [](auto& mna, const auto& stamps, auto& nodeV, auto& branchI) {
        (void)reusePass(mna, stamps, 1.0, 5.0, 150, nodeV, branchI);
        mna.clearStamps();
        for (const auto& s : stamps) {
          mna.addConductance(s.a, s.b, s.g);
        }
        mna.addVoltageSource(149, 0, 5.0);
        (void)mna.factorize();
      },
      [](std::size_t /*pass*/) { return 1.0; });
}

/* ----------------------------- Sparse KLU Assembly Routes ----------------------------- */

namespace {

/**
 * @brief Whether a sparse system takes stamps through declared entries, holds
 *        stamps as the start of later passes and leaves the pivot-growth
 *        measurement for later.
 *
 * The cases below ask through this so that the file also builds against a
 * library without those members: one source then measures a build with them
 * against one without, and the cases that need them are skipped there.
 */
template <typename System>
constexpr bool HAS_ASSEMBLY_ROUTES = requires(System& mna) {
  mna.declareConductance(1, 0);
  mna.holdStampsAsStart();
  mna.confirmFactors();
};

/** @brief Conductance scales the passes of an assembly case cycle through. */
constexpr std::array<double, 4> PASS_SCALES = {1.25, 0.8, 1.1, 0.9};

/**
 * @brief Measure passes of a caller that keeps one sparse system.
 *
 * `pass(scale, supply)` assembles the ladder with its cross-connections
 * scaled and the source at `supply`, factorizes and solves into `nodeV`; it
 * returns whether all of that succeeded. The scale and the supply differ
 * from pass to pass. Every pass is checked: it succeeded and the source's
 * net holds the supply it was given. The line printed last is one more pass
 * at a fixed scale and supply, for a reader who compares routes or builds.
 */
template <typename Pass>
void measurePasses(vernier::bench::PerfCase& perf, const char* label,
                   const std::vector<double>& nodeV, Pass pass) {
  const std::size_t SOURCE_NET = nodeV.size() - 1;
  std::size_t count = 0;
  std::size_t failed = 0;
  double worst = 0.0;
  const auto BODY = [&] {
    const double SUPPLY = 5.0 + 0.001 * static_cast<double>(count % 1000);
    failed += pass(PASS_SCALES[count % PASS_SCALES.size()], SUPPLY) ? 0U : 1U;
    worst = std::max(worst, std::fabs(nodeV[SOURCE_NET] - SUPPLY));
    ++count;
  };

  perf.warmup(BODY);
  const auto RESULT = perf.throughputLoop(BODY, label);

  EXPECT_EQ(failed, 0U);
  EXPECT_LT(worst, 1e-9);
  EXPECT_TRUE(pass(1.25, 5.0));
  std::printf("  %s: %8.0f passes/s  (%.3f us/pass); %zu passes, %zu failed; "
              "at scale 1.25 and 5 V: V(1) %.17g\n",
              label, RESULT.callsPerSecond, 1e6 / RESULT.callsPerSecond, count, failed, nodeV[1]);
}

/**
 * @brief Every conductance of the ladder stamped by its nets on every pass.
 *
 * buildLadder() gives the chain first: its `nets - 1` conductances keep
 * their values and the cross-connections after them take the pass's scale,
 * as the linear and the linearized parts of a circuit do from one Newton
 * iteration to the next.
 */
template <typename System> void runTripletsCase(std::size_t nets, const char* label) {
  UB_PERF_GUARD(perf);
  const auto STAMPS = buildLadder(nets);
  const std::size_t CHAIN = nets - 1;
  const auto SOURCE_NET = static_cast<std::uint32_t>(nets - 1);
  System mna(nets);
  std::vector<double> nodeV(nets, 0.0);
  std::vector<double> branchI(1, 0.0);
  measurePasses(perf, label, nodeV, [&](double scale, double supply) {
    mna.clear();
    for (std::size_t i = 0; i < STAMPS.size(); ++i) {
      mna.addConductance(STAMPS[i].a, STAMPS[i].b, i < CHAIN ? STAMPS[i].g : STAMPS[i].g * scale);
    }
    mna.addVoltageSource(SOURCE_NET, 0, supply);
    return mna.factorize() && mna.solveInto(nodeV.data(), branchI.data());
  });
}

/** @brief The same passes, every conductance stamped through entries declared once. */
template <typename System> void runEntriesCase(std::size_t nets, const char* label) {
  if constexpr (HAS_ASSEMBLY_ROUTES<System>) {
    UB_PERF_GUARD(perf);
    const auto STAMPS = buildLadder(nets);
    const std::size_t CHAIN = nets - 1;
    const auto SOURCE_NET = static_cast<std::uint32_t>(nets - 1);
    System mna(nets);
    std::vector<double> nodeV(nets, 0.0);
    std::vector<double> branchI(1, 0.0);
    std::vector<typename System::ConductanceEntries> entries;
    entries.reserve(STAMPS.size());
    for (const auto& s : STAMPS) {
      entries.push_back(mna.declareConductance(s.a, s.b));
    }
    measurePasses(perf, label, nodeV, [&](double scale, double supply) {
      mna.clear();
      for (std::size_t i = 0; i < STAMPS.size(); ++i) {
        mna.addConductance(entries[i], i < CHAIN ? STAMPS[i].g : STAMPS[i].g * scale);
      }
      mna.addVoltageSource(SOURCE_NET, 0, supply);
      return mna.factorize() && mna.solveInto(nodeV.data(), branchI.data());
    });
  } else {
    GTEST_SKIP() << "This sparse system has no declared entries.";
  }
}

/** @brief The same passes, the chain held as their start and only the rest stamped. */
template <typename System> void runHeldCase(std::size_t nets, const char* label) {
  if constexpr (HAS_ASSEMBLY_ROUTES<System>) {
    UB_PERF_GUARD(perf);
    const auto STAMPS = buildLadder(nets);
    const std::size_t CHAIN = nets - 1;
    const auto SOURCE_NET = static_cast<std::uint32_t>(nets - 1);
    System mna(nets);
    std::vector<double> nodeV(nets, 0.0);
    std::vector<double> branchI(1, 0.0);
    for (std::size_t i = 0; i < CHAIN; ++i) {
      mna.addConductance(STAMPS[i].a, STAMPS[i].b, STAMPS[i].g);
    }
    mna.holdStampsAsStart();
    measurePasses(perf, label, nodeV, [&](double scale, double supply) {
      mna.clearToStart();
      for (std::size_t i = CHAIN; i < STAMPS.size(); ++i) {
        mna.addConductance(STAMPS[i].a, STAMPS[i].b, STAMPS[i].g * scale);
      }
      mna.addVoltageSource(SOURCE_NET, 0, supply);
      return mna.factorize() && mna.solveInto(nodeV.data(), branchI.data());
    });
  } else {
    GTEST_SKIP() << "This sparse system does not hold stamps as a start.";
  }
}

/**
 * @brief Four assemblies and factorizations to a pass, one solve after the
 *        last: the factorizations of one Newton step.
 *
 * `once`: the growth of the kept pivot order is left for later at each
 * factorization and measured once, for the factors the solve relies on.
 * Otherwise every factorization measures it.
 */
template <typename System> void runGrowthCase(std::size_t nets, bool once, const char* label) {
  if constexpr (!HAS_ASSEMBLY_ROUTES<System>) {
    if (once) {
      GTEST_SKIP() << "This sparse system measures pivot growth at every factorization.";
    }
  }
  UB_PERF_GUARD(perf);
  const auto STAMPS = buildLadder(nets);
  const std::size_t CHAIN = nets - 1;
  const auto SOURCE_NET = static_cast<std::uint32_t>(nets - 1);
  System mna(nets);
  std::vector<double> nodeV(nets, 0.0);
  std::vector<double> branchI(1, 0.0);
  measurePasses(perf, label, nodeV, [&](double scale, double supply) {
    bool factorized = true;
    for (const double ITERATE : PASS_SCALES) {
      mna.clear();
      for (std::size_t i = 0; i < STAMPS.size(); ++i) {
        mna.addConductance(STAMPS[i].a, STAMPS[i].b,
                           i < CHAIN ? STAMPS[i].g : STAMPS[i].g * scale * ITERATE);
      }
      mna.addVoltageSource(SOURCE_NET, 0, supply);
      if constexpr (HAS_ASSEMBLY_ROUTES<System>) {
        factorized =
            (once ? mna.factorize(System::GrowthCheck::LATER) : mna.factorize()) && factorized;
      } else {
        factorized = mna.factorize() && factorized;
      }
    }
    if constexpr (HAS_ASSEMBLY_ROUTES<System>) {
      factorized = mna.confirmFactors() && factorized;
    }
    return factorized && mna.solveInto(nodeV.data(), branchI.data());
  });
}

using SparseSystem = sim::electronics::algorithms::mna::MnaSystemSparse;

} // namespace

/** @brief Assembly by nets, 150 nets: the triplets are sorted into the matrix on every pass. */
PERF_TEST(MnaSparseAssembly, Triplets_150net) {
  std::printf("\n=== Sparse KLU assembly routes: stamp, factorize, solve ===\n");
  runTripletsCase<SparseSystem>(150, "assembly_triplets_150");
}

/** @brief Assembly through declared entries, 150 nets: a stamp is an indexed add. */
PERF_TEST(MnaSparseAssembly, DeclaredEntries_150net) {
  runEntriesCase<SparseSystem>(150, "assembly_entries_150");
}

/** @brief Assembly from held stamps, 150 nets: the chain is copied in, not stamped. */
PERF_TEST(MnaSparseAssembly, HeldStart_150net) {
  runHeldCase<SparseSystem>(150, "assembly_held_150");
}

/** @brief Assembly by nets, 1024 nets. */
PERF_TEST(MnaSparseAssembly, Triplets_1024net) {
  runTripletsCase<SparseSystem>(1024, "assembly_triplets_1024");
}

/** @brief Assembly through declared entries, 1024 nets. */
PERF_TEST(MnaSparseAssembly, DeclaredEntries_1024net) {
  runEntriesCase<SparseSystem>(1024, "assembly_entries_1024");
}

/** @brief Assembly from held stamps, 1024 nets. */
PERF_TEST(MnaSparseAssembly, HeldStart_1024net) {
  runHeldCase<SparseSystem>(1024, "assembly_held_1024");
}

/** @brief Four factorizations to a pass, pivot growth measured at each, 150 nets. */
PERF_TEST(MnaSparseGrowth, MeasuredAtEach_150net) {
  std::printf("\n=== Sparse KLU pivot growth: four factorizations to a pass ===\n");
  runGrowthCase<SparseSystem>(150, /*once=*/false, "growth_each_150");
}

/** @brief Four factorizations to a pass, pivot growth measured once, 150 nets. */
PERF_TEST(MnaSparseGrowth, MeasuredOnce_150net) {
  runGrowthCase<SparseSystem>(150, /*once=*/true, "growth_once_150");
}

/** @brief Four factorizations to a pass, pivot growth measured at each, 1024 nets. */
PERF_TEST(MnaSparseGrowth, MeasuredAtEach_1024net) {
  runGrowthCase<SparseSystem>(1024, /*once=*/false, "growth_each_1024");
}

/** @brief Four factorizations to a pass, pivot growth measured once, 1024 nets. */
PERF_TEST(MnaSparseGrowth, MeasuredOnce_1024net) {
  runGrowthCase<SparseSystem>(1024, /*once=*/true, "growth_once_1024");
}

/* ----------------------------- Dense LAPACK Solve ----------------------------- */

/**
 * @brief Dense LAPACK solve at small circuit sizes (10, 50 nets).
 *
 * Dense solve uses dgesv (LU factorization). O(n^3) scaling means it's only
 * competitive for small circuits. Provides the baseline for sparse comparison.
 */
PERF_TEST(MnaDense, LapackSolve_Small) {
  UB_PERF_GUARD(perf);

  const std::size_t SIZES[] = {10, 50};
  volatile double sink = 0.0;

  std::printf("\n=== Dense LAPACK Solve (small circuits) ===\n");

  for (std::size_t N : SIZES) {
    const auto STAMPS = buildLadder(N);

    auto result = perf.throughputLoop(
        [&] {
          sim::electronics::algorithms::mna::MnaSystem mna(N);
          for (const auto& s : STAMPS) {
            mna.addConductance(s.a, s.b, s.g);
          }
          mna.addVoltageSource(static_cast<sim::electronics::algorithms::mna::NetID>(N - 1), 0,
                               5.0);
          auto r = mna.solve();
          sink = r.nodeVoltages[1];
        },
        std::string("dense_") + std::to_string(N));

    std::printf("  Dense %3zu-net: %8.0f solves/s  (%.1f us/solve)\n", N, result.callsPerSecond,
                result.stats.median);
  }
}

/* ----------------------------- Scaling ----------------------------- */

/**
 * @brief Sparse solve scaling across circuit sizes (10 to 500 nets).
 *
 * Shows how KLU factorize+solve scales with circuit size. Expected: roughly
 * linear in nnz (number of non-zeros), which grows linearly with net count
 * for ladder circuits.
 */
PERF_TEST(MnaSparse, Scaling) {
  UB_PERF_GUARD(perf);

  const std::size_t SIZES[] = {10, 50, 100, 150, 250, 500};
  volatile double sink = 0.0;

  std::printf("\n=== Sparse KLU Scaling (factorize + solve) ===\n");

  for (std::size_t N : SIZES) {
    const auto STAMPS = buildLadder(N);

    auto result = perf.throughputLoop(
        [&] {
          sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
          for (const auto& s : STAMPS) {
            mna.addConductance(s.a, s.b, s.g);
          }
          mna.addVoltageSource(static_cast<sim::electronics::algorithms::mna::NetID>(N - 1), 0,
                               5.0);
          mna.factorize();
          auto r = mna.solve();
          sink = r.nodeVoltages[1];
        },
        std::string("sparse_") + std::to_string(N));

    std::printf("  Sparse %3zu-net (%3zu nnz): %8.0f solves/s  (%.1f us/solve)\n", N, STAMPS.size(),
                result.callsPerSecond, result.stats.median);
  }
}

/* ----------------------------- Stamping Throughput ----------------------------- */

/**
 * @brief Raw stamping throughput for sparse MNA.
 *
 * Measures how fast conductances can be stamped into the triplet list.
 * This is the per-transistor cost in the NR loop (each transistor stamps
 * ~3-5 entries per iteration).
 */
PERF_TEST(MnaSparse, StampThroughput) {
  UB_PERF_GUARD(perf);

  const std::size_t N = 150;
  const std::size_t NUM_STAMPS = 2000; // ~4 stamps per transistor x 500 transistors
  volatile double sink = 0.0;

  std::printf("\n=== Sparse Stamp Throughput (%zu stamps into %zu-net system) ===\n", NUM_STAMPS,
              N);

  std::mt19937 gen(42);
  std::uniform_int_distribution<std::uint32_t> netDist(0, N - 1);
  std::uniform_real_distribution<double> gDist(0.001, 1.0);

  // Pre-generate random stamps
  std::vector<Stamp> stamps(NUM_STAMPS);
  for (auto& s : stamps) {
    s.a = netDist(gen);
    s.b = netDist(gen);
    s.g = gDist(gen);
  }

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
      for (const auto& s : stamps) {
        mna.addConductance(s.a, s.b, s.g);
      }
      sink = static_cast<double>(mna.nnz());
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
        for (const auto& s : stamps) {
          mna.addConductance(s.a, s.b, s.g);
        }
        sink = static_cast<double>(mna.nnz());
      },
      "stamp_2000");

  double stampsPerSec = NUM_STAMPS * result.callsPerSecond;
  std::printf("  %zu stamps: %8.0f batches/s  (%.0f Mstamps/s)\n", NUM_STAMPS,
              result.callsPerSecond, stampsPerSec / 1e6);
}

/* ----------------------------- Multi-threaded Parallel KLU ----------------------------- */

/**
 * @brief K parallel `MnaSystemSparse` solves at Intel-4004-scale (Dim1081).
 *
 * Realistic workload: K independent 4004 simulations (Monte Carlo,
 * parameter sweep, regression suite). Each instance runs its own KLU
 * factorize + solve at Dim1081 -- the actual 4004 net count.
 *
 * Each circuit gets its own `MnaSystemSparse` instance; KLU handles
 * are per-instance so threads don't contend. The work is split round-
 * robin across `numThreads` `std::thread`s.
 *
 * Reports per-circuit cost both serial and parallel for the same K,
 * giving the practical batched-MC throughput on the host machine.
 *
 * A cycle is one batch of K circuits, and a measured body runs `--cycles`
 * batches: the harness's time per cycle, printed and in the CSV row, is a
 * batch's time. A batch of 64 circuits takes milliseconds, so a run asks
 * for a small count (`--cycles 20`) and not the harness's default.
 */
static void runParallelKluCase(std::size_t numCircuits, unsigned numThreads, const char* label) {
  UB_PERF_GUARD(perf);
  constexpr std::size_t N = 1081; // Intel 4004 net count.
  const auto STAMPS = buildLadder(N);

  std::printf("\n=== Parallel KLU %s (K=%zu circuits, %u threads, Dim%zu) ===\n", label,
              numCircuits, numThreads, N);

  // Pre-build per-circuit conductance perturbations so the lambda
  // body does only the build + factor + solve work (no allocation
  // overhead skewing measurement).
  std::vector<std::vector<Stamp>> perCircuitStamps(numCircuits, STAMPS);
  for (std::size_t k = 1; k < numCircuits; ++k) {
    for (auto& s : perCircuitStamps[k]) {
      s.g *= 1.0 + 0.001 * static_cast<double>(k); // tiny per-circuit jitter
    }
  }

  std::atomic<int> sinkBits{0};

  auto solveOne = [&](std::size_t k) {
    sim::electronics::algorithms::mna::MnaSystemSparse mna(N);
    for (const auto& s : perCircuitStamps[k]) {
      mna.addConductance(s.a, s.b, s.g);
    }
    mna.addVoltageSource(N - 1, 0, 5.0);
    mna.factorize();
    auto r = mna.solve();
    // Touch result so the compiler doesn't optimise it away.
    int bits;
    std::memcpy(&bits, &r.nodeVoltages[1], sizeof(int));
    sinkBits.fetch_add(bits, std::memory_order_relaxed);
  };

  auto runBatch = [&] {
    if (numThreads <= 1) {
      for (std::size_t k = 0; k < numCircuits; ++k)
        solveOne(k);
      return;
    }
    std::vector<std::thread> workers;
    workers.reserve(numThreads);
    std::atomic<std::size_t> nextIdx{0};
    for (unsigned t = 0; t < numThreads; ++t) {
      workers.emplace_back([&] {
        while (true) {
          std::size_t k = nextIdx.fetch_add(1, std::memory_order_relaxed);
          if (k >= numCircuits)
            break;
          solveOne(k);
        }
      });
    }
    for (auto& w : workers)
      w.join();
  };
  auto runFn = [&] {
    for (int batch = 0; batch < perf.cycles(); ++batch) {
      runBatch();
    }
  };

  perf.warmup(runFn);
  auto result = perf.measured(runFn, "parallel_klu");

  const double TOTAL_US = result.stats.median;
  const double PER_CIRCUIT_US = TOTAL_US / static_cast<double>(numCircuits);
  std::printf("  total wall: %.1f us  (%.1f us / circuit); CV %.1f%%\n", TOTAL_US, PER_CIRCUIT_US,
              result.stats.cv * 100.0);
}

PERF_TEST(MnaParallelKlu, K8_T1) { runParallelKluCase(8, 1, "K8_T1"); }
PERF_TEST(MnaParallelKlu, K8_T8) { runParallelKluCase(8, 8, "K8_T8"); }
PERF_TEST(MnaParallelKlu, K16_T1) { runParallelKluCase(16, 1, "K16_T1"); }
PERF_TEST(MnaParallelKlu, K16_T8) { runParallelKluCase(16, 8, "K16_T8"); }
PERF_TEST(MnaParallelKlu, K64_T1) { runParallelKluCase(64, 1, "K64_T1"); }
PERF_TEST(MnaParallelKlu, K64_T8) { runParallelKluCase(64, 8, "K64_T8"); }

PERF_MAIN()
