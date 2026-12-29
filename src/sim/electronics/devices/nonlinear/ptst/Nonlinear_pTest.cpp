/**
 * @file Nonlinear_pTest.cpp
 * @brief Performance tests for nonlinear device models.
 *
 * Measures per-device evaluation throughput for the physics functions used in
 * Newton-Raphson iteration. The Intel 4004 L1 simulation calls MosfetLevel1
 * current/gm/gds 2242 times per NR iteration -- this is the production hotpath.
 *
 * Usage:
 *   ./Nonlinear_PTEST --csv results.csv
 *   ./Nonlinear_PTEST --quick
 *   ./Nonlinear_PTEST --profile gperf --gtest_filter="*MosfetLevel1*"
 */

#include "src/bench/inc/Perf.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/BjtEbersMoll.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/DiodeShockley.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <random>
#include <vector>

namespace ub = vernier::bench;
using sim::electronics::devices::nonlinear::BjtEbersMoll;
using sim::electronics::devices::nonlinear::BjtEbersMollParams;
using sim::electronics::devices::nonlinear::DiodeShockley;
using sim::electronics::devices::nonlinear::DiodeShockleyParams;
using sim::electronics::devices::nonlinear::MosfetLevel1;
using sim::electronics::devices::nonlinear::MosfetLevel1Params;
using sim::electronics::devices::nonlinear::MosfetLevel2;
using sim::electronics::devices::nonlinear::MosfetLevel2Device;
using sim::electronics::devices::nonlinear::MosfetLevel2Instance;
using sim::electronics::devices::nonlinear::MosfetLevel2Model;
using sim::electronics::devices::nonlinear::MosfetLevel3;
using sim::electronics::devices::nonlinear::MosfetLevel3Device;
using sim::electronics::devices::nonlinear::MosfetLevel3Instance;
using sim::electronics::devices::nonlinear::MosfetLevel3Model;

/* ----------------------------- Test Data ----------------------------- */

struct MosfetBias {
  double vgs;
  double vds;
};

static std::vector<MosfetBias> generateMosfetBias(std::size_t count) {
  std::vector<MosfetBias> biases(count);
  std::mt19937 gen(42);
  std::uniform_real_distribution<double> vgsDist(0.0, 5.0);
  std::uniform_real_distribution<double> vdsDist(0.0, 5.0);
  for (auto& b : biases) {
    b.vgs = vgsDist(gen);
    b.vds = vdsDist(gen);
  }
  return biases;
}

/* ----------------------------- MosfetLevel1 ----------------------------- */

/**
 * @brief MosfetLevel1 current evaluation throughput (2242 devices).
 *
 * This is the innermost loop of the Intel 4004 L1 NR iteration:
 * for each transistor, evaluate Id(Vgs, Vds) to compute the Jacobian entry.
 */
PERF_TEST(NonlinearPerf, MosfetLevel1Current_2242) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 2242;
  const auto BIASES = generateMosfetBias(COUNT);
  MosfetLevel1Params params{.Kp = 5e-3, .Vth = 1.17, .lambda = 0.03};
  volatile double sink = 0.0;

  std::printf("\n=== MosfetLevel1::current() (%zu evaluations) ===\n", COUNT);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      double sum = 0.0;
      for (const auto& b : BIASES) {
        sum += MosfetLevel1::current(b.vgs, b.vds, params);
      }
      sink = sum;
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        double sum = 0.0;
        for (const auto& b : BIASES) {
          sum += MosfetLevel1::current(b.vgs, b.vds, params);
        }
        sink = sum;
      },
      "mosfet_current_2242");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu devices: %8.0f batches/s  (%.2f ns/device)\n", COUNT, result.callsPerSecond,
              PER_DEVICE);
}

/**
 * @brief Full NR stamp evaluation (current + gm + gds + ieq) per device.
 *
 * Each NR iteration needs all four values per transistor. This measures
 * the combined cost of computing the linearized device model.
 */
PERF_TEST(NonlinearPerf, MosfetLevel1FullStamp_2242) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 2242;
  const auto BIASES = generateMosfetBias(COUNT);
  MosfetLevel1Params params{.Kp = 5e-3, .Vth = 1.17, .lambda = 0.03};
  volatile double sink = 0.0;

  std::printf("\n=== MosfetLevel1 Full NR Stamp (current+gm+gds+ieq, %zu devices) ===\n", COUNT);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      double sum = 0.0;
      for (const auto& b : BIASES) {
        double id = MosfetLevel1::current(b.vgs, b.vds, params);
        double gm = MosfetLevel1::transconductance(b.vgs, b.vds, params);
        double gds = MosfetLevel1::outputConductance(b.vgs, b.vds, params);
        double ieq = id - gm * b.vgs - gds * b.vds;
        sum += ieq;
      }
      sink = sum;
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        double sum = 0.0;
        for (const auto& b : BIASES) {
          double id = MosfetLevel1::current(b.vgs, b.vds, params);
          double gm = MosfetLevel1::transconductance(b.vgs, b.vds, params);
          double gds = MosfetLevel1::outputConductance(b.vgs, b.vds, params);
          double ieq = id - gm * b.vgs - gds * b.vds;
          sum += ieq;
        }
        sink = sum;
      },
      "mosfet_full_stamp_2242");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu devices: %8.0f batches/s  (%.2f ns/device)\n", COUNT, result.callsPerSecond,
              PER_DEVICE);
}

