#ifndef APEX_TRANSIENTSOLVER_HPP
#define APEX_TRANSIENTSOLVER_HPP
/**
 * @file TransientSolver.hpp
 * @brief Time-domain circuit simulation engine.
 *
 * Advances circuit state through time using companion models for reactive
 * elements (capacitors, inductors). Supports multiple integration methods
 * and interfaces with the MNA solver for each time step.
 *
 * Usage:
 * 1. Create TransientSolver with net count
 * 2. Add reactive elements via companions()
 * 3. Set up static stamping callback for resistors, sources
 * 4. Call run() with configuration
 *
 * @note Initialization is NOT RT-safe (allocates).
 * @note step() is NOT RT-safe: the dense paths build the system they stamp
 *       into at every call, and the sparse paths factorize. Room in the
 *       workspaces keeps the matrix and factor storage from growing; it
 *       does not make a step allocation-free.
 */

#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/algorithms/mna/inc/MnaSystemSparse.hpp"
#include "src/sim/electronics/algorithms/companions/inc/CompanionModels.hpp"
#include "src/sim/electronics/algorithms/transient/inc/TransientConfig.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace sim::electronics::algorithms::transient {

using algorithms::companions::CompanionSet;
using algorithms::mna::MnaFactorizedWorkspace;
using algorithms::mna::MnaResult;
using algorithms::mna::MnaSolveWorkspace;
using algorithms::mna::MnaSystem;
using algorithms::mna::MnaSystemSparse;
using algorithms::mna::NetID;

/* ----------------------------- StampCallback ----------------------------- */

/**
 * @brief Callback type for stamping static circuit elements.
 *
 * Called before each solve to stamp resistors, voltage sources, etc.
 * The callback should stamp all non-reactive elements.
 *
 * @param mna MNA system to stamp into.
 * @param time Current simulation time.
 */
using StampCallback = std::function<void(MnaSystem& mna, double time)>;

/**
 * @brief Stateful stamp callback that also receives previous node voltages.
 *
 * Called before each solve to stamp all circuit elements. The prevVoltages
 * vector contains node voltages from the previous time step (or zeros for
 * the first step / DC operating point).
 *
 * @param mna MNA system to stamp into.
 * @param time Current simulation time.
 * @param prevVoltages Node voltages from previous time step.
 */
using StatefulStampCallback =
    std::function<void(MnaSystem& mna, double time, const std::vector<double>& prevVoltages)>;

/**
 * @brief Stateful stamp callback for sparse MNA system.
 *
 * Same as StatefulStampCallback but for sparse matrix representation.
 *
 * @param mna Sparse MNA system to stamp into.
 * @param time Current simulation time.
 * @param prevVoltages Node voltages from previous time step.
 */
using StatefulStampCallbackSparse =
    std::function<void(MnaSystemSparse& mna, double time, const std::vector<double>& prevVoltages)>;

/* ----------------------------- TransientSolver ----------------------------- */

/**
 * @brief Time-domain transient simulation engine.
 *
 * Implements multiple integration methods for circuit simulation using
 * companion models for reactive elements (capacitors, inductors).
 *
 * Supported integration methods:
 * - BACKWARD_EULER: First-order implicit, A-stable, energy dissipative
 * - TRAPEZOIDAL:    Second-order implicit, A-stable, energy conserving
 * - GEAR2 (BDF2):   Second-order implicit, L-stable (history pending)
 *
 * The integration method is set via TransientConfig::method or by calling
 * setIntegrationMethod() before simulation. The method affects how companion
 * models discretize reactive elements (geq() and ieq() calculations).
 *
 * Usage example:
 * ```cpp
 * TransientSolver solver(netCount);
 * solver.companions().addCapacitor(1, 0, 1e-6);
 * solver.setIntegrationMethod(IntegrationMethod::TRAPEZOIDAL);
 * TransientResult result = solver.run(config);
 * ```
 *
 * Performance optimizations:
 * - Cached LU factorization for constant-topology circuits
 * - Sparse LU solver (Eigen::SparseLU or KLU) for low-fill matrices
 * - CUDA acceleration via MnaSystemCuda
 */
class TransientSolver {
public:
  /**
   * @brief Construct solver for a circuit with given net count.
   * @param netCount Number of nets (including ground at 0).
   * @note NOT RT-safe: allocates internal storage.
   */
  explicit TransientSolver(std::size_t netCount);

  /* ----------------------------- Configuration ----------------------------- */

