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
#include "src/sim/electronics/devices/nonlinear/inc/BjtSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/DiodeShockley.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/JfetSpice.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetBsim3Charge.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetCharge.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel2.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel3.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <random>
#include <utility>
#include <vector>

namespace ub = vernier::bench;
using sim::electronics::algorithms::mna::MnaSystem;
using sim::electronics::algorithms::mna::MnaSystemSparse;
using sim::electronics::algorithms::mna::NetID;
using sim::electronics::devices::nonlinear::BjtEbersMoll;
using sim::electronics::devices::nonlinear::BjtEbersMollParams;
using sim::electronics::devices::nonlinear::BjtSpice;
using sim::electronics::devices::nonlinear::BjtSpiceCharge;
using sim::electronics::devices::nonlinear::BjtSpiceDevice;
using sim::electronics::devices::nonlinear::BjtSpiceModel;
using sim::electronics::devices::nonlinear::BjtSpicePoint;
using sim::electronics::devices::nonlinear::declareMosfetEntries;
using sim::electronics::devices::nonlinear::declareMosfetGateEntries;
using sim::electronics::devices::nonlinear::DiodeShockley;
using sim::electronics::devices::nonlinear::DiodeShockleyParams;
using sim::electronics::devices::nonlinear::DiodeSpice;
using sim::electronics::devices::nonlinear::DiodeSpiceCharge;
using sim::electronics::devices::nonlinear::DiodeSpiceDevice;
using sim::electronics::devices::nonlinear::DiodeSpiceModel;
using sim::electronics::devices::nonlinear::DiodeSpicePoint;
using sim::electronics::devices::nonlinear::JfetSpice;
using sim::electronics::devices::nonlinear::JfetSpiceCharge;
using sim::electronics::devices::nonlinear::JfetSpiceDevice;
using sim::electronics::devices::nonlinear::JfetSpiceModel;
using sim::electronics::devices::nonlinear::JfetSpicePoint;
using sim::electronics::devices::nonlinear::MosfetBsim3;
using sim::electronics::devices::nonlinear::MosfetBsim3ChargeStep;
using sim::electronics::devices::nonlinear::MosfetBsim3Device;
using sim::electronics::devices::nonlinear::MosfetBsim3Instance;
using sim::electronics::devices::nonlinear::MosfetBsim3Model;
using sim::electronics::devices::nonlinear::MosfetChargeStep;
using sim::electronics::devices::nonlinear::MosfetEntries;
using sim::electronics::devices::nonlinear::MosfetFoldedStamp;
using sim::electronics::devices::nonlinear::MosfetGateEntries;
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
using sim::electronics::devices::nonlinear::MosfetOperatingPoint;
using sim::electronics::devices::nonlinear::stampMosfetBsim3Charge;
using sim::electronics::devices::nonlinear::stampMosfetCharge;
using sim::electronics::devices::nonlinear::stampMosfetFolded;
using sim::electronics::devices::nonlinear::stampMosfetOperatingPoint;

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
 * @tparam Level The model: MosfetLevel2, MosfetLevel3 or MosfetBsim3.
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

/* ----------------------------- Stamps ----------------------------- */

/// How a benchmark adds a device to a system.
enum class StampRoute {
  DENSE,   ///< The linearization, into a dense system by its nets.
  ENTRIES, ///< The linearization and the five capacitance branches, through declared entries.
  FOLDED   ///< The same, summed into a folded stamp and added from it.
};

/**
 * @brief The stamps of 2242 evaluated LEVEL=2 devices into one system.
 *
 * Each device is on four nets of its own, or on three with its bulk on its
 * source's, as most transistors are wired. The devices are evaluated once,
 * outside the measurement: a batch is the stamps alone.
 */
