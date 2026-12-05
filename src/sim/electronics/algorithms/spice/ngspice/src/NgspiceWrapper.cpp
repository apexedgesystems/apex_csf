/**
 * @file NgspiceWrapper.cpp
 * @brief Implementation of the libngspice wrapper.
 */

#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"

#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if APEX_HAS_LIBNGSPICE
#include <ngspice/sharedspice.h>
#endif

namespace sim::electronics::algorithms::spice::ngspice {

/* ----------------------------- NgspiceStatus ----------------------------- */

const char* toString(NgspiceStatus status) noexcept {
  switch (status) {
  case NgspiceStatus::OK:
    return "OK";
  case NgspiceStatus::ERROR_NOT_INITIALIZED:
    return "ERROR_NOT_INITIALIZED";
  case NgspiceStatus::ERROR_NETLIST_LOAD_FAILED:
    return "ERROR_NETLIST_LOAD_FAILED";
  case NgspiceStatus::ERROR_SIMULATION_FAILED:
    return "ERROR_SIMULATION_FAILED";
  case NgspiceStatus::ERROR_NODE_NOT_FOUND:
    return "ERROR_NODE_NOT_FOUND";
  case NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE:
    return "ERROR_LIBNGSPICE_NOT_AVAILABLE";
  }
  return "UNKNOWN";
}

/* ----------------------------- File Helpers ----------------------------- */

namespace {

bool readFileToString(const std::string& path, std::string& content) {
  std::ifstream file(path);
  if (!file.is_open()) {
    return false;
  }

  std::stringstream buffer;
  buffer << file.rdbuf();
  content = buffer.str();
  return true;
}

#if APEX_HAS_LIBNGSPICE

/* ----------------------------- What ngspice Said ----------------------------- */

/// What libngspice said during one call into it. Short of its own exit a call returns 0 for
/// a netlist it took and for a command it ran, whatever became of either, so its messages
/// are the only report.
struct Heard {
  /// A line of its error stream that begins "Error", or that says a command of the
  /// netlist's control section is not one it has or has implemented.
  bool error = false;
  bool ignored = false; ///< "ignored": it left something of the netlist out and went on.
  bool aborted = false; ///< "simulation(s) aborted": the analysis was abandoned.
  /// "simulation interrupted" or "simulation not started": the analysis was paused before
  /// its end, as a breakpoint of the netlist's control section does, or never ran.
  bool stopped = false;
  /// "Transient op started": no iteration found the operating point, and it went on to run a
  /// transient for a fixed time and take where that ended. That need not be an operating
  /// point (a capacitor fed by a current source is returned partly charged), and ngspice
  /// calls it a success.
  bool transientOp = false;
  std::string version;             ///< "ngspice-<n>": the line its short version command prints.
  std::vector<std::string> output; ///< The lines of its output stream.
};

// libngspice 42 hands each line to the callback on the calling thread, before the call
// returns. The lock is for a library built to send its lines from a thread of its own.
std::mutex heardMutex;

/// Where what libngspice says is written: the record of the call in progress, or nowhere.
Heard* listener = nullptr;

/// Listens to libngspice for one call into it. What the library says while no call is
/// listening is dropped, so nothing it says is kept from one call to the next.
class Listening {
public:
  Listening() noexcept {
    const std::lock_guard<std::mutex> LOCK(heardMutex);
    listener = &heard_;
  }
  ~Listening() {
    const std::lock_guard<std::mutex> LOCK(heardMutex);
    listener = nullptr;
  }
  Listening(const Listening&) = delete;
  Listening& operator=(const Listening&) = delete;
  Listening(Listening&&) = delete;
  Listening& operator=(Listening&&) = delete;