  /**
   * @brief Access companion models for adding reactive elements.
   *
   * A sparse step solved by Newton iteration stamps the reactive elements
   * once, before its first iteration, and is accepted from what it stamped.
   * What a stamp callback writes to the set while the step is being solved
   * does not enter that step: a changed value or net is in the equations
   * from the next step, a changed history is replaced by the step's own,
   * and an element that is added starts with the next step, as it was
   * added. The pre-batch callback runs before the stamp: what it changes
   * is in the step it precedes.
   *
   * @return Reference to companion set.
   * @note RT-safe: accessor.
   */
  [[nodiscard]] CompanionSet& companions() noexcept { return companions_; }
  [[nodiscard]] const CompanionSet& companions() const noexcept { return companions_; }

  /**
   * @brief Set callback for stamping static elements.
   * @param cb Callback function.
   *
   * This callback is invoked at each time step before solving.
   * It should stamp all resistors, voltage sources, current sources, etc.
   * A step can call it more than once (a step that finds the workspaces too
   * small stamps again; a factorization that is kept is stamped for, and so
   * is the step it serves; a step that falls back is stamped again): it
   * stamps the same circuit each time and advances nothing of its own.
   * @note NOT RT-safe: moves std::function (may allocate).
   */
  void setStampCallback(StampCallback cb) { stampCallback_ = std::move(cb); }

  /**
   * @brief Set stateful callback for stamping circuit elements.
   * @param cb Callback function receiving MNA system, time, and previous voltages.
   *
   * Stateful callbacks receive previous node voltages, allowing components
   * to read their terminal voltages from the prior time step. This is
   * required by components whose stamp depends on prior state (e.g.,
   * digital registers, full adders).
   *
   * @note Mutually exclusive with setStampCallback(). If both are set,
   *       the stateful callback takes priority.
   * @note NOT RT-safe: moves std::function (may allocate).
   */
  void setStatefulStampCallback(StatefulStampCallback cb) {
    statefulStampCallback_ = std::move(cb);
  }

  /**
   * @brief Set stateful callback for sparse stamping.
   * @param cb Callback function for sparse MNA system.
   *
   * Used when sparse solver is enabled. If not set, sparse mode will fail.
   * @note NOT RT-safe: moves std::function (may allocate).
   */
  void setStatefulStampCallbackSparse(StatefulStampCallbackSparse cb) {
    statefulStampCallbackSparse_ = std::move(cb);
  }

  /* ----------------------------- Simulation ----------------------------- */

  /**
   * @brief Run transient simulation with given configuration.
   * @param config Simulation parameters.
   * @param recordHistory If true, save all time points to result.history.
   * @return Simulation result with final state and optional history.
   *
   * @note NOT RT-safe: may allocate for history storage.
   */
  TransientResult run(const TransientConfig& config, bool recordHistory = false);

  /**
   * @brief Execute a single time step.
   * @param dt Time step size in seconds.
   * @param state Current state (updated in place).
   * @return Status code.
   *
   * @note NOT RT-safe: the dense paths construct their stamping system at
   *       each call, and the sparse paths analyse and factorize.
   */
  TransientStatus step(double dt, TransientState& state);

  /**
   * @brief Compute DC operating point.
   * @param state Output state for DC solution.
   * @return Status code.
   *
   * Solves the circuit with capacitors open and inductors shorted.
   * @note NOT RT-safe: allocates MNA workspace.
   */
  TransientStatus computeDC(TransientState& state);

  /* ----------------------------- Accessors ----------------------------- */

  /**
   * @brief Get current simulation time.
   * @return Time in seconds.
   * @note RT-safe: accessor.
   */
  [[nodiscard]] double time() const noexcept { return time_; }

  /**
   * @brief Get net count.
   * @return Number of nets.
   * @note RT-safe: accessor.
   */
  [[nodiscard]] std::size_t netCount() const noexcept { return netCount_; }

  /**
   * @brief Reset solver state.
   *
   * Clears time, resets companions, prepares for new simulation.
   * @note RT-safe: resets scalar fields only.
   */
  void reset() noexcept;

  /**
   * @brief Set integration method for companion models.
   * @param method Integration method to use.
   *
   * This affects the discretization of reactive elements (capacitors, inductors).
   * Default is Backward Euler. Must be set before run() or step() calls.
   * @note RT-safe: sets scalar field.
   */
  void setIntegrationMethod(IntegrationMethod method) noexcept { method_ = method; }