template <typename Perf>
static void levelStamps(Perf& perf, StampRoute route, bool bulkOnSource, const char* what,
                        const char* label) {
  const std::size_t COUNT = 2242;
  const std::size_t NET_COUNT = 64;
  struct Stamped {
    NetID drain;
    NetID gate;
    NetID source;
    NetID bulk;
    double vd;
    double vg;
    double vs;
    double vb;
    MosfetOperatingPoint at;
    MosfetEntries entries;
    MosfetGateEntries gateRow;
  };

  MosfetLevel2Model card;
  card.vto = 0.8;
  card.kp = 60e-6;
  card.gamma = 0.5;
  card.phi = 0.65;
  card.lambda = 0.02;
  MosfetLevel2Device device;
  ASSERT_TRUE(MosfetLevel2::prepare(card, MosfetLevel2Instance{.w = 10e-6, .l = 2e-6}, device));
  MosfetChargeStep step;
  step.gateSource = {1.0e-3, 2.0e-5};
  step.gateDrain = {3.0e-4, -5.0e-6};
  step.gateBulk = {7.0e-5, 1.1e-6};
  step.bulkDrain = {1.3e-4, -1.7e-6};
  step.bulkSource = {1.9e-4, 2.3e-6};

  MnaSystem dense(NET_COUNT);
  MnaSystemSparse sparse(NET_COUNT);
  std::vector<Stamped> devices(COUNT);
  std::mt19937 gen(44);
  std::uniform_real_distribution<double> volts(0.0, 5.0);
  std::uniform_real_distribution<double> below(0.0, 3.0);
  for (std::size_t k = 0; k < COUNT; ++k) {
    Stamped& d = devices[k];
    const auto FIRST = static_cast<NetID>(1 + 4 * (k % 15));
    d.drain = FIRST;
    d.gate = FIRST + 1;
    d.source = FIRST + 2;
    d.bulk = bulkOnSource ? d.source : FIRST + 3;
    d.vd = volts(gen);
    d.vg = volts(gen);
    d.vs = volts(gen);
    d.vb = bulkOnSource ? d.vs : d.vs - below(gen);
    d.at = MosfetLevel2::evaluate(d.vd, d.vg, d.vs, d.vb, device);
    d.entries = declareMosfetEntries(sparse, d.drain, d.gate, d.source, d.bulk);
    d.gateRow = declareMosfetGateEntries(sparse, d.drain, d.gate, d.source, d.bulk);
  }

  std::printf("\n=== MOSFET stamps, %s (%zu devices) ===\n", what, COUNT);

  const auto BATCH = [&] {
    for (const Stamped& d : devices) {
      if (route == StampRoute::DENSE) {
        stampMosfetOperatingPoint(dense, d.drain, d.gate, d.source, d.bulk, d.vd, d.vg, d.vs, d.vb,
                                  d.at);
      } else if (route == StampRoute::ENTRIES) {
        stampMosfetOperatingPoint(sparse, d.entries, d.drain, d.source, d.bulk, d.vd, d.vg, d.vs,
                                  d.vb, d.at);
        stampMosfetCharge(sparse, d.entries, d.gateRow, d.drain, d.gate, d.source, d.bulk, step);
      } else {
        MosfetFoldedStamp folded;
        stampMosfetOperatingPoint(folded, d.entries.ties, d.vd, d.vg, d.vs, d.vb, d.at);
        stampMosfetCharge(folded, d.entries.ties, step);
        stampMosfetFolded(sparse, d.entries, d.gateRow, d.drain, d.gate, d.source, d.bulk, folded);
      }
    }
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
}

/** @brief The dense stamp of a linearization, each device on four nets. */
PERF_TEST(NonlinearPerf, MosfetStampDense_2242) {
  UB_PERF_GUARD(perf);
  levelStamps(perf, StampRoute::DENSE, false, "dense, four nets", "mosfet_stamp_dense_2242");
}

/** @brief The dense stamp of a linearization, each device's bulk on its source. */
PERF_TEST(NonlinearPerf, MosfetStampDenseBulkOnSource_2242) {
  UB_PERF_GUARD(perf);
  levelStamps(perf, StampRoute::DENSE, true, "dense, bulk on source",
              "mosfet_stamp_dense_bulk_on_source_2242");
}

/** @brief Linearization and capacitance branches through declared entries, four nets. */
PERF_TEST(NonlinearPerf, MosfetStampEntries_2242) {
  UB_PERF_GUARD(perf);
  levelStamps(perf, StampRoute::ENTRIES, false, "declared entries, four nets",
              "mosfet_stamp_entries_2242");
}

/** @brief Linearization and capacitance branches through declared entries, bulk on source. */
PERF_TEST(NonlinearPerf, MosfetStampEntriesBulkOnSource_2242) {
  UB_PERF_GUARD(perf);
  levelStamps(perf, StampRoute::ENTRIES, true, "declared entries, bulk on source",
              "mosfet_stamp_entries_bulk_on_source_2242");
}

/** @brief Linearization and capacitance branches folded and added, four nets. */
PERF_TEST(NonlinearPerf, MosfetStampFolded_2242) {
  UB_PERF_GUARD(perf);
  levelStamps(perf, StampRoute::FOLDED, false, "folded, four nets", "mosfet_stamp_folded_2242");
}

/** @brief Linearization and capacitance branches folded and added, bulk on source. */
PERF_TEST(NonlinearPerf, MosfetStampFoldedBulkOnSource_2242) {
  UB_PERF_GUARD(perf);
  levelStamps(perf, StampRoute::FOLDED, true, "folded, bulk on source",
              "mosfet_stamp_folded_bulk_on_source_2242");
}

/* ----------------------------- MosfetBsim3 ----------------------------- */

/// A card with every part of the static model on, for a 0.18 um channel:
/// short and narrow channel terms, gate depletion, series resistance, bias
/// dependent width, every output resistance term and the substrate current.
/// The values are made up; none is a process's.
static MosfetBsim3Model bsim3EveryEffectCard() {
  MosfetBsim3Model card;
  card.tox = 4.1e-9;
  card.xj = {1.0e-7};
  card.nch.value = 2.35e17;
  card.ngate = {8.0e19};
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
  card.eta0 = {3.0e-3};
  card.etab = {1.0e-3};
  card.dsub.value = 0.02;
  card.voff = {-0.09};
  card.nfactor = {2.2};
  card.cit = {1.0e-4};
  card.cdscd = {1.0e-5};
  card.cdscb = {-1.0e-5};
  card.u0.value = 262.0;
  card.ua = {-1.4e-9};
  card.ub = {2.3e-18};
  card.uc.value = 5.2e-11;
  card.vsat = {1.02e5};
  card.a0 = {1.9};
  card.ags = {0.42};
  card.a2 = {0.9};
  card.b0 = {1.0e-8};
  card.b1 = {5.0e-7};
  card.keta = {-0.009};
  card.lint = 1.5e-8;
  card.wint = 1.0e-8;
  card.dwg = {-4.0e-9};
  card.dwb = {1.0e-8};
  card.rdsw = {150.0};
  card.prwg = {0.5};
  card.prwb = {-0.2};
  card.pclm = {0.73};
  card.pdiblc1 = {0.17};
  card.pdiblc2 = {3.0e-3};
  card.pdiblcb = {-0.1};
  card.drout = {0.76};
  card.pscbe1 = {8.9e9};
  card.pscbe2 = {3.3e-9};
  card.pvag = {4.0e-3};
  card.alpha0 = {2.0e-8};
  card.alpha1 = {0.1};
  card.beta0 = {18.0};
  return card;
}

/**
 * @brief MosfetBsim3 with a card of defaults: no series resistance, gate
 *        depletion or substrate current, on the default 5 um square device.
 */
PERF_TEST(NonlinearPerf, MosfetBsim3ChannelDefaults_2242) {
  UB_PERF_GUARD(perf);

  levelChannel<MosfetBsim3, MosfetBsim3Device>(perf, MosfetBsim3Model{}, MosfetBsim3Instance{},
                                               "MosfetBsim3", "defaults",
                                               "mosfet_bsim3_defaults_2242");
}

/** @brief MosfetBsim3 with every part of the static model on, at reverse body bias. */
PERF_TEST(NonlinearPerf, MosfetBsim3ChannelEveryEffect_2242) {
  UB_PERF_GUARD(perf);

  levelChannel<MosfetBsim3, MosfetBsim3Device>(
      perf, bsim3EveryEffectCard(), MosfetBsim3Instance{.w = 1.0e-6, .l = 0.18e-6}, "MosfetBsim3",
      "every effect", "mosfet_bsim3_every_effect_2242");
}

/**
 * @brief The same with the bulk at the source's voltage, where the model
 *        reuses the device's prepared body state.
 */
PERF_TEST(NonlinearPerf, MosfetBsim3ChannelBulkAtSource_2242) {
  UB_PERF_GUARD(perf);

  levelChannel<MosfetBsim3, MosfetBsim3Device>(
      perf, bsim3EveryEffectCard(), MosfetBsim3Instance{.w = 1.0e-6, .l = 0.18e-6}, "MosfetBsim3",
      "every effect, bulk at the source", "mosfet_bsim3_bulk_at_source_2242", true);
}

/**
 * @brief Stored charge (the three terminal charges and their capacitances)
 *        of one prepared MosfetBsim3 device over 2242 biases at reverse body
 *        bias.
 */
template <typename Perf>
static void bsim3Stored(Perf& perf, const MosfetBsim3Model& card,
                        const MosfetBsim3Instance& instance, const char* what, const char* label) {
  const std::size_t COUNT = 2242;
  const auto BIASES = generateMosfetBias(COUNT);
  std::vector<double> vbs(COUNT, 0.0);
  std::mt19937 gen(43);
  std::uniform_real_distribution<double> vbsDist(-3.0, 0.0);
  for (double& v : vbs) {
    v = vbsDist(gen);
  }
  MosfetBsim3Device device;
  ASSERT_TRUE(MosfetBsim3::prepare(card, instance, device));
  volatile double sink = 0.0;

  std::printf("\n=== MosfetBsim3::stored(), %s (%zu evaluations) ===\n", what, COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (std::size_t k = 0; k < COUNT; ++k) {
      const auto AT = MosfetBsim3::stored(BIASES[k].vds, BIASES[k].vgs, 0.0, vbs[k], device);
      sum += AT.gate + AT.bulk + AT.drain + AT.cgg + AT.cgd + AT.cgs + AT.cbg + AT.cbd + AT.cbs +
             AT.cdg + AT.cdd + AT.cds;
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
 * @brief What a MosfetBsim3 device of a card of defaults stores, on the 5 um
 *        square device with a diffusion at each end.
 */
PERF_TEST(NonlinearPerf, MosfetBsim3StoredDefaults_2242) {
  UB_PERF_GUARD(perf);

  bsim3Stored(perf, MosfetBsim3Model{},
              MosfetBsim3Instance{.ad = 10.0e-12, .as = 10.0e-12, .pd = 14.0e-6, .ps = 14.0e-6},
              "defaults", "mosfet_bsim3_stored_defaults_2242");
}

/**
 * @brief The same of the every-effect card with lightly doped overlaps, a
 *        turn-on of the charge's own and three-part junctions.
 */
PERF_TEST(NonlinearPerf, MosfetBsim3StoredEveryEffect_2242) {
  UB_PERF_GUARD(perf);

  MosfetBsim3Model card = bsim3EveryEffectCard();
  card.cgsl = {1.2e-10};
  card.cgdl = {1.7e-10};
  card.ckappa = {0.45};
  card.noff = {1.8};
  card.voffcv = {-0.07};
  card.acde = {0.7};
  card.moin = {9.0};
  card.clc = {2.0e-7};
  card.cle = {0.8};
  card.cjswg = 3.3e-10;
  card.mjswg = 0.5;
  card.pbswg = 0.91;
  bsim3Stored(
      perf, card,
      MosfetBsim3Instance{
          .w = 1.0e-6, .l = 0.18e-6, .ad = 0.5e-12, .as = 0.8e-12, .pd = 0.6e-6, .ps = 3.6e-6},
      "every effect", "mosfet_bsim3_stored_every_effect_2242");
}

/** @brief How a stamped BSIM3 device's four terminals are wired. */
enum class Bsim3Wiring { FOUR_NETS, BULK_ON_SOURCE, GATE_ON_DRAIN };

/**
 * @brief The stamp of a BSIM3 device's charge step into a sparse system.
 *
 * One step with a value of its own in every place, stamped for each device
 * through its declared entries, or summed into a folded stamp and added from
 * it. A device with its bulk on its source or its gate on its drain is
 * stamped by its three nets.
 */
template <typename Perf>
static void bsim3ChargeStamps(Perf& perf, bool folds, Bsim3Wiring wiring, const char* what,
                              const char* label) {
  const std::size_t COUNT = 2242;
  const std::size_t NET_COUNT = 64;
  struct Stamped {
    NetID drain;
    NetID gate;
    NetID source;
    NetID bulk;
    MosfetEntries entries;
    MosfetGateEntries gateRow;
  };

  MosfetBsim3ChargeStep step;
  double value = 1.0e-3;
  for (auto& row : step.siemens) {
    for (const std::size_t COLUMN :
         {MosfetEntries::COLUMN_DRAIN, MosfetEntries::COLUMN_GATE, MosfetEntries::COLUMN_SOURCE}) {
      row[COLUMN] = value;
      value = -1.3 * value + 2.0e-4;
    }
    row[MosfetEntries::COLUMN_BULK] =
        -(row[MosfetEntries::COLUMN_DRAIN] + row[MosfetEntries::COLUMN_GATE] +
          row[MosfetEntries::COLUMN_SOURCE]);
  }
  step.amperes = {2.0e-4, -5.0e-4, 1.1e-3};

  MnaSystemSparse sparse(NET_COUNT);
  std::vector<Stamped> devices(COUNT);
  for (std::size_t k = 0; k < COUNT; ++k) {
    Stamped& d = devices[k];
    const auto FIRST = static_cast<NetID>(1 + 4 * (k % 15));
    d.drain = FIRST;
    d.gate = wiring == Bsim3Wiring::GATE_ON_DRAIN ? d.drain : FIRST + 1;
    d.source = FIRST + 2;
    d.bulk = wiring == Bsim3Wiring::BULK_ON_SOURCE ? d.source : FIRST + 3;
    d.entries = declareMosfetEntries(sparse, d.drain, d.gate, d.source, d.bulk);
    d.gateRow = declareMosfetGateEntries(sparse, d.drain, d.gate, d.source, d.bulk);
  }

  std::printf("\n=== BSIM3 charge stamps, %s (%zu devices) ===\n", what, COUNT);

  const auto BATCH = [&] {
    for (const Stamped& d : devices) {
      if (folds) {
        MosfetFoldedStamp folded;
        stampMosfetBsim3Charge(folded, d.entries.ties, step);
        stampMosfetFolded(sparse, d.entries, d.gateRow, d.drain, d.gate, d.source, d.bulk, folded);
      } else {
        stampMosfetBsim3Charge(sparse, d.entries, d.gateRow, d.drain, d.gate, d.source, d.bulk,
                               step);
      }
    }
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
}

/** @brief A BSIM3 charge step through declared entries, each device on four nets. */
PERF_TEST(NonlinearPerf, MosfetBsim3ChargeStampEntries_2242) {
  UB_PERF_GUARD(perf);
  bsim3ChargeStamps(perf, false, Bsim3Wiring::FOUR_NETS, "entries, four nets",
                    "mosfet_bsim3_charge_stamp_entries_2242");
}

/** @brief A BSIM3 charge step through declared entries, each device's bulk on its source. */
PERF_TEST(NonlinearPerf, MosfetBsim3ChargeStampEntriesBulkOnSource_2242) {
  UB_PERF_GUARD(perf);
  bsim3ChargeStamps(perf, false, Bsim3Wiring::BULK_ON_SOURCE, "entries, bulk on source",
                    "mosfet_bsim3_charge_stamp_entries_bulk_on_source_2242");
}

/** @brief A BSIM3 charge step through declared entries, each device's gate on its drain. */
PERF_TEST(NonlinearPerf, MosfetBsim3ChargeStampEntriesGateOnDrain_2242) {
  UB_PERF_GUARD(perf);
  bsim3ChargeStamps(perf, false, Bsim3Wiring::GATE_ON_DRAIN, "entries, gate on drain",
                    "mosfet_bsim3_charge_stamp_entries_gate_on_drain_2242");
}

/** @brief A BSIM3 charge step summed into a folded stamp and added, each device on four nets. */
PERF_TEST(NonlinearPerf, MosfetBsim3ChargeStampFolded_2242) {
  UB_PERF_GUARD(perf);
  bsim3ChargeStamps(perf, true, Bsim3Wiring::FOUR_NETS, "folded, four nets",
                    "mosfet_bsim3_charge_stamp_folded_2242");
}

/** @brief A BSIM3 charge step summed into a folded stamp and added, bulk on the source. */
PERF_TEST(NonlinearPerf, MosfetBsim3ChargeStampFoldedBulkOnSource_2242) {
  UB_PERF_GUARD(perf);
  bsim3ChargeStamps(perf, true, Bsim3Wiring::BULK_ON_SOURCE, "folded, bulk on source",
                    "mosfet_bsim3_charge_stamp_folded_bulk_on_source_2242");
}

/** @brief A BSIM3 charge step summed into a folded stamp and added, gate on the drain. */
PERF_TEST(NonlinearPerf, MosfetBsim3ChargeStampFoldedGateOnDrain_2242) {
  UB_PERF_GUARD(perf);
  bsim3ChargeStamps(perf, true, Bsim3Wiring::GATE_ON_DRAIN, "folded, gate on drain",
                    "mosfet_bsim3_charge_stamp_folded_gate_on_drain_2242");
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

/* ----------------------------- DiodeSpice ----------------------------- */

namespace {

/// A rectifier's card with a breakdown voltage, both knees and both charges.
DiodeSpiceDevice spiceRectifier() {
  DiodeSpiceModel card;
  card.is = 2.5e-9;
  card.n = 1.8;
  card.rs = 0.6;
  card.bv = 75.0;
  card.ikf = 2.0e-3;
  card.ikr = 4.0e-6;
  card.cjo = 4.0e-12;
  card.vj = 0.6;
  card.m = 0.33;
  card.tt = 6.0e-9;
  DiodeSpiceDevice device;
  if (!DiodeSpice::prepare(card, {}, device)) {
    std::printf("  the benchmark's diode card is refused\n");
  }
  return device;
}

/// Junction voltages spread as the Shockley benchmark's are.
std::vector<double> diodeVolts(std::size_t count) {
  std::mt19937 gen(42);
  std::uniform_real_distribution<double> vDist(-1.0, 0.8);
  std::vector<double> voltages(count);
  for (auto& v : voltages) {
    v = vDist(gen);
  }
  return voltages;
}

} // namespace

/**
 * @brief SPICE diode: the junction's current and conductance at a voltage.
 */
PERF_TEST(NonlinearPerf, DiodeSpiceEval_1000) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 1000;
  const DiodeSpiceDevice DEVICE = spiceRectifier();
  const std::vector<double> VOLTAGES = diodeVolts(COUNT);
  volatile double sink = 0.0;

  std::printf("\n=== DiodeSpice::evaluate() (%zu evaluations) ===\n", COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (const double V : VOLTAGES) {
      const DiodeSpicePoint AT = DiodeSpice::evaluate(V, DEVICE);
      sum += AT.current + AT.conductance;
    }
    sink = sum;
  };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      BATCH();
    }
  });
  auto result = perf.throughputLoop(BATCH, "diode_spice_eval_1000");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu diodes: %8.0f batches/s  (%.2f ns/diode)\n", COUNT, result.callsPerSecond,
              PER_DEVICE);
}

/**
 * @brief SPICE diode: what a step in time evaluates, the current and the charge.
 */
PERF_TEST(NonlinearPerf, DiodeSpiceEvalAndCharge_1000) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 1000;
  const DiodeSpiceDevice DEVICE = spiceRectifier();
  const std::vector<double> VOLTAGES = diodeVolts(COUNT);
  volatile double sink = 0.0;

  std::printf("\n=== DiodeSpice::evaluate() and charge() (%zu evaluations) ===\n", COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (const double V : VOLTAGES) {
      const DiodeSpicePoint AT = DiodeSpice::evaluate(V, DEVICE);
      const DiodeSpiceCharge STORED = DiodeSpice::charge(V, AT, DEVICE);
      sum += AT.current + AT.conductance + STORED.coulombs + STORED.farads;
    }
    sink = sum;
  };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      BATCH();
    }
  });
  auto result = perf.throughputLoop(BATCH, "diode_spice_eval_and_charge_1000");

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