/**
 * @brief Combined (id, gm, gds) via MosfetLevel1::stampValues for 2242 devices.
 *
 * Same workload as MosfetLevel1FullStamp_2242 but using the combined
 * `stampValues` entry point which evaluates the region branch and shared
 * subexpressions exactly once instead of three times.
 */
PERF_TEST(NonlinearPerf, MosfetLevel1StampValues_2242) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 2242;
  const auto BIASES = generateMosfetBias(COUNT);
  MosfetLevel1Params params{.Kp = 5e-3, .Vth = 1.17, .lambda = 0.03};
  volatile double sink = 0.0;

  std::printf("\n=== MosfetLevel1 stampValues (combined id+gm+gds, %zu devices) ===\n", COUNT);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      double sum = 0.0;
      for (const auto& b : BIASES) {
        const auto SV = MosfetLevel1::stampValues(b.vgs, b.vds, params);
        sum += SV.id - SV.gm * b.vgs - SV.gds * b.vds;
      }
      sink = sum;
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        double sum = 0.0;
        for (const auto& b : BIASES) {
          const auto SV = MosfetLevel1::stampValues(b.vgs, b.vds, params);
          sum += SV.id - SV.gm * b.vgs - SV.gds * b.vds;
        }
        sink = sum;
      },
      "mosfet_stampvalues_2242");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu devices: %8.0f batches/s  (%.2f ns/device)\n", COUNT, result.callsPerSecond,
              PER_DEVICE);
}

/* ----------------------------- SPICE Levels ----------------------------- */

/**
 * @brief Channel evaluations (current and its three derivatives) of one
 *        prepared device of a SPICE model over 2242 biases, with reverse body
 *        bias or with the bulk at the source's voltage.
 *
 * @tparam Level The model: MosfetLevel2 or MosfetLevel3.
 * @tparam Device Its prepared device.
 */
template <typename Level, typename Device, typename Perf, typename Model, typename Instance>
static void levelChannel(Perf& perf, const Model& card, const Instance& instance, const char* level,
                         const char* what, const char* label, bool bulkAtSource = false) {
  const std::size_t COUNT = 2242;
  const auto BIASES = generateMosfetBias(COUNT);
  std::vector<double> vbs(COUNT, 0.0);
  if (!bulkAtSource) {
    std::mt19937 gen(43);
    std::uniform_real_distribution<double> vbsDist(-3.0, 0.0);
    for (double& v : vbs) {
      v = vbsDist(gen);
    }
  }
  Device device;
  ASSERT_TRUE(Level::prepare(card, instance, device));
  volatile double sink = 0.0;

  std::printf("\n=== %s::channel(), %s (%zu evaluations) ===\n", level, what, COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (std::size_t k = 0; k < COUNT; ++k) {
      const auto AT = Level::channel(BIASES[k].vgs, BIASES[k].vds, vbs[k], device);
      sum += AT.id - AT.gm * BIASES[k].vgs - AT.gds * BIASES[k].vds - AT.gmbs * vbs[k];
    }
    sink = sum;
  };

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      BATCH();
    }
  });

  auto result = perf.throughputLoop(BATCH, label);

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu devices: %8.0f batches/s  (%.2f ns/device)\n", COUNT, result.callsPerSecond,
              PER_DEVICE);
  EXPECT_TRUE(std::isfinite(sink));
}

/**
 * @brief MosfetLevel2 with electrical parameters only: the bulk-charge
 *        current with a given channel-length modulation.
 */
PERF_TEST(NonlinearPerf, MosfetLevel2ChannelElectrical_2242) {
  UB_PERF_GUARD(perf);

  MosfetLevel2Model card;
  card.vto = 0.8;
  card.kp = 60e-6;
  card.gamma = 0.5;
  card.phi = 0.65;
  card.lambda = 0.02;
  levelChannel<MosfetLevel2, MosfetLevel2Device>(
      perf, card, MosfetLevel2Instance{.w = 10e-6, .l = 2e-6}, "MosfetLevel2",
      "electrical parameters", "mosfet_level2_electrical_2242");
}

/**
 * @brief MosfetLevel2 with every effect of the model on: short and narrow
 *        channel, mobility degradation, weak inversion, a limiting velocity
 *        and a computed channel-length modulation.
 */
