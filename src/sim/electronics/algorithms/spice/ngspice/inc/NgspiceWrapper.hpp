#ifndef APEX_NGSPICEWRAPPER_HPP
#define APEX_NGSPICEWRAPPER_HPP

/**
 * @file NgspiceWrapper.hpp
 * @brief Wrapper for libngspice providing golden reference SPICE simulations.
 *
 * Provides golden reference simulations for verifying device models
 * (MosfetLevel1, DiodeShockley, etc.) against industry-standard SPICE.
 *
 * A reference that answers for something other than what it was asked is
 * worse than none, so every entry point reports what libngspice said of the
 * request: a netlist it reports an error for, or says it left part of out,
 * is not loaded; an analysis it did not run to its end and solve is a
 * failure and leaves nothing to read. libngspice itself returns success in
 * all of those cases; the wrapper reads its messages.
 *
 * That is as far as the wrapper sees. What libngspice leaves out of a
 * netlist without saying so (an option it does not know is one) is not
 * detected, and OK does not mean that every feature a netlist asks for was
 * applied.
 *
 * libngspice is one simulator for the process and holds one circuit. The
 * wrapper that loaded a netlist last has the circuit; an analysis on any other
 * wrapper returns ERROR_NOT_INITIALIZED.
 *
 * @note NOT RT-safe. Calls libngspice, allocates memory dynamically.
 * @note NOT thread-safe. libngspice is not reentrant.
 */

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sim::electronics::algorithms::spice::ngspice {

/* ----------------------------- NgspiceStatus ----------------------------- */

enum class NgspiceStatus : std::uint8_t {
  OK = 0,
  ERROR_NOT_INITIALIZED,
  ERROR_NETLIST_LOAD_FAILED,
  ERROR_SIMULATION_FAILED,
  ERROR_NODE_NOT_FOUND,
  ERROR_LIBNGSPICE_NOT_AVAILABLE
};

const char* toString(NgspiceStatus status) noexcept;

/* ----------------------------- NgspiceWrapper ----------------------------- */

struct NgspiceWrapper {
  /* ----------------------------- Construction ----------------------------- */

  /**
   * Initialize libngspice and register callbacks, the first time a wrapper is
   * made in the process; later wrappers find it initialized.
   *
   * A circuit another wrapper has loaded stays loaded.
   *
   * @note NOT RT-safe.
   */
  NgspiceWrapper() noexcept;

  /**
   * Drop the results and, if this wrapper has the circuit, the circuit.
   *
   * @note NOT RT-safe.
   */
  ~NgspiceWrapper() noexcept;

  // Non-copyable, non-movable (libngspice state is global)
  NgspiceWrapper(const NgspiceWrapper&) = delete;
  NgspiceWrapper& operator=(const NgspiceWrapper&) = delete;
  NgspiceWrapper(NgspiceWrapper&&) = delete;
  NgspiceWrapper& operator=(NgspiceWrapper&&) = delete;

  /* ----------------------------- Netlist Loading ----------------------------- */

  /**
   * Load SPICE netlist from file.
   *
   * @note NOT RT-safe.
   *
   * @param netlistPath Path to SPICE netlist file (e.g., "circuit.sp")
   * @return As loadNetlistFromString() for the file's text;
   *         ERROR_NETLIST_LOAD_FAILED when the file cannot be read.
   */
  [[nodiscard]] NgspiceStatus loadNetlist(const std::string& netlistPath) noexcept;

  /**
   * Load SPICE netlist from string.
   *
   * The first line is the netlist's title. Whatever the outcome, the circuit
   * loaded before, on this wrapper or another, and this wrapper's results are
   * dropped first.
   *
   * @note NOT RT-safe.
   *
   * @param netlistContent SPICE netlist as string
   * @return OK when libngspice took the netlist, reported no error and no
   *         omission reading it, and holds a circuit with an element. What it
   *         leaves out without a message is not detected.
   *         ERROR_NETLIST_LOAD_FAILED, with no circuit loaded, when libngspice
   *         reported an error reading the netlist (an element it cannot parse,
   *         a model it does not have, a file it cannot include, a missing
   *         .end, a command of its control section that fails or that it does
   *         not have), when it said it ignored something of the netlist and
   *         went on, and when the circuit it read holds no element: none after
   *         the title, in an included file or in a subcircuit that is used.
   *         ERROR_LIBNGSPICE_NOT_AVAILABLE in a build without the library, and
   *         in a process where libngspice has exited: a netlist's commands can
   *         tell it to quit, and it exits on an error it does not recover from
   *         (an undefined parameter is one). That netlist's load fails, and
   *         the library takes no netlist again in the process.
   */
  [[nodiscard]] NgspiceStatus loadNetlistFromString(const std::string& netlistContent) noexcept;

  /* ----------------------------- Simulation ----------------------------- */

  /**
   * Run DC operating point analysis.
   *
   * @note NOT RT-safe.
   *
   * @return OK when ngspice found the operating point by iteration.
   *         ERROR_NOT_INITIALIZED when this wrapper has no circuit loaded.
   *         ERROR_SIMULATION_FAILED when it abandoned the analysis, and when it fell back
   *         on running a transient and taking where that ended, which need not be an
   *         operating point. The results of the analysis before are dropped in every case.
   */
  [[nodiscard]] NgspiceStatus runDcOperatingPoint() noexcept;

  /**
   * Run transient analysis.
   *
   * @note NOT RT-safe.
   *
   * @param tstop Stop time in seconds, greater than zero
   * @param tstep Time step in seconds, greater than zero
   * @return OK when ngspice reached the stop time from an operating point it found by
   *         iteration: the waveform's last time is @p tstop to one part in 10^12, and
   *         every vector has a value at every time. ERROR_NOT_INITIALIZED when this
   *         wrapper has no circuit loaded.
   *         ERROR_SIMULATION_FAILED when it abandoned the analysis (a time it refuses, a
   *         step that became too small), was paused before the stop time (a breakpoint of
   *         the netlist's control section) or started from its transient fallback; no
   *         part of the waveform is kept. The results of the analysis before are dropped
   *         in every case.
   */
  [[nodiscard]] NgspiceStatus runTransient(double tstop, double tstep) noexcept;

  /* ----------------------------- Result Extraction ----------------------------- */

  /**
   * Get node voltage from last simulation.
   *
   * After a transient analysis it is the voltage at the last time point. Names
   * are as ngspice gives them, in lower case. The current through a voltage
   * source is read the same way, in amperes, under "<source>#branch".
   *
   * @note NOT RT-safe.
   *
   * @param nodeName Node name (e.g., "out", "vdd")
   * @param voltage Output: node voltage in volts; untouched unless OK
   * @return OK on success, ERROR_NODE_NOT_FOUND if the last analysis solved no such node
   */
  [[nodiscard]] NgspiceStatus getNodeVoltage(const std::string& nodeName,
                                             double& voltage) const noexcept;

  /**
   * Get all node voltages from last simulation.
   *
   * @note NOT RT-safe.
   *
   * @return Map of node name -> voltage in volts, with each voltage source's
   *         current in amperes under "<source>#branch"; after a transient
   *         analysis also its last time under "time". Empty when the last
   *         analysis failed or none has run.
   */
  [[nodiscard]] const std::unordered_map<std::string, double>& getAllNodeVoltages() const noexcept;

  /**
   * Get transient waveform for a node.
   *
   * @note NOT RT-safe.
   *
   * @param nodeName Node name (e.g., "out")
   * @param times Output: time points; untouched unless OK
   * @param voltages Output: voltage values; untouched unless OK
   * @return OK on success, ERROR_NODE_NOT_FOUND if the last analysis was not a
   *         transient that solved such a node
   */
  [[nodiscard]] NgspiceStatus getNodeWaveform(const std::string& nodeName,
                                              std::vector<double>& times,
                                              std::vector<double>& voltages) const noexcept;

  /* ----------------------------- Utilities ----------------------------- */

  /**
   * Check if libngspice is available at runtime.
   *
   * @note RT-safe.
   *
   * @return true if libngspice shared library is loaded
   */
  [[nodiscard]] static bool isLibngspiceAvailable() noexcept;

  /**
   * Get the version of the linked libngspice, as the library reports it.
   *
   * @note NOT RT-safe.
   *
   * @return Version string (e.g., "ngspice-42"); "libngspice not available"
   *         in a build without the library
   */
  [[nodiscard]] std::string getVersion() const noexcept;

  /**
   * Drop the results and, if this wrapper has the circuit, the circuit.
   *
   * @note NOT RT-safe.
   */
  void clear() noexcept;

private:
  std::unordered_map<std::string, double> nodeVoltages_{};
  std::unordered_map<std::string, std::vector<double>> nodeWaveforms_{};
  std::vector<double> timePoints_{};
};

} // namespace sim::electronics::algorithms::spice::ngspice

#endif // APEX_NGSPICEWRAPPER_HPP