/* ----------------------------- BjtSpice ----------------------------- */

namespace {

/// A switching transistor's card with every part of the model present.
BjtSpiceDevice spiceSwitchingTransistor() {
  BjtSpiceModel card;
  card.is = 1.4e-14;
  card.bf = 255.0;
  card.nf = 1.02;
  card.vaf = 74.0;
  card.ikf = 0.28;
  card.ise = 1.4e-14;
  card.ne = 1.31;
  card.br = 6.1;
  card.nr = 1.01;
  card.var = 28.0;
  card.ikr = 0.012;
  card.isc = 3.0e-13;
  card.nc = 1.9;
  card.rb = 10.0;
  card.rbm = 2.5;
  card.re = 0.4;
  card.rc = 1.0;
  card.cje = 2.2e-11;
  card.vje = 0.71;
  card.mje = 0.38;
  card.tf = 4.1e-10;
  card.xtf = 3.0;
  card.vtf = 1.7;
  card.itf = 0.6;
  card.cjc = 7.3e-12;
  card.vjc = 0.68;
  card.mjc = 0.34;
  card.xcjc = 0.6;
  card.tr = 4.6e-8;
  BjtSpiceDevice device;
  if (!BjtSpice::prepare(card, {}, device)) {
    std::printf("  the benchmark's transistor card is refused\n");
  }
  return device;
}

/// Junction voltage pairs from cut-off through forward active to saturation.
std::vector<std::pair<double, double>> transistorVolts(std::size_t count) {
  std::mt19937 gen(42);
  std::uniform_real_distribution<double> vbeDist(-0.5, 0.8);
  std::uniform_real_distribution<double> vbcDist(-5.0, 0.6);
  std::vector<std::pair<double, double>> voltages(count);
  for (auto& v : voltages) {
    v = {vbeDist(gen), vbcDist(gen)};
  }
  return voltages;
}

} // namespace