PERF_TEST(NonlinearPerf, MosfetLevel2ChannelEveryEffect_2242) {
  UB_PERF_GUARD(perf);

  MosfetLevel2Model card;
  card.vto = 0.75;
  card.tox = 35e-9;
  card.nsub = 3e16;
  card.nfs = 2e11;
  card.xj = 0.25e-6;
  card.ld = 0.15e-6;
  card.ucrit = 6e4;
  card.uexp = 0.12;
  card.vmax = 6e4;
  card.neff = 2.5;
  card.delta = 0.8;
  levelChannel<MosfetLevel2, MosfetLevel2Device>(
      perf, card, MosfetLevel2Instance{.w = 8e-6, .l = 1.5e-6}, "MosfetLevel2", "every effect",
      "mosfet_level2_every_effect_2242");
}

/**
 * @brief MosfetLevel3 with electrical parameters only: the first-order
 *        bulk-charge current, no channel-length modulation.
 */
PERF_TEST(NonlinearPerf, MosfetLevel3ChannelElectrical_2242) {
  UB_PERF_GUARD(perf);

  MosfetLevel3Model card;
  card.vto = 0.8;
  card.kp = 110e-6;
  card.gamma = 0.5;
  card.phi = 0.7;
  levelChannel<MosfetLevel3, MosfetLevel3Device>(
      perf, card, MosfetLevel3Instance{.w = 10e-6, .l = 2e-6}, "MosfetLevel3",
      "electrical parameters", "mosfet_level3_electrical_2242");
}

/**
 * @brief MosfetLevel3 with every effect of the model on: short and narrow
 *        channel, static feedback, mobility modulation, weak inversion, a
 *        limiting velocity and channel-length modulation.
 */
PERF_TEST(NonlinearPerf, MosfetLevel3ChannelEveryEffect_2242) {
  UB_PERF_GUARD(perf);

  MosfetLevel3Model card;
  card.vto = 0.75;
  card.tox = 18e-9;
  card.nsub = 6e16;
  card.nfs = 3e11;
  card.xj = 0.2e-6;
  card.ld = 0.1e-6;
  card.vmax = 1.2e5;
  card.delta = 0.9;
  card.theta = 0.09;
  card.eta = 0.04;
  card.kappa = 0.6;
  levelChannel<MosfetLevel3, MosfetLevel3Device>(
      perf, card, MosfetLevel3Instance{.w = 8e-6, .l = 1e-6}, "MosfetLevel3", "every effect",
      "mosfet_level3_every_effect_2242");
}

/* ----------------------------- DiodeShockley ----------------------------- */

/**
 * @brief Diode Shockley evaluation throughput.
 */
PERF_TEST(NonlinearPerf, DiodeShockleyEval_1000) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 1000;
  DiodeShockleyParams params;
  volatile double sink = 0.0;

  std::mt19937 gen(42);
  std::uniform_real_distribution<double> vDist(-1.0, 0.8);
  std::vector<double> voltages(COUNT);
  for (auto& v : voltages)
    v = vDist(gen);

  std::printf("\n=== DiodeShockley::current() (%zu evaluations) ===\n", COUNT);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      double sum = 0.0;
      for (double v : voltages) {
        sum += DiodeShockley::current(v, params);
      }
      sink = sum;
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        double sum = 0.0;
        for (double v : voltages) {
          sum += DiodeShockley::current(v, params);
        }
        sink = sum;
      },
      "diode_1000");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu diodes: %8.0f batches/s  (%.2f ns/diode)\n", COUNT, result.callsPerSecond,
              PER_DEVICE);
}

/* ----------------------------- BjtEbersMoll ----------------------------- */

/**
 * @brief BJT Ebers-Moll collector current evaluation.
 */
PERF_TEST(NonlinearPerf, BjtEbersMollEval_500) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 500;
  BjtEbersMollParams params;
  volatile double sink = 0.0;

  std::mt19937 gen(42);
  std::uniform_real_distribution<double> vbeDist(0.0, 0.8);
  std::uniform_real_distribution<double> vbcDist(-5.0, 0.3);

  struct BjtBias {
    double vbe;
    double vbc;
  };
  std::vector<BjtBias> biases(COUNT);
  for (auto& b : biases) {
    b.vbe = vbeDist(gen);
    b.vbc = vbcDist(gen);
  }

  std::printf("\n=== BjtEbersMoll::collectorCurrent() (%zu evaluations) ===\n", COUNT);

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      double sum = 0.0;
      for (const auto& b : biases) {
        sum += BjtEbersMoll::collectorCurrent(b.vbe, b.vbc, params);
      }
      sink = sum;
    }
  });

  auto result = perf.throughputLoop(
      [&] {
        double sum = 0.0;
        for (const auto& b : biases) {
          sum += BjtEbersMoll::collectorCurrent(b.vbe, b.vbc, params);
        }
        sink = sum;
      },
      "bjt_500");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu BJTs: %8.0f batches/s  (%.2f ns/BJT)\n", COUNT, result.callsPerSecond,
              PER_DEVICE);
}

PERF_MAIN()