  /**
   * @brief Get current integration method.
   * @return Integration method being used.
   * @note RT-safe: accessor.
   */
  [[nodiscard]] IntegrationMethod integrationMethod() const noexcept { return method_; }

private:
  std::size_t netCount_;
  double time_ = 0.0;
  /// What an inductor is at an operating point: a conductance large beside the circuit's,
  /// through which its resting current is found. 1 mOhm.
  static constexpr double OPERATING_POINT_INDUCTOR_SIEMENS = 1000.0;

  IntegrationMethod method_ = IntegrationMethod::BACKWARD_EULER;
  CompanionSet companions_;
  StampCallback stampCallback_;
  StatefulStampCallback statefulStampCallback_;
  StatefulStampCallbackSparse statefulStampCallbackSparse_;
  std::vector<double> prevVoltages_;
  /// Voltage sources the dense workspaces have room for before a step grows them.
  static constexpr std::size_t SOURCE_ROOM = 16;

  MnaSolveWorkspace workspace_;

  // Cached LU optimization (disabled by default - enable for constant-topology circuits)
  MnaFactorizedWorkspace factorizedWs_;
  double cachedDt_ = 0.0;
  double cachedFactor_ = 0.0; ///< Companions' conductance factor the cached factors hold.
  bool useCachedLU_ = false;  // Disabled by default (enable for constant topology)

  // Dual-LU caching for alternating topology (clock HIGH/LOW)
  MnaFactorizedWorkspace dualFactorizedWs_[2]; // [0]=state0, [1]=state1
  std::unique_ptr<MnaSystem> dualCachedMna_[2];
  double dualCachedDt_[2] = {0.0, 0.0};     ///< Step length of each state's factors.
  double dualCachedFactor_[2] = {0.0, 0.0}; ///< Conductance factor of each state's factors.
  bool useDualLU_ = false;

  // Sparse LU solver (KLU for low-fill circuits)
  std::unique_ptr<MnaSystemSparse> sparseMna_;
  bool useSparse_ = false;
  bool sparseCacheValid_ = false;   ///< Sparse LU cache state (invalidated per half-clock).
  std::size_t sparseCachedDim_ = 0; ///< Augmented dimension of cached sparse factorization.
  double sparseCachedDt_ = 0.0;     ///< Step length the sparse factors were built with.
  double sparseCachedFactor_ = 0.0; ///< Companions' conductance factor of the sparse factors.
  bool alwaysReanalyze_ = false;    ///< Sparse steps iterate Newton, factorizing each iteration.

  // Newton-Raphson iteration for nonlinear transient (used with alwaysReanalyze_)
  std::size_t nrMaxIterations_ = 10;     ///< Max NR iterations per timestep.
  double nrVoltageTolerance_ = 1e-6;     ///< Convergence: absolute part, volts.
  double nrRelativeTolerance_ = 1e-3;    ///< Convergence: relative part.
  bool requireConvergence_ = false;      ///< A step that does not converge is refused.
  std::size_t newtonIterationCount_ = 0; ///< Newton iterations of nonlinear steps.
  std::size_t unconvergedStepCount_ = 0; ///< Nonlinear steps that did not converge.
  std::vector<double> nrPrevIterV_;      ///< Previous NR iteration voltages (workspace).
  std::vector<double> nrAcceptedV_;      ///< Voltages accepted before a step that may be refused.

  /// Post-solve device limiting callback. Called after each NR matrix solve
  /// to apply per-device voltage limiting (fetlim). The callback receives
  /// the new node voltages and the previous iteration voltages, and should
  /// modify the new voltages in-place to apply device-specific limits.
  /// This is how ngspice integrates DEVfetlim into the NR loop.
  using NrLimitCallback =
      std::function<void(std::vector<double>& newV, const std::vector<double>& prevV)>;
  NrLimitCallback nrLimitCallback_;

  /// Called before each NR iteration batch (once per timestep/sub-step).
  /// Receives the actual sub-step dt (may differ from original dt due to
  /// timestep control). Used by the stamp callback to update parasitic cap
  /// conductance and reset per-timestep state.
  std::function<void(double subDt)> nrPreBatchCallback_;

  /**
   * @brief Invoke the appropriate stamp callback.
   * @param mna MNA system to stamp into.
   * @param time Current simulation time.
   *
   * Prefers statefulStampCallback_ (with prevVoltages) if set,
   * falls back to stampCallback_ (without prevVoltages).
   */
  void invokeStampCallback(MnaSystem& mna, double time);