/**
 * @brief SPICE transistor: the currents and conductances at a pair of junction voltages.
 */
PERF_TEST(NonlinearPerf, BjtSpiceEval_1000) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 1000;
  const BjtSpiceDevice DEVICE = spiceSwitchingTransistor();
  const std::vector<std::pair<double, double>> VOLTAGES = transistorVolts(COUNT);
  volatile double sink = 0.0;

  std::printf("\n=== BjtSpice::evaluate() (%zu evaluations) ===\n", COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (const auto& [VBE, VBC] : VOLTAGES) {
      const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, DEVICE);
      sum +=
          AT.collectorCurrent + AT.baseCurrent + AT.gm + AT.go + AT.gpi + AT.gmu + AT.baseSiemens;
    }
    sink = sum;
  };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      BATCH();
    }
  });
  auto result = perf.throughputLoop(BATCH, "bjt_spice_eval_1000");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu transistors: %8.0f batches/s  (%.2f ns/transistor)\n", COUNT,
              result.callsPerSecond, PER_DEVICE);
}

/**
 * @brief SPICE transistor: what a step in time evaluates, the currents and the charges.
 */
PERF_TEST(NonlinearPerf, BjtSpiceEvalAndCharge_1000) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 1000;
  const BjtSpiceDevice DEVICE = spiceSwitchingTransistor();
  const std::vector<std::pair<double, double>> VOLTAGES = transistorVolts(COUNT);
  volatile double sink = 0.0;

  std::printf("\n=== BjtSpice::evaluate() and charge() (%zu evaluations) ===\n", COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (const auto& [VBE, VBC] : VOLTAGES) {
      const BjtSpicePoint AT = BjtSpice::evaluate(VBE, VBC, DEVICE);
      const BjtSpiceCharge STORED = BjtSpice::charge(VBE, VBC, VBC, AT, DEVICE);
      sum += AT.collectorCurrent + AT.baseCurrent + STORED.be + STORED.beFarads +
             STORED.beByVbcFarads + STORED.bc + STORED.bcFarads + STORED.bx + STORED.bxFarads;
    }
    sink = sum;
  };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      BATCH();
    }
  });
  auto result = perf.throughputLoop(BATCH, "bjt_spice_eval_and_charge_1000");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu transistors: %8.0f batches/s  (%.2f ns/transistor)\n", COUNT,
              result.callsPerSecond, PER_DEVICE);
}

