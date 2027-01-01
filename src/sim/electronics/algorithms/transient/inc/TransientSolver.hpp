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
#include "src/sim/electronics/algorithms/transient/inc/TransientObserver.hpp"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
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
 * - Sparse LU solver (KLU) for low-fill matrices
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
   * once for each attempt at it, before the attempt's first iteration, and
   * is accepted from what it stamped. What a stamp callback writes to the
   * set while the step is being solved does not enter that step: a changed
   * value or net is in the equations from the next step, a changed history
   * is replaced by the step's own, and an element that is added starts
   * with the next step, as it was added. The pre-batch callback runs
   * before the stamp: what it changes is in the attempt it precedes. An
   * accept callback that changes or adds an element and calls
   * restartIterations() has the elements counted and stamped again: its
   * change is in the solve that follows.
   *
   * An attempt that is discarded, to be retried shorter or because the
   * step is refused, leaves every element's history as the attempt found
   * it, before its pre-batch callback ran: what any callback wrote to a
   * history during it is gone with it, and the pre-batch callback runs
   * again before a retry. A value or a net written during it stays.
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
   * @param dt Time step size in seconds: above zero, finite, and such
   *        that time() + dt is later than time() and is a finite time.
   * @param state Current state (updated in place). A sparse step solved by
   *        Newton iteration holds one node voltage per net: a shorter
   *        vector, or a shorter prevVoltages(), is filled with 0 V, and a
   *        longer one of either is refused.
   * @return Status code. ERROR_INVALID_CONFIG for a dt outside those
   *         values or a state or prevVoltages() longer than the circuit
   *         has nets, with nothing stamped or solved and both as they
   *         were; the step is counted and reported to the observer as failed.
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

  /**
   * @brief Find the operating point of a nonlinear circuit by gmin stepping.
   *
   * Capacitors open, inductors shorted. Newton iteration from the present
   * voltages, with a conductance to ground added on every net: first large
   * enough to make any state easy to solve, then a tenth of that, and so on
   * down to @p gminFloor, then none. Each stage starts from the solution of
   * the one before, so no stage is far from its answer. This is the gmin
   * stepping of SPICE3, taken from the start and not only after a plain
   * iteration fails, for a state too far from the solution to start a
   * transient from.
   *
   * A stage that does not converge in OPERATING_POINT_ITERATIONS is retried
   * from the last solution with a smaller reduction (the square root of the
   * one that failed), until the reduction is too small to matter.
   *
   * Where that fails, the sources are stepped instead: with every source
   * at nothing every net is at 0 V, and from there the sources are raised
   * in stages to their values, each stage from the solution of the one
   * before, with @p gminFloor in. This is the source stepping SPICE3 falls
   * back to. It is what a circuit of several high-gain amplifiers needs,
   * whose state changes abruptly at one value of the added conductance and
   * smoothly with its supplies. It rests on the stamp callback scaling its
   * sources by sourceScale(); a stamp that does not gains nothing from it.
   *
   * The last stage starts from the solution with @p gminFloor still in,
   * which is the operating point to within that conductance's current, so
   * its Newton step lands far inside the convergence tolerance.
   *
   * The present voltages are prevVoltages(): a net it holds no voltage
   * for, and every net when it is empty, starts from 0 V.
   *
   * On success the solution is in @p state, becomes the solver's previous
   * voltages, and initializes the capacitors and inductors.
   *
   * @param state Receives the operating point.
   * @param gminFloor Smallest conductance stepped through before it is
   *        removed; the first stage uses 1e10 times this. Above zero, and
   *        small enough that 1e10 times it is finite.
   * @return SUCCESS; ERROR_CONVERGENCE if the stages cannot be made to
   *         converge; ERROR_DC_FAILED if a stage's matrix cannot be
   *         factorized or its voltages or source currents are not finite;
   *         ERROR_INVALID_CONFIG without the sparse stamp callback,
   *         with a floor outside those values, or with more voltages in
   *         prevVoltages() than the circuit has nets. On an error the
   *         solver's state and prevVoltages() are as they were.
   * @pre The sparse stamp callback is set (setStatefulStampCallbackSparse).
   * @note NOT RT-safe.
   */
  TransientStatus computeOperatingPoint(TransientState& state, double gminFloor = 1e-12);

  /**
   * @brief For a stamp callback: the fraction of its value every source is to be given.
   *
   * 1 except inside computeOperatingPoint() while it raises the sources in
   * stages. A stamp multiplies each source's value by it.
   * @note RT-safe.
   */
  [[nodiscard]] double sourceScale() const noexcept { return sourceScale_; }

  /**
   * @brief For a stamp callback: say that the solve it is stamping for cannot be the converged
   * one.
   *
   * A device that limits a junction voltage is linearized at the limited
   * value, not at the iterate it was handed. The solution of that system
   * may happen to lie within tolerance of the iterate without being a
   * solution of the circuit. A stamp that limited calls this, and the
   * iteration goes on. It holds for the one solve.
   * @note RT-safe.
   */
  void deferConvergence() noexcept { convergenceDeferred_ = true; }

  /**
   * @brief Set what is asked of a solution before it is accepted.
   *
   * When every net has settled, in a stage of the operating point or in an
   * attempt at a step, the callback is given the solved voltages and says
   * whether the parts the stamp linearized agree with them. If it does not,
   * the iteration goes on from that solution. A net settling says that
   * Newton's last move was small beside the net's voltage, not that the
   * linearized equations solved there are the parts' own.
   * @note NOT RT-safe: stores a std::function.
   */
  void setAcceptCallback(std::function<bool(const std::vector<double>& solved)> cb) {
    acceptCallback_ = std::move(cb);
  }

  /**
   * @brief From the accept callback of a step: count the solution it is sending back as a
   * solve in itself, so that the solve that follows has an attempt's full number of
   * iterations.
   *
   * For a callback that changes what is solved (a capacitance, say) and
   * asks for the attempt to be solved again. It is for the callback to ask
   * a bounded number of times in an attempt.
   *
   * The reactive elements are counted and stamped once for an attempt and
   * again after this call: an element the callback changed or added is in
   * the solve that follows. A change made to one during an attempt without
   * it is not part of the equations until the next attempt. The call
   * takes effect when the callback sends the solution back (returns
   * false); a solution it accepts is the attempt's, and the call is
   * dropped.
   * @note RT-safe.
   */
  void restartIterations() noexcept { restartIterations_ = true; }

  /**
   * @brief Set the largest move of any net in one Newton iteration of a step (V).
   *
   * An update that would move a net further is scaled down as a whole, and
   * an iteration whose update was scaled down is not the converged one,
   * however short the scaled move: settling is judged by the solve as it
   * came out. An attempt has a fixed number of iterations, so a net cannot
   * travel more than that number times this voltage in one attempt, a
   * source's own net included: a circuit with large voltages needs a
   * damping voltage in proportion. A move that no double holds (two finite
   * voltages further apart than the largest one) cannot be scaled: that
   * iterate is not a solve, and ends the attempt like one that is not
   * finite.
   * @param volts The largest move, above zero.
   * @note RT-safe.
   */
  void setNewtonDampingVolts(double volts) noexcept { newtonDampingVolts_ = volts; }
  [[nodiscard]] double newtonDampingVolts() const noexcept { return newtonDampingVolts_; }

  /**
   * @brief Limit how far a net may move in one Newton iteration of the operating point.
   *
   * Nothing in a MOSFET's equations keeps an iterate near the last one, as a
   * junction's limiting does, and a net behind transistors that are off is
   * set by almost nothing. Unlimited, such a net's iterate can leave the
   * range of a double within a few iterations. With a limit a net moves at
   * most that far in an iteration and the iteration goes on from there. A
   * stage has converged when the solve itself, before the limit, moved
   * every net by no more than the tolerance and the limit held none back:
   * a net the limit holds back has not settled, however small the limit
   * and however near the solve. A limit under the tolerance therefore
   * costs iterations: the last move of every net has to fit within it.
   *
   * @param volts The limit (V); several times the circuit's supply leaves
   *        every iteration that was converging as it was. 0 for none.
   * @note RT-safe.
   */
  void setOperatingPointMoveLimit(double volts) noexcept { operatingPointMoveLimit_ = volts; }

  /* ----------------------------- Accessors ----------------------------- */

  /**
   * @brief Get current simulation time.
   * @return Time in seconds.
   * @note RT-safe: accessor.
   */
  [[nodiscard]] double time() const noexcept { return time_; }

  /**
   * @brief Steps taken since construction or reset().
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t stepCount() const noexcept { return stepCount_; }

  /**
   * @brief Steps that returned a status other than SUCCESS since construction or reset().
   *
   * A failed step leaves the state at the last attempt that was accepted,
   * which is where it began unless step cutting took part of it, so a
   * caller that does not read each step's status can still tell that the
   * result is not a solve.
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t failedStepCount() const noexcept { return failedStepCount_; }

  /**
   * @brief Newton iterations taken by nonlinear steps since construction or reset().
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t newtonIterationCount() const noexcept { return newtonIterationCount_; }

  /**
   * @brief Nonlinear steps that used every allowed Newton iteration without
   *        meeting the convergence test, since construction or reset().
   *
   * Counts only without step cutting, where such a step is accepted and
   * returns SUCCESS, or is refused when convergence is required
   * (setRequireConvergence()). Accepted, this count is how a caller learns
   * that its result is not a converged solution. With step cutting such an
   * attempt is cut and rejectedAttemptCount() counts it. A step whose
   * iterate cannot be solved or is not finite is not one of these: it
   * returns ERROR_STEP_FAILED under either setting and is not counted here.
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t unconvergedStepCount() const noexcept { return unconvergedStepCount_; }

  /**
   * @brief Retry a nonlinear step in shorter pieces when its Newton loop does not converge.
   *
   * Off: a step is one attempt. One that uses every Newton iteration with
   * every iterate finite is accepted as it stands and counted by
   * unconvergedStepCount(), or refused with ERROR_CONVERGENCE where
   * convergence is required (setRequireConvergence()). One with an iterate
   * that cannot be solved or is not finite, as the solve gave it or as
   * damping or the limiting callback left it, is refused with
   * ERROR_STEP_FAILED under either setting. On: such an attempt is discarded
   * and the interval is covered by shorter attempts, each an eighth of the
   * one that failed and no shorter than the floor, doubling again after an
   * attempt that converges in fewer than five iterations. The floor is the
   * step's first attempt / 262144 (the first attempt is dt, or the cap of
   * setFirstAttempt()), and no less than twice the spacing of time at the
   * step's end, so that every attempt moves time(). The attempts' lengths
   * add up to dt and the step ends at time() + dt exactly: what would be
   * left after an attempt, when under a million-millionth of dt, is taken
   * with that attempt, and what is left of a step when shorter than the
   * floor is attempted once at its own length. A retry is shorter than the
   * attempt it replaces and is not lengthened: what it would leave is
   * attempted after it. A shorter attempt is left while the cut length is
   * under the attempt's own and leaves, of the step, at least twice the
   * spacing of time; so each discarded attempt is followed by a shorter one
   * or ends the step. An attempt that does not converge with no shorter one
   * left ends the step with ERROR_CONVERGENCE: the state and time() are
   * those of the last attempt that converged, and unsettledNet() says where
   * the Newton loop was furthest from settling. One that cannot be solved at
   * all there ends it with ERROR_STEP_FAILED, from the same state.
   * This is the iteration-count timestep control of SPICE2, with its
   * figures: an eighth after ten iterations that do not settle (the limit
   * unless set), twice after fewer than five; how short an attempt may get
   * is this solver's own figure. Attempt lengths follow the iteration's
   * convergence, not an estimate of the integration's error: the accuracy
   * of a step is the caller's choice of dt. The stamp and pre-step
   * callbacks see each attempt's own length.
   */
  void setStepCutting(bool enable) noexcept { stepCutting_ = enable; }

  /**
   * @brief The net whose voltage differed most between the last two Newton
   *        iterates of the last step or operating point that ended with
   *        ERROR_CONVERGENCE.
   *
   * The net and unsettledVolts() are of that one failure, written
   * together when it is returned. Nothing else changes them but reset():
   * not a step or an operating point that succeeds, and not one that ends
   * with another error.
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t unsettledNet() const noexcept { return unsettledNet_; }

  /** @brief By how much that net's last two Newton iterates differed. @note RT-safe. */
  [[nodiscard]] double unsettledVolts() const noexcept { return unsettledVolts_; }

  /**
   * @brief The sparse matrix of the sparse path, for its settings and statistics.
   *
   * Created here if no sparse step has run yet.
   * @note NOT RT-safe: may allocate.
   */
  [[nodiscard]] sim::electronics::algorithms::mna::MnaSystemSparse& sparseMatrix() {
    if (!sparseMna_) {
      sparseMna_ = std::make_unique<sim::electronics::algorithms::mna::MnaSystemSparse>(netCount_);
    }
    return *sparseMna_;
  }

  /**
   * @brief Bound how far any net may move in one accepted attempt of a nonlinear step.
   *
   * With step cutting on and a bound above zero, a converged attempt in
   * which some net moved by more than the bound is discarded and retried
   * shorter, in proportion to the overshoot (between a half and a
   * sixteenth of its length) and no shorter than the floor of step
   * cutting, where an attempt is accepted over the bound; and the next
   * attempt doubles only after one that moved every net by less than half
   * the bound. Steps then shorten while the circuit is switching
   * and lengthen when it is at rest, so two events a gate delay apart are
   * not taken in one step. Zero (the default) leaves attempt lengths to
   * the iteration count alone.
   *
   * Nets marked in @p ignore are not looked at: a net a source steps moves
   * by the source's step whatever the attempt length.
   *
   * @param volts Largest move of a net in one attempt; 0 disables the bound.
   * @param ignore Per net, true to leave it out; empty to look at every net.
   */
  void setMaxVoltageStep(double volts, std::vector<bool> ignore = {}) {
    maxVoltageStep_ = volts;
    voltageStepIgnore_ = std::move(ignore);
  }

  /**
   * @brief Make the first attempt of the next nonlinear step() no longer than this.
   *
   * For the step that follows a source's edge: the caller knows the
   * circuit is about to switch, and an attempt at the full step length
   * would be iterated to the limit and cut. One step() only; attempts
   * after the first double as usual. A step without step cutting is one
   * attempt of its whole length and leaves the cap for the first step
   * taken with it. A cap as long as the step or longer changes nothing.
   * Under a shorter cap the first attempt is no longer than the cap and
   * ends at least twice the spacing of time at the step's end before
   * that end, so that the rest of the step is an attempt of its own: a
   * cap nearer the end than that gives a first attempt that much short
   * of the end. A cap shorter than twice that spacing cannot be told
   * from no move of time(), and a step shorter than four times it cannot
   * be divided: under a shorter cap that step() returns
   * ERROR_INVALID_CONFIG with nothing solved, and the cap is spent.
   *
   * @param seconds The cap; zero or less for none.
   */
  void setFirstAttempt(double seconds) noexcept { firstAttempt_ = seconds; }

  /**
   * @brief Attempts discarded because a net moved further than the bound, since construction
   *        or reset().
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t voltageStepRejectionCount() const noexcept {
    return voltageStepRejectionCount_;
  }

  /**
   * @brief Attach an observer, or detach with nullptr.
   *
   * The observer is told how every step() ends and of every attempt step
   * cutting discards. The solver does not own it; it has to outlive the
   * steps it watches.
   */
  void setObserver(TransientObserver* observer) noexcept { observer_ = observer; }

  /**
   * @brief Attempts discarded by step cutting since construction or reset().
   * @note RT-safe.
   */
  [[nodiscard]] std::size_t rejectedAttemptCount() const noexcept { return rejectedAttemptCount_; }

  /**
   * @brief Get net count.
   * @return Number of nets.
   * @note RT-safe: accessor.
   */
  [[nodiscard]] std::size_t netCount() const noexcept { return netCount_; }

  /**
   * @brief Reset solver state.
   *
   * Clears time, the counts of steps, iterations and attempts, the net a
   * failure named and a first-attempt cap not taken; resets companions and
   * drops kept factors. The settings stay.
   * @note RT-safe: no allocation; its work grows with the number of nets
   *       and of reactive elements.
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
  std::size_t stepCount_ = 0;            ///< Steps taken.
  std::size_t failedStepCount_ = 0;      ///< Steps that did not return SUCCESS.
  std::size_t newtonIterationCount_ = 0; ///< Newton iterations of nonlinear steps.
  std::size_t unconvergedStepCount_ = 0; ///< Nonlinear steps accepted without convergence.
  double sourceScale_ = 1.0;             ///< What a stamp is to scale its sources by.
  double operatingPointMoveLimit_ = 0.0; ///< Largest move of a net per iteration (V); 0: none.
  std::size_t unsettledNet_ = 0;         ///< Furthest net of the last step that did not converge.
  double unsettledVolts_ = 0.0;          ///< Its last change between Newton iterates.
  std::size_t stageUnsettledNet_ = 0;    ///< The same of the operating-point stage run last.
  double stageUnsettledVolts_ = 0.0;     ///< Its move between that stage's last two iterates.
  std::size_t rejectedAttemptCount_ = 0; ///< Attempts discarded by step cutting.
  bool stepCutting_ = false;             ///< Retry unconverged nonlinear steps in shorter pieces.
  double firstAttempt_ = 0.0;            ///< Cap on the next step()'s first attempt; 0 = none.
  double maxVoltageStep_ = 0.0;          ///< Largest move of a net per attempt; 0 = unbounded.
  std::vector<bool> voltageStepIgnore_;  ///< Nets the bound does not look at.
  std::size_t voltageStepRejectionCount_ = 0; ///< Attempts discarded by the bound.
  TransientObserver* observer_ = nullptr;     ///< Told of every step; not owned.
  static constexpr std::size_t EASY_ITERATIONS =
      5; ///< Fewer iterations than this: next attempt doubles.
  static constexpr std::size_t OPERATING_POINT_ITERATIONS = 100; ///< Newton limit per gmin stage.
  /// The added conductance of the operating point's first stage, in floors.
  static constexpr double FIRST_GMIN_FACTOR = 1.0e10;
  /// What an inductor is at an operating point: a conductance large beside the circuit's,
  /// through which its resting current is found. 1 mOhm.
  static constexpr double OPERATING_POINT_INDUCTOR_SIEMENS = 1000.0;
  bool convergenceDeferred_ = false; ///< Set by a stamp that linearized away from the iterate.
  static constexpr double STEP_CUT_FACTOR = 8.0; ///< Shortening of a failed attempt.
  static constexpr double MIN_STEP_FRACTION =
      1.0 / 262144.0; ///< Shortest attempt, as a fraction of the step's first.
  /// What would be left of a step after an attempt is taken with it when under this fraction
  /// of the step.
  static constexpr double SLIVER_FRACTION = 1.0e-12;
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
  std::array<MnaFactorizedWorkspace, 2> dualFactorizedWs_; // [0]=state0, [1]=state1
  std::array<std::unique_ptr<MnaSystem>, 2> dualCachedMna_;
  std::array<double, 2> dualCachedDt_ = {0.0, 0.0}; ///< Step length of each state's factors.
  /// Conductance factor of each state's factors.
  std::array<double, 2> dualCachedFactor_ = {0.0, 0.0};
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
  std::size_t nrMaxIterations_ = 10;  ///< Max NR iterations per timestep.
  double nrVoltageTolerance_ = 1e-6;  ///< Convergence: absolute part, volts.
  double nrRelativeTolerance_ = 1e-3; ///< Convergence: relative part.
  bool requireConvergence_ = false;   ///< A step that does not converge is refused.
  double newtonDampingVolts_ = 5.0;   ///< Largest move of a net in one iteration of a step.
  std::vector<double> nrPrevIterV_;   ///< Previous NR iteration voltages (workspace).
  std::vector<double> nrAcceptedV_; ///< Voltages accepted before an attempt, kept where a pre-batch
                                    ///< callback may write.

  /// Post-solve device limiting callback. Called after each NR matrix solve
  /// to apply per-device voltage limiting (fetlim). The callback receives
  /// the new node voltages and the previous iteration voltages, and should
  /// modify the new voltages in-place to apply device-specific limits.
  /// This is how ngspice integrates DEVfetlim into the NR loop.
  using NrLimitCallback =
      std::function<void(std::vector<double>& newV, const std::vector<double>& prevV)>;
  NrLimitCallback nrLimitCallback_;
  std::function<bool(const std::vector<double>&)> acceptCallback_;
  /// The state's node voltages and source currents as an attempt found them, which a discarded
  /// attempt gives back: the last accepted attempt's, or the caller's before any.
  std::vector<double> foundNodeVoltages_;
  std::vector<double> foundBranchCurrents_;
  bool restartIterations_ = false; ///< Asked for by the accept callback in hand.

  /// Called before each NR iteration batch (once per timestep/sub-step).
  /// Receives the actual sub-step dt (may differ from original dt due to
  /// timestep control). Used by the stamp callback to update parasitic cap
  /// conductance and reset per-timestep state.
  std::function<void(double subDt)> nrPreBatchCallback_;

  /// Called after each accepted attempt of the NR path, with its length.
  std::function<void(double seconds)> attemptAcceptedCallback_;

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

  /// Newton iteration with @p gmin to ground on every net, from and into @p iterate.
  TransientStatus solveOperatingPointStage(double gmin, std::vector<double>& iterate,
                                           std::vector<double>& branch);

  /// Whether @p count values from @p values are all finite.
  [[nodiscard]] static bool allFinite(const double* values, std::size_t count) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      if (!std::isfinite(values[i])) {
        return false;
      }
    }
    return true;
  }

  /// The operating point with @p gminFloor still in, by stepping the added conductance down.
  TransientStatus operatingPointByGmin(double gminFloor, std::vector<double>& solution,
                                       std::vector<double>& branch);

  /// The same from every net at 0 V, by stepping the sources up.
  TransientStatus operatingPointBySources(double gminFloor, std::vector<double>& solution,
                                          std::vector<double>& branch);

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
  /// The voltages the next step starts from: those of the last solved step, or the starting
  /// voltages a caller writes here before the first. One for each net: a Newton step and the
  /// operating point take a net without one as 0 V and refuse more than the circuit has nets.
  /// @note RT-safe: accessor.
  std::vector<double>& prevVoltages() { return prevVoltages_; }
  /**
   * @brief Enable or disable cached LU optimization.
   * @param enable True to enable (default), false to use full solve each step.
   *
   * Cached LU applies while the circuit's topology is constant. Disable
   * it if topology changes dynamically during simulation.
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
   * @brief Enable the sparse KLU solve path.
   * @param enable True to enable sparse solve path.
   *
   * The sparse path factorizes and solves on the stored matrix entries
   * only, which suits circuits whose matrices are mostly empty.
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
   * @brief Set how many Newton iterations an attempt at a step may take.
   *
   * Ten unless set. The limit is each attempt's: a step that step cutting
   * covers in several attempts has it for each, and a restart asked for
   * with restartIterations() starts the count again.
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
   * For a solver that does not cut its steps (setStepCutting()), which
   * leaves a step that used every iteration with no shorter attempt to
   * make. Off (the default): the last iterate is accepted, the step returns
   * SUCCESS and unconvergedStepCount() counts it. On: the step is not taken.
   * It returns ERROR_CONVERGENCE with time, the reactive elements' history
   * and prevVoltages() as they were before it, whatever a callback wrote
   * to them during it, the state's node voltages those of prevVoltages(),
   * its branch currents as the caller passed them, and unsettledNet()
   * names the net furthest from settling. With step cutting on this
   * setting changes nothing: a step that cannot be made to converge is
   * refused either way.
   *
   * @note RT-safe.
   */
  void setRequireConvergence(bool require) noexcept { requireConvergence_ = require; }

  /**
   * @brief Set per-device NR voltage limiting callback.
   *
   * Called after each NR matrix solve. The callback applies device-specific
   * voltage limiting (e.g., fetlim for MOSFETs) by modifying the new node
   * voltages in-place. This matches ngspice's per-device limiting approach.
   * Where the callback leaves the nets is judged like the solve: an iterate
   * it moved further than the tolerance from the last has not settled, and
   * one with a net it left at no finite voltage is not a solve. That
   * attempt is cut or ends the step with ERROR_STEP_FAILED, and neither the
   * accept callback nor the attempt-accepted callback is called for it.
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

  /// Set the callback for an attempt at a step that was accepted: called once
  /// for each, with its length, after the solver has taken its solution as
  /// prevVoltages() and updated the reactive elements. An attempt that is
  /// discarded and retried shorter does not call it. A caller that keeps a
  /// history of its own beside the solver's advances it here.
  /// @note NOT RT-safe: moves std::function (may allocate).
  void setAttemptAcceptedCallback(std::function<void(double)> cb) {
    attemptAcceptedCallback_ = std::move(cb);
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
