#ifndef APEX_NETRECORDER_HPP
#define APEX_NETRECORDER_HPP
/**
 * @file NetRecorder.hpp
 * @brief Records named nets and step outcomes of a transient simulation.
 *
 * A TransientObserver that keeps, for the nets it was told to watch, their
 * voltage after each step (or after every n-th), together with how the step
 * ended and how many Newton iterations it took, and counts the outcomes of
 * all steps whether sampled or not. A mark() names the next sample, so a
 * caller that knows what the circuit is doing (a clock phase, an input
 * edge) can find that moment in the record.
 *
 * Usage:
 * @code
 * NetRecorder recorder;
 * recorder.watch("in", inNet);
 * recorder.watch("out", outNet);
 * solver.setObserver(&recorder);
 * recorder.mark("edge");
 * for (int k = 0; k < 100; ++k) {
 *   solver.step(dt, state);
 * }
 * recorder.writeCsv(std::cout);
 * @endcode
 *
 * @note NOT RT-safe: a sample allocates. reserve() moves the allocation of
 *       the sample list ahead of the run; each sample's values still allocate.
 */

#include "src/sim/electronics/algorithms/mna/inc/Types.hpp"
#include "src/sim/electronics/algorithms/transient/inc/TransientObserver.hpp"

#include <cstddef>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace sim::electronics::algorithms::transient {

/* ----------------------------- NetRecorder ----------------------------- */

class NetRecorder final : public TransientObserver {
public:
  /// One recorded step.
  struct Sample {
    double time = 0.0; ///< Solver time after the step.
    StepOutcome outcome = StepOutcome::CONVERGED;
    std::size_t newtonIterations = 0; ///< Newton iterations of the step.
    std::string mark;                 ///< Name given by mark() before the step, or empty.
    std::vector<double> values;       ///< Voltage of each watched net, in watch order.
  };

  /* ----------------------------- Setup ----------------------------- */

  /**
   * @brief Watch a net.
   * @param label Name the net is reported under.
   * @param net Its ID. A net outside the circuit reads 0 V.
   * @return Column of the net in each sample's values.
   */
  std::size_t watch(std::string label, mna::NetID net) {
    labels_.push_back(std::move(label));
    nets_.push_back(net);
    return nets_.size() - 1;
  }

  /// Sample every @p n-th step; a marked step is sampled regardless. n = 0 samples marked steps
  /// only.
  void sampleEvery(std::size_t n) noexcept { every_ = n; }

  /// Make room for @p samples samples.
  void reserve(std::size_t samples) { samples_.reserve(samples); }

  /// Name the next step's sample.
  void mark(std::string name) { pendingMark_ = std::move(name); }

  /// Forget every sample and count; the watched nets stay.
  void clear() noexcept {
    samples_.clear();
    pendingMark_.clear();
    steps_ = 0;
    converged_ = 0;
    unconverged_ = 0;
    failed_ = 0;
    rejectedAttempts_ = 0;
    newtonIterations_ = 0;
  }

  /* ----------------------------- TransientObserver ----------------------------- */

  void onStep(double time, double /*dt*/, StepOutcome outcome, std::size_t newtonIterations,
              const std::vector<double>& nodeVoltages) override {
    ++steps_;
    newtonIterations_ += newtonIterations;
    switch (outcome) {
    case StepOutcome::CONVERGED:
      ++converged_;
      break;
    case StepOutcome::UNCONVERGED:
      ++unconverged_;
      break;
    case StepOutcome::FAILED:
      ++failed_;
      break;
    }

    const bool MARKED = !pendingMark_.empty();
    if (!MARKED && (every_ == 0 || steps_ % every_ != 0)) {
      return;
    }
    Sample sample;
    sample.time = time;
    sample.outcome = outcome;
    sample.newtonIterations = newtonIterations;
    sample.mark = std::move(pendingMark_);
    pendingMark_.clear();
    sample.values.reserve(nets_.size());
    for (const mna::NetID NET : nets_) {
      sample.values.push_back(NET < nodeVoltages.size() ? nodeVoltages[NET] : 0.0);
    }
    samples_.push_back(std::move(sample));
  }

  void onAttemptRejected(double /*time*/, double /*attemptLength*/) override {
    ++rejectedAttempts_;
  }

  /* ----------------------------- Results ----------------------------- */

  [[nodiscard]] const std::vector<Sample>& samples() const noexcept { return samples_; }
  [[nodiscard]] const std::vector<std::string>& labels() const noexcept { return labels_; }

  [[nodiscard]] std::size_t stepCount() const noexcept { return steps_; }
  [[nodiscard]] std::size_t convergedCount() const noexcept { return converged_; }
  [[nodiscard]] std::size_t unconvergedCount() const noexcept { return unconverged_; }
  [[nodiscard]] std::size_t failedCount() const noexcept { return failed_; }
  [[nodiscard]] std::size_t rejectedAttemptCount() const noexcept { return rejectedAttempts_; }
  [[nodiscard]] std::size_t newtonIterationCount() const noexcept { return newtonIterations_; }

  /**
   * @brief Write the samples as comma-separated values with a header row.
   *
   * Columns: time, outcome, newton_iterations, mark, then one per watched
   * net under its label. Labels and marks are written as given: one that
   * holds a comma, a quote or a line break is the caller's to avoid.
   */
  void writeCsv(std::ostream& out) const {
    out << "time,outcome,newton_iterations,mark";
    for (const std::string& label : labels_) {
      out << ',' << label;
    }
    out << '\n';
    const auto PRECISION = out.precision(17);
    for (const Sample& sample : samples_) {
      out << sample.time << ',' << toString(sample.outcome) << ',' << sample.newtonIterations << ','
          << sample.mark;
      for (const double VALUE : sample.values) {
        out << ',' << VALUE;
      }
      out << '\n';
    }
    out.precision(PRECISION);
  }

private:
  std::vector<std::string> labels_;
  std::vector<mna::NetID> nets_;
  std::vector<Sample> samples_;
  std::string pendingMark_;
  std::size_t every_ = 1;
  std::size_t steps_ = 0;
  std::size_t converged_ = 0;
  std::size_t unconverged_ = 0;
  std::size_t failed_ = 0;
  std::size_t rejectedAttempts_ = 0;
  std::size_t newtonIterations_ = 0;
};

} // namespace sim::electronics::algorithms::transient

#endif // APEX_NETRECORDER_HPP