  /**
   * @brief Build and solve MNA system for current time step.
   * @param dt Time step.
   * @param state Output state.
   * @return Status code.
   */
  TransientStatus solveStep(double dt, TransientState& state);

  /**
   * @brief Capture LU factors from workspace after dgesv.
   * @param dt Time step (stored for cache validity check).
   * @param dim Augmented matrix dimension (n + m).
   *
   * Copies the LU factors and pivot indices from workspace_ (stride ld)
   * into factorizedWs_ (stride dim) after a dgesv call, which keeps the
   * factorization dgesv computed in place of a second one. Cost: O(n^2)
   * memcpy vs O(n^3) dgetrf.
   */
  void captureLU(double dt, std::size_t dim);

  /**
   * @brief Solve using cached LU factorization.
   * @param dt Time step (must match cachedDt_).
   * @param state Output state.
   * @return Status code.
   */
  TransientStatus solveCachedStep(double dt, TransientState& state);

  /**
   * @brief Solve sparse path using cached SparseLU factorization.
   *
   * Stamps into MnaSystemSparse, computes A*x from triplets (O(nnz)),
   * builds residual, and solves with cached SparseLU factors.
   * Avoids the expensive buildAugmentedMatrix + refactorize per cached step.
   *
   * @param dt Time step.
   * @param state Output state.
   * @return Status code.
   */
  TransientStatus solveCachedStepSparse(double dt, TransientState& state);

public:
  /// Mutable access to previous voltages (for clock forcing).
  /// @note RT-safe: accessor.
  std::vector<double>& prevVoltages() { return prevVoltages_; }
  /**
   * @brief Enable or disable cached LU optimization.
   * @param enable True to enable (default), false to use full solve each step.
   *
   * Cached LU provides ~6-8x speedup when circuit topology is constant.
   * Disable if topology changes dynamically during simulation.
   * @note RT-safe: sets boolean flag.
   */
  void setCachedLU(bool enable) noexcept { useCachedLU_ = enable; }

  /**
   * @brief Invalidate every kept factorization: dense, both states of the
   *        two-state cache, and sparse.
   *
   * Call this if circuit topology changes (e.g., switch opens/closes).
   * The next step of each kind will re-factorize the matrix.
   * @note RT-safe: resets scalar fields only.
   */
  void invalidateCache() noexcept {
    factorizedWs_.invalidate();
    cachedDt_ = 0.0;
    for (int state = 0; state < 2; ++state) {
      dualFactorizedWs_[state].invalidate();
      dualCachedDt_[state] = 0.0;
    }
    sparseCacheValid_ = false;
  }

  /**
   * @brief Enable dual-LU caching for alternating topology circuits.
   * @param enable True to enable.
   *
   * Use this for circuits that alternate between two states (e.g., clock HIGH/LOW).
   * Both states will be factorized on first use, then O(n^2) back-substitution.
   *
   * @note Mutually exclusive with setCachedLU(). Enabling this disables single cache.
   * @note RT-safe: sets boolean flags.
   */
  void setDualLU(bool enable) noexcept {
    useDualLU_ = enable;
    if (enable)
      useCachedLU_ = false;
  }

  /**
   * @brief Enable sparse LU solver via Eigen::SparseLU.
   * @param enable True to enable sparse solve path.
   *
   * For circuits with low fill ratio (< 5%), sparse LU provides 10-50x
   * speedup over dense LAPACK by only processing non-zero matrix entries.
   * The 150-net Apex4Grid has ~2% fill (450 non-zeros in 22,500 entries).
   * @note RT-safe: sets boolean flag (allocation deferred to first solve).
   */
  void setSparse(bool enable) noexcept { useSparse_ = enable; }

  /**
   * @brief Solve each sparse step by Newton iteration.
   * @param enable True to iterate.
   *
   * Each iteration stamps the devices at the latest voltages and factorizes.
   * The sparse system analyses the pattern again when the stamps form a new
   * one (e.g., a Level 1 MOSFET whose drain and source exchange) and keeps
   * its analysis otherwise. Without this a sparse step is one linear solve.
   * @note RT-safe: sets boolean flag.
   */
  void setAlwaysReanalyze(bool enable) noexcept { alwaysReanalyze_ = enable; }

