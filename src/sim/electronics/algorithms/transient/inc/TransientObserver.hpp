#ifndef APEX_TRANSIENTOBSERVER_HPP
#define APEX_TRANSIENTOBSERVER_HPP
/**
 * @file TransientObserver.hpp
 * @brief What a TransientSolver reports to whoever is watching it.
 *
 * A solver with an observer attached calls it at the end of every step and
 * whenever step cutting discards an attempt. With none attached a step tests
 * one pointer for it and makes no call.
 *
 * Usage:
 * @code
 * NetRecorder recorder;                       // see NetRecorder.hpp
 * const auto OUT = recorder.watch("out", outNet);
 * solver.setObserver(&recorder);
 * solver.step(dt, state);
 * @endcode
 */

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sim::electronics::algorithms::transient {

/* ----------------------------- StepOutcome ----------------------------- */

/// How a call of TransientSolver::step() ended.
enum class StepOutcome : std::uint8_t {
  CONVERGED,   ///< Solved: a linear step, or a nonlinear one whose Newton loop converged.
  UNCONVERGED, ///< Accepted with the Newton loop out of iterations.
  FAILED,      ///< The step returned an error; the state is at the last attempt accepted.
};

/** @brief Name of an outcome, for reports. */
[[nodiscard]] inline const char* toString(StepOutcome outcome) noexcept {
  switch (outcome) {
  case StepOutcome::CONVERGED:
    return "converged";
  case StepOutcome::UNCONVERGED:
    return "unconverged";
  case StepOutcome::FAILED:
    return "failed";
  }
  return "unknown";
}

/* ----------------------------- TransientObserver ----------------------------- */

/**
 * @brief Receiver of a solver's step reports.
 *
 * Every member has an empty default, so an observer overrides what it
 * wants. Calls come from the thread that steps the solver.
 */
class TransientObserver {
public:
  virtual ~TransientObserver() = default;

  /**
   * @brief A call of step() finished.
   * @param time Solver time after the step: after the last attempt accepted, if it failed.
   * @param dt Length the caller asked for.
   * @param outcome How it ended.
   * @param newtonIterations Newton iterations the step took, every attempt
   *        included; zero for a linear step.
   * @param nodeVoltages Voltage of every net after the step.
   */
  virtual void onStep(double time, double dt, StepOutcome outcome, std::size_t newtonIterations,
                      const std::vector<double>& nodeVoltages) {
    (void)time;
    (void)dt;
    (void)outcome;
    (void)newtonIterations;
    (void)nodeVoltages;
  }

  /**
   * @brief Step cutting discarded an attempt and will retry a shorter one.
   * @param time Solver time the attempt started from.
   * @param attemptLength Length of the attempt, which did not converge or moved a net
   *        further than the bound of setMaxVoltageStep().
   */
  virtual void onAttemptRejected(double time, double attemptLength) {
    (void)time;
    (void)attemptLength;
  }
};

} // namespace sim::electronics::algorithms::transient

#endif // APEX_TRANSIENTOBSERVER_HPP