/* ----------------------------- JfetSpice ----------------------------- */

namespace {

/// A small-signal transistor's card with every part of the model present.
JfetSpiceDevice spiceSmallSignalJfet() {
  JfetSpiceModel card;
  card.vto = -1.4;
  card.beta = 1.3e-3;
  card.lambda = 4.0e-3;
  card.b = 0.8;
  card.rd = 12.0;
  card.rs = 9.0;
  card.is = 3.0e-14;
  card.cgs = 4.0e-12;
  card.cgd = 2.0e-12;
  card.pb = 0.8;
  JfetSpiceDevice device;
  if (!JfetSpice::prepare(card, {}, device)) {
    std::printf("  the benchmark's transistor card is refused\n");
  }
  return device;
}

/// Gate junction voltage pairs: cut off, saturated and linear, the drain to either side
/// of the source, and a gate junction forward now and then.
std::vector<std::pair<double, double>> jfetVolts(std::size_t count) {
  std::mt19937 gen(42);
  std::uniform_real_distribution<double> vgsDist(-2.5, 0.6);
  std::uniform_real_distribution<double> vdsDist(-1.0, 6.0);
  std::vector<std::pair<double, double>> voltages(count);
  for (auto& v : voltages) {
    const double VGS = vgsDist(gen);
    v = {VGS, VGS - vdsDist(gen)};
  }
  return voltages;
}

} // namespace