  /**
   * @brief Set how many Newton iterations a step may take.
   * @param iterations The limit; at least one is taken.
   * @note RT-safe.
   */
  void setNewtonIterationLimit(std::size_t iterations) noexcept {
    nrMaxIterations_ = std::max<std::size_t>(1, iterations);
  }

  /**
   * @brief Set when a Newton iteration counts as converged.
   *
   * It has when every net moved from the iterate before by no more than
   * `relative` times the larger of its two voltages plus `absoluteVolts`.
   *
   * @param absoluteVolts Absolute part, in volts: finite and not below zero.
   * @param relative Relative part: finite and not below zero.
   * @return false, with both tolerances as they were, when either is
   *         negative or not finite: a comparison with not-a-number never
   *         holds, and an iteration judged by it would read as converged.
   * @note RT-safe.
   */
  [[nodiscard]] bool setNewtonTolerances(double absoluteVolts, double relative) noexcept {
    if (!std::isfinite(absoluteVolts) || !std::isfinite(relative) || absoluteVolts < 0.0 ||
        relative < 0.0) {
      return false;
    }
    nrVoltageTolerance_ = absoluteVolts;
    nrRelativeTolerance_ = relative;
    return true;
  }

  /**
   * @brief Choose what a Newton step that does not converge does.
   *
   * Off (the default): the last iterate is accepted, the step returns
   * SUCCESS and unconvergedStepCount() counts it. On: the step is not taken.
   * It returns ERROR_CONVERGENCE with time, companions, prevVoltages() and
   * the node voltages as they were before it, whatever a pre-batch callback
   * wrote to prevVoltages(); the branch currents are the last iterate's.
   *
   * @note RT-safe.
   */
  void setRequireConvergence(bool require) noexcept { requireConvergence_ = require; }

  /**
   * @brief Newton iterations taken by nonlinear steps since construction or
   *        reset().
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t newtonIterationCount() const noexcept { return newtonIterationCount_; }

  /**
   * @brief Nonlinear steps that reached the iteration limit without
   *        converging, since construction or reset(): those accepted and
   *        those refused.
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t unconvergedStepCount() const noexcept { return unconvergedStepCount_; }

  /**
   * @brief Set per-device NR voltage limiting callback.
   *
   * Called after each NR matrix solve. The callback applies device-specific
   * voltage limiting (e.g., fetlim for MOSFETs) by modifying the new node
   * voltages in-place. This matches ngspice's per-device limiting approach.
   * @note NOT RT-safe: moves std::function (may allocate).
   */
  void setNrLimitCallback(NrLimitCallback cb) { nrLimitCallback_ = std::move(cb); }

  /// Set pre-batch callback (called once before each NR iteration batch).
  /// It runs before the reactive elements are stamped for the step: what it
  /// changes in them is in that step's equations.
  /// @note NOT RT-safe: moves std::function (may allocate).
  void setNrPreBatchCallback(std::function<void(double)> cb) {
    nrPreBatchCallback_ = std::move(cb);
  }

  /**
   * @brief Step with dual-LU cache, selecting state based on index.
   * @param dt Time step.
   * @param stateIdx Which cached state to use (0 or 1).
   * @param state Output state.
   * @return Status code.
   *
   * On first call for each stateIdx, builds and factorizes.
   * Subsequent calls use O(n^2) back-substitution, for as long as the
   * state's step length, the method's conductance factor and the number of
   * voltage sources are those its factors were built with; otherwise the
   * state is factorized again.
   * @note NOT RT-safe: a call that factorizes allocates, and a call whose
   *       factors cannot serve falls back to the dense step. A call served
   *       by kept factors reuses the state's system and workspace; what it
   *       allocates is not counted by a test.
   */
  TransientStatus stepDual(double dt, int stateIdx, TransientState& state);

private:
  /**
   * @brief Build and factorize for dual-LU cache.
   * @param dt Time step.
   * @param stateIdx Which state to build (0 or 1).
   * @return true if successful.
   */
  bool buildAndFactorizeDual(double dt, int stateIdx);

  /**
   * @brief Solve using dual-LU cache.
   * @param dt Time step.
   * @param stateIdx Which cache to use.
   * @param state Output state.
   * @return Status code.
   */
  TransientStatus solveDualCachedStep(double dt, int stateIdx, TransientState& state);
};

} // namespace sim::electronics::algorithms::transient

#include "src/sim/electronics/algorithms/transient/src/TransientSolver.tpp"

#endif // APEX_TRANSIENTSOLVER_HPP