  /// Give what was heard so far.
  [[nodiscard]] Heard heard() noexcept {
    const std::lock_guard<std::mutex> LOCK(heardMutex);
    return std::move(heard_);
  }

private:
  Heard heard_;
};

/// The wrapper whose circuit libngspice holds, if any. libngspice is one simulator for the
/// process and holds one circuit for all the wrappers in it.
const NgspiceWrapper* holder = nullptr;

/// Set once libngspice has run its exit. A netlist's commands can ask that of it ("quit"),
/// and it does so by itself on an error it does not recover from (an undefined parameter is
/// one). It expects to be unloaded then, which a linked library cannot be, and refuses or
/// crashes on another netlist: the wrapper gives it none. The commands the wrapper still
/// sends it (dropping a circuit and its plots, asking its version) it takes.
std::atomic<bool> libraryExited{false};

/* ----------------------------- ngspice Callbacks ----------------------------- */

// Nothing ngspice prints is passed on. Each line arrives as "stdout <text>" or
// "stderr <text>".
int ngspiceSendChar(char* output, int /*id*/, void* /*userData*/) {
  if (output == nullptr) {
    return 0;
  }
  constexpr std::string_view ERROR_STREAM = "stderr ";
  constexpr std::string_view OUTPUT_STREAM = "stdout ";
  constexpr std::string_view BANNER = "stdout ** ";
  constexpr std::size_t NOWHERE = std::string_view::npos;
  const std::string_view LINE(output);
  const std::lock_guard<std::mutex> LOCK(heardMutex);
  if (listener == nullptr) {
    return 0;
  }
  Heard& heard = *listener;
  if (LINE.starts_with(ERROR_STREAM)) {
    const std::string_view TEXT = LINE.substr(ERROR_STREAM.size());
    heard.error = heard.error || TEXT.starts_with("Error");
    heard.error = heard.error || TEXT.find(": no such command available") != NOWHERE;
    heard.error = heard.error || TEXT.find(": command is not implemented") != NOWHERE;
    heard.ignored = heard.ignored || TEXT.find("ignored") != NOWHERE;
    heard.aborted = heard.aborted || TEXT.find("simulation(s) aborted") != NOWHERE;
    heard.stopped = heard.stopped || TEXT.find("simulation interrupted") != NOWHERE;
    heard.stopped = heard.stopped || TEXT.find("simulation not started") != NOWHERE;
    heard.transientOp = heard.transientOp || TEXT.find("Transient op started") != NOWHERE;
  } else if (LINE.starts_with(BANNER) && LINE.substr(BANNER.size()).starts_with("ngspice-")) {
    heard.version = std::string(LINE.substr(BANNER.size()));
  } else if (LINE.starts_with(OUTPUT_STREAM)) {
    heard.output.emplace_back(LINE.substr(OUTPUT_STREAM.size()));
  }
  return 0;
}

int ngspiceSendStat(char* /*status*/, int /*id*/, void* /*userData*/) { return 0; }

int ngspiceControlledExit(int /*status*/, NG_BOOL /*immediate*/, NG_BOOL /*quitexit*/, int /*id*/,
                          void* /*userData*/) {
  libraryExited.store(true);
  return 0;
}

int ngspiceSendData(pvecvaluesall /*data*/, int /*count*/, int /*id*/, void* /*userData*/) {
  return 0;
}

int ngspiceSendInitData(pvecinfoall /*data*/, int /*id*/, void* /*userData*/) { return 0; }

int ngspiceBGThreadRunning(NG_BOOL /*running*/, int /*id*/, void* /*userData*/) { return 0; }

/* ----------------------------- ngspice Commands ----------------------------- */

/// Initialize libngspice the first time a wrapper is made. It is one simulator for the
/// process, and initializing it again leaves what the time before allocated unfreed.
void initializeOnce() noexcept {
  static const int initialized =
      ngSpice_Init(ngspiceSendChar, ngspiceSendStat, ngspiceControlledExit, ngspiceSendData,
                   ngspiceSendInitData, ngspiceBGThreadRunning, nullptr);
  (void)initialized;
}

int command(const char* text) noexcept { return ngSpice_Command(const_cast<char*>(text)); }

/// Give libngspice a netlist and return what it said of it.
Heard heardOfNetlist(char** lines, int& result) noexcept {
  Listening listening;
  result = ngSpice_Circ(lines);
  return listening.heard();
}

/// Run an analysis and say whether ngspice ran it to its end and found a solution for it. The
/// plots of earlier analyses are dropped first, so the current plot afterwards is this
/// analysis's.
bool analysisSolved(const char* text) noexcept {
  command("destroy all");
  Listening listening;
  const int RESULT = command(text);
  const Heard SAID = listening.heard();
  return RESULT == 0 && !SAID.aborted && !SAID.stopped && !SAID.transientOp;
}

/// Whether a transient's time points run to the stop time that was asked for: the last of
/// them within one part in 10^12 of it. The command carries the time in 17 digits; the bound
/// is on the time reached, and says nothing of how well the circuit was solved.
bool reachesStopTime(const std::vector<double>& times, double tstop) noexcept {
  constexpr double CLOSENESS = 1.0e-12;
  return !times.empty() && std::abs(times.back() - tstop) <= CLOSENESS * tstop;
}

/// Whether the circuit libngspice holds has an element. It takes a netlist with none and
/// crashes in the analysis, so the wrapper asks before it lets one run.
///
/// What is read is libngspice's own listing of the circuit: the netlist as it stands once
/// included files are read, comments and the definitions of subcircuits nothing uses are
/// dropped and continued lines joined. It prints the title, then each line as
/// "<number> : <text>" in lower case, the title again as line 1; a line reaches the callback
/// without the blanks before it. After the title an element line begins with a letter; the
/// lines of a control section are commands.
bool heldCircuitHasAnElement() noexcept {
  Listening listening;
  command("listing");
  const std::vector<std::string> LISTING = listening.heard().output;

  constexpr std::string_view SEPARATOR = " : ";
  bool inControl = false;
  for (std::size_t i = 1; i < LISTING.size(); ++i) {
    const std::string_view LINE = LISTING[i];
    const std::size_t MARK = LINE.find(SEPARATOR);
    if (MARK == std::string_view::npos) {
      continue;
    }
    const std::string_view NUMBER = LINE.substr(0, MARK);
    const std::string_view TEXT = LINE.substr(MARK + SEPARATOR.size());
    if (NUMBER == "1" || TEXT.empty()) {
      continue;
    }
    if (TEXT.starts_with(".control")) {
      inControl = true;
    } else if (TEXT.starts_with(".endc")) {
      inControl = false;
    } else if (!inControl && std::isalpha(static_cast<unsigned char>(TEXT.front())) != 0) {
      return true;
    }
  }
  return false;
}

/// Take the circuit libngspice holds away from it, with the plots of its analyses.
void dropHeldCircuit() noexcept {
  if (holder != nullptr) {
    command("remcirc");
    holder = nullptr;
  }
  command("destroy all");
}

/* ----------------------------- ngspice Result Extraction ----------------------------- */

void extractNodeVoltages(std::unordered_map<std::string, double>& nodeVoltages) {
  nodeVoltages.clear();

  char* curPlot = ngSpice_CurPlot();
  if (curPlot == nullptr) {
    return;
  }

  char** allVecs = ngSpice_AllVecs(curPlot);
  if (allVecs == nullptr) {
    return;
  }

  std::string plotPrefix = std::string(curPlot) + ".";

  for (int i = 0; allVecs[i] != nullptr; ++i) {
    std::string vecName = plotPrefix + allVecs[i];
    pvector_info info = ngGet_Vec_Info(const_cast<char*>(vecName.c_str()));
    if (info == nullptr || info->v_realdata == nullptr) {
      continue;
    }

    // Store using the short name (without plot prefix)
    std::string shortName = allVecs[i];
    nodeVoltages[shortName] = info->v_realdata[info->v_length - 1];
  }
}

#endif // APEX_HAS_LIBNGSPICE

} // namespace

/* ----------------------------- NgspiceWrapper Methods ----------------------------- */

NgspiceWrapper::NgspiceWrapper() noexcept {
#if APEX_HAS_LIBNGSPICE
  initializeOnce();
#endif
}

NgspiceWrapper::~NgspiceWrapper() noexcept { clear(); }

/* ----------------------------- Netlist Loading ----------------------------- */

NgspiceStatus NgspiceWrapper::loadNetlist(const std::string& netlistPath) noexcept {
  if (!isLibngspiceAvailable()) {
    return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
  }

  std::string content;
  if (!readFileToString(netlistPath, content)) {
    clear();
    return NgspiceStatus::ERROR_NETLIST_LOAD_FAILED;
  }

  return loadNetlistFromString(content);
}

NgspiceStatus NgspiceWrapper::loadNetlistFromString(const std::string& netlistContent) noexcept {
  if (!isLibngspiceAvailable()) {
    return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
  }

#if APEX_HAS_LIBNGSPICE
  // Whatever becomes of this netlist, the circuit before it and its results are gone: a
  // wrapper never answers for a circuit other than the last it was given.
  nodeVoltages_.clear();
  nodeWaveforms_.clear();
  timePoints_.clear();
  dropHeldCircuit();

  // Split netlist string into lines for ngSpice_Circ
  std::vector<std::string> lines;
  std::istringstream stream(netlistContent);
  std::string line;

  while (std::getline(stream, line)) {
    lines.push_back(line);
  }

  if (libraryExited.load()) {
    return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
  }

  // Build char* array (ngSpice_Circ expects null-terminated array)
  std::vector<char*> circArray;
  circArray.reserve(lines.size() + 1);
  for (auto& l : lines) {
    circArray.push_back(l.data());
  }
  circArray.push_back(nullptr);

  int result = 0;
  const Heard SAID = heardOfNetlist(circArray.data(), result);
  holder = this;
  if (result != 0 || SAID.error || SAID.ignored || !heldCircuitHasAnElement()) {
    // What ngspice kept of a netlist it could not read, or read in part, is not the circuit
    // that was written, and a circuit without an element cannot be analysed.
    dropHeldCircuit();
    return NgspiceStatus::ERROR_NETLIST_LOAD_FAILED;
  }

  return NgspiceStatus::OK;
#else
  (void)netlistContent;
  return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
#endif
}

/* ----------------------------- Simulation ----------------------------- */

NgspiceStatus NgspiceWrapper::runDcOperatingPoint() noexcept {
  if (!isLibngspiceAvailable()) {
    return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
  }

#if APEX_HAS_LIBNGSPICE
  // Whatever becomes of this analysis, the results of the one before are gone.
  nodeVoltages_.clear();
  nodeWaveforms_.clear();
  timePoints_.clear();
  if (holder != this) {
    return NgspiceStatus::ERROR_NOT_INITIALIZED;
  }

  if (!analysisSolved("op")) {
    return NgspiceStatus::ERROR_SIMULATION_FAILED;
  }

  extractNodeVoltages(nodeVoltages_);
  return NgspiceStatus::OK;
#else
  return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
#endif
}

NgspiceStatus NgspiceWrapper::runTransient(double tstop, double tstep) noexcept {
  if (!isLibngspiceAvailable()) {
    return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
  }

#if APEX_HAS_LIBNGSPICE
  // Whatever becomes of this analysis, the results of the one before are gone.
  nodeVoltages_.clear();
  nodeWaveforms_.clear();
  timePoints_.clear();
  if (holder != this) {
    return NgspiceStatus::ERROR_NOT_INITIALIZED;
  }

  // "tran <tstep> <tstop>", each with the digits that give the double back.
  std::array<char, 128> cmd{};
  std::snprintf(cmd.data(), cmd.size(), "tran %.17g %.17g", tstep, tstop);

  if (!analysisSolved(cmd.data())) {
    return NgspiceStatus::ERROR_SIMULATION_FAILED;
  }

  char* curPlot = ngSpice_CurPlot();
  if (curPlot == nullptr) {
    return NgspiceStatus::ERROR_SIMULATION_FAILED;
  }

  char** allVecs = ngSpice_AllVecs(curPlot);
  if (allVecs == nullptr) {
    return NgspiceStatus::ERROR_SIMULATION_FAILED;
  }

  std::string plotPrefix = std::string(curPlot) + ".";

  // Extract time vector first
  std::string timeVecName = plotPrefix + "time";
  pvector_info timeInfo = ngGet_Vec_Info(const_cast<char*>(timeVecName.c_str()));
  if (timeInfo != nullptr && timeInfo->v_realdata != nullptr) {
    timePoints_.assign(timeInfo->v_realdata, timeInfo->v_realdata + timeInfo->v_length);
  }

  // Extract all other vectors
  for (int i = 0; allVecs[i] != nullptr; ++i) {
    std::string vecName = plotPrefix + allVecs[i];
    pvector_info info = ngGet_Vec_Info(const_cast<char*>(vecName.c_str()));
    if (info == nullptr || info->v_realdata == nullptr) {
      continue;
    }

    std::string shortName = allVecs[i];
    nodeWaveforms_[shortName].assign(info->v_realdata, info->v_realdata + info->v_length);
  }

  // A transient that solved has its time points to the stop time, and a value of every
  // vector at each of them. One that does not is not passed on in part.
  bool whole = reachesStopTime(timePoints_, tstop);
  for (const auto& [name, values] : nodeWaveforms_) {
    whole = whole && values.size() == timePoints_.size();
  }
  if (!whole) {
    nodeWaveforms_.clear();
    timePoints_.clear();
    return NgspiceStatus::ERROR_SIMULATION_FAILED;
  }

  // The node voltages after a transient are those of its last time point.
  extractNodeVoltages(nodeVoltages_);

  return NgspiceStatus::OK;
#else
  (void)tstop;
  (void)tstep;
  return NgspiceStatus::ERROR_LIBNGSPICE_NOT_AVAILABLE;
#endif
}

/* ----------------------------- Result Extraction ----------------------------- */

NgspiceStatus NgspiceWrapper::getNodeVoltage(const std::string& nodeName,
                                             double& voltage) const noexcept {
  auto it = nodeVoltages_.find(nodeName);
  if (it == nodeVoltages_.end()) {
    return NgspiceStatus::ERROR_NODE_NOT_FOUND;
  }

  voltage = it->second;
  return NgspiceStatus::OK;
}

const std::unordered_map<std::string, double>& NgspiceWrapper::getAllNodeVoltages() const noexcept {
  return nodeVoltages_;
}

NgspiceStatus NgspiceWrapper::getNodeWaveform(const std::string& nodeName,
                                              std::vector<double>& times,
                                              std::vector<double>& voltages) const noexcept {
  auto it = nodeWaveforms_.find(nodeName);
  if (it == nodeWaveforms_.end()) {
    return NgspiceStatus::ERROR_NODE_NOT_FOUND;
  }

  times = timePoints_;
  voltages = it->second;
  return NgspiceStatus::OK;
}

/* ----------------------------- Utilities ----------------------------- */

bool NgspiceWrapper::isLibngspiceAvailable() noexcept {
#if APEX_HAS_LIBNGSPICE
  return true;
#else
  return false;
#endif
}

std::string NgspiceWrapper::getVersion() const noexcept {
#if APEX_HAS_LIBNGSPICE
  Listening listening;
  command("version -s");
  return listening.heard().version;
#else
  return "libngspice not available";
#endif
}

void NgspiceWrapper::clear() noexcept {
  nodeVoltages_.clear();
  nodeWaveforms_.clear();
  timePoints_.clear();

#if APEX_HAS_LIBNGSPICE
  if (holder == this) {
    dropHeldCircuit();
  }
#endif
}

} // namespace sim::electronics::algorithms::spice::ngspice