/**
 * @brief SPICE junction field-effect transistor: the currents and conductances at a pair
 *        of gate junction voltages.
 */
PERF_TEST(NonlinearPerf, JfetSpiceEval_1000) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 1000;
  const JfetSpiceDevice DEVICE = spiceSmallSignalJfet();
  const std::vector<std::pair<double, double>> VOLTAGES = jfetVolts(COUNT);
  volatile double sink = 0.0;

  std::printf("\n=== JfetSpice::evaluate() (%zu evaluations) ===\n", COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (const auto& [VGS, VGD] : VOLTAGES) {
      const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, DEVICE);
      sum += AT.channelCurrent + AT.gateSourceCurrent + AT.gateDrainCurrent + AT.gm + AT.gds +
             AT.ggs + AT.ggd;
    }
    sink = sum;
  };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      BATCH();
    }
  });
  auto result = perf.throughputLoop(BATCH, "jfet_spice_eval_1000");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu transistors: %8.0f batches/s  (%.2f ns/transistor)\n", COUNT,
              result.callsPerSecond, PER_DEVICE);
}

/**
 * @brief SPICE junction field-effect transistor: what a step in time evaluates, the
 *        currents and the charges.
 */
PERF_TEST(NonlinearPerf, JfetSpiceEvalAndCharge_1000) {
  UB_PERF_GUARD(perf);

  const std::size_t COUNT = 1000;
  const JfetSpiceDevice DEVICE = spiceSmallSignalJfet();
  const std::vector<std::pair<double, double>> VOLTAGES = jfetVolts(COUNT);
  volatile double sink = 0.0;

  std::printf("\n=== JfetSpice::evaluate() and charge() (%zu evaluations) ===\n", COUNT);

  const auto BATCH = [&] {
    double sum = 0.0;
    for (const auto& [VGS, VGD] : VOLTAGES) {
      const JfetSpicePoint AT = JfetSpice::evaluate(VGS, VGD, DEVICE);
      const JfetSpiceCharge STORED = JfetSpice::charge(VGS, VGD, DEVICE);
      sum += AT.channelCurrent + AT.gateSourceCurrent + AT.gateDrainCurrent + STORED.gs +
             STORED.gsFarads + STORED.gd + STORED.gdFarads;
    }
    sink = sum;
  };
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles(); ++i) {
      BATCH();
    }
  });
  auto result = perf.throughputLoop(BATCH, "jfet_spice_eval_and_charge_1000");

  const double PER_DEVICE = 1.0e9 / (result.callsPerSecond * static_cast<double>(COUNT));
  std::printf("  %zu transistors: %8.0f batches/s  (%.2f ns/transistor)\n", COUNT,
              result.callsPerSecond, PER_DEVICE);
}

PERF_MAIN()
