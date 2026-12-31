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
 * const auto IN = recorder.watch("in", inNet);    // Column 0 of each sample.
 * const auto OUT = recorder.watch("out", outNet); // Column 1.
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

#include <array>
#include <charconv>
#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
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
   *
   * Every sample has one value for each watched net, so the nets are
   * chosen before the first sample: while the recorder holds samples a
   * further net is refused. After clear() the list is open again.
   * @param label Name the net is reported under.
   * @param net Its ID. A net outside the circuit reads 0 V.
   * @return Column of the net in each sample's values; nothing, with the
   *         watched nets as they were, while samples are held.
   */
  [[nodiscard]] std::optional<std::size_t> watch(std::string label, mna::NetID net) {
    if (!samples_.empty()) {
      return std::nullopt;
    }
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
   *
   * Numbers are written the same whatever the stream is set to: a point
   * for the decimal mark, no digit grouping, 17 significant digits for a
   * time or a voltage, which reads back as the value recorded. The
   * stream's locale, flags, precision and width are neither used nor
   * changed.
   */
  void writeCsv(std::ostream& out) const {
    static constexpr std::string_view HEADER = "time,outcome,newton_iterations,mark";
    out.write(HEADER.data(), static_cast<std::streamsize>(HEADER.size()));
    for (const std::string& label : labels_) {
      out.put(',');
      out.write(label.data(), static_cast<std::streamsize>(label.size()));
    }
    out.put('\n');
    for (const Sample& sample : samples_) {
      writeNumber(out, sample.time);
      out.put(',');
      const char* const OUTCOME = toString(sample.outcome);
      out.write(OUTCOME, static_cast<std::streamsize>(std::char_traits<char>::length(OUTCOME)));
      out.put(',');
      writeNumber(out, sample.newtonIterations);
      out.put(',');
      out.write(sample.mark.data(), static_cast<std::streamsize>(sample.mark.size()));
      for (const double VALUE : sample.values) {
        out.put(',');
        writeNumber(out, VALUE);
      }
      out.put('\n');
    }
  }

private:
  /// A voltage or a time in 17 significant digits, or a count, as text that does not depend on
  /// the stream: at most 24 characters.
  template <typename Number> static void writeNumber(std::ostream& out, Number value) {
    std::array<char, 32> text;
    const char* const END = format(text.data(), text.data() + text.size(), value);
    out.write(text.data(), END - text.data());
  }
  static const char* format(char* first, char* last, double value) {
    return std::to_chars(first, last, value, std::chars_format::general, 17).ptr;
  }
  static const char* format(char* first, char* last, std::size_t value) {
    return std::to_chars(first, last, value).ptr;
  }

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
