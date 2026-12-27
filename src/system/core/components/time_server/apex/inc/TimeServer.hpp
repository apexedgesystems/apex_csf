#ifndef APEX_SYSTEM_CORE_TIME_SERVER_HPP
#define APEX_SYSTEM_CORE_TIME_SERVER_HPP
/**
 * @file TimeServer.hpp
 * @brief Sole time authority for the system.
 *
 * Ingests an external 1PPS edge through an IPps source, optionally pairs
 * it with a UTC reference (from GPS, ground command, or onboard clock),
 * correlates the local steady clock to UTC, and broadcasts the
 * TimeAtNextTone (TNT) message every PPS edge. Components compute UTC
 * by interpolating against the most recent TNT:
 *
 *     utcNow = epochNs + (steady_now_ns - localNs)
 *
 * State machine
 * -------------
 *  valid:   NONE -> VALID -> STALE -> FREERUN -> VALID (recovery)
 *  quality: UNKNOWN -> COARSE -> FINE -> PRECISE
 *
 * Quality progresses as:
 *  - UNKNOWN: boot, no reference yet.
 *  - COARSE:  PPS ticking but no fresh reference (HOLDOVER).
 *  - FINE:    PPS + reference paired, drift estimate not yet stable.
 *  - PRECISE: drift estimate has accumulated >= driftFilterTaps samples.
 *
 * Glitch rejection
 * ----------------
 *  Edges arriving outside the [500ms, 1500ms] window from the previous
 *  edge are counted as glitches and not used to update the correlation.
 *
 * RT-safety
 * ---------
 *  tick() is called from the executive's frame loop. Its own work is O(1)
 *  with no lock and no allocation, and processEdge() is bounded by the
 *  moving-average filter size. The rest of a call is work TimeServer is
 *  given, run inline on the caller's thread, and the call is as RT-safe as
 *  that work:
 *   - The PPS source. In the PPS modes every tick calls its readCapture().
 *     The microcontroller sources and MockPps read a latched value;
 *     LinuxPps makes a PPS_FETCH ioctl, a system call, every tick.
 *   - The steady-clock, wall-clock and CAN-sync delegates, called each tick
 *     in the modes that use them. The defaults read a clock; a delegate an
 *     application supplies must not allocate, block or wait.
 *   - A publish (the first tick, each edge, each state transition, and the
 *     commands that say so) broadcasts the time-at-next-tone through the
 *     internal bus the executive wired in: with ApexInterface, one buffer
 *     pool acquire and one queue push per recipient, which depend on
 *     contention from other threads. It then calls the broadcast delegate,
 *     an optional second sink for the same message, which has the same
 *     obligation as the other delegates.
 */

#include "src/system/core/components/time_server/apex/inc/TimeServerData.hpp"
#include "src/system/core/hal/base/IPps.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/CoreComponentBase.hpp"
#include "src/utilities/compatibility/inc/compat_span.hpp"
#include "src/utilities/concurrency/inc/Delegate.hpp"
#include "src/utilities/time/inc/TimeBase.hpp"

#include <cstdint>
#include <vector>

namespace system_core {
namespace time_server {

/* ----------------------------- TimeServer ----------------------------- */

/**
 * @class TimeServer
 * @brief Core component owning the system's wall-clock correlation.
 */
class TimeServer : public system_component::CoreComponentBase {
public:
  /// Component type identifier. Audited 2026-05-03 against the core range:
  /// 0 Executive, 1 Scheduler, 2 FileSystem, 3 Registry, 4 Interface,
  /// 5 ActionComponent, 6 TimeServer (this). 200+ is the support range.
  static constexpr std::uint16_t COMPONENT_ID = 6;

  /// Component name for collision detection.
  static constexpr const char* COMPONENT_NAME = "TimeServer";

  /// Lower / upper interval bounds for accepting a PPS edge as non-glitch.
  static constexpr std::int64_t MIN_VALID_INTERVAL_NS = 500'000'000LL;
  static constexpr std::int64_t MAX_VALID_INTERVAL_NS = 1'500'000'000LL;

  /// Maximum drift filter taps the moving average will hold (TPRM is clamped
  /// to this).
  static constexpr std::size_t MAX_DRIFT_TAPS = 64;

  /// Delegate the executive injects so TimeServer can read the local steady
  /// clock without coupling to a specific clock source.
  using SteadyClockDelegate = apex::concurrency::Delegate<std::int64_t>;

  /// Delegate the executive injects so TimeServer can broadcast the TNT
  /// without owning the bus.
  using BroadcastTntDelegate = apex::concurrency::Delegate<void, const TimeAtNextTone&>;

  /// Delegate for reading the host's wall-clock UTC in nanoseconds. Used
  /// only on the FREERUN transition: TimeServer latches CLOCK_REALTIME (or
  /// the platform equivalent) once as the new epoch anchor, so post-PPS
  /// holdover doesn't keep advancing UTC from a long-stale reference.
  /// On bare metal where no wall clock exists, leave this unset and
  /// FREERUN will keep the stale anchor (quality already reflects this).
  using WallClockDelegate = apex::concurrency::Delegate<std::int64_t>;

  /**
   * @struct CanSyncEvent
   * @brief One-shot CAN hardware-timestamped sync frame for CAN_SYNC mode.
   *
   * `present == true` -> a fresh sync frame is available; epochNs/localNs
   * are valid. `present == false` -> no new event since the last poll;
   * the timestamps are unspecified.
   *
   * The "delegate boundary" pattern intentionally pushes the CAN HAL
   * extension (hardware-timestamp readout) outside TimeServer. Wiring
   * up a real CAN_SYNC source requires an ICan implementation that
   * exposes per-frame hardware timestamps. TimeServer consumes them
   * through this struct without taking a dependency on the CAN HAL.
   */
  struct CanSyncEvent {
    std::int64_t epochNs = 0; ///< Network-time UTC carried in the sync frame.
    std::int64_t localNs = 0; ///< Receiver's hardware timestamp at frame arrival.
    bool present = false;     ///< True if a new sync event is available this tick.
  };

  /// Delegate that polls a CAN-sync source. Tick reads it once per frame
  /// in CAN_SYNC mode and anchors the correlation if `present` is set.
  using CanSyncDelegate = apex::concurrency::Delegate<CanSyncEvent>;

  TimeServer() noexcept;
  ~TimeServer() override = default;

  TimeServer(const TimeServer&) = delete;
  TimeServer& operator=(const TimeServer&) = delete;

  /* ----------------------------- Component identity ----------------------------- */

  [[nodiscard]] std::uint16_t componentId() const noexcept override { return COMPONENT_ID; }
  [[nodiscard]] const char* componentName() const noexcept override { return COMPONENT_NAME; }
  [[nodiscard]] const char* label() const noexcept override { return "TIME"; }

  /* ----------------------------- Wiring (call before init) ----------------------------- */

  /**
   * @brief Set the PPS source. Must be initialized by the caller.
   * @param pps Non-owning pointer; must outlive TimeServer.
   * @note RT-safe: stores pointer. tick() calls the source's readCapture() inline in
   *       the PPS modes, so tick() is as RT-safe as that call.
   */
  void setPpsSource(apex::hal::IPps* pps) noexcept { pps_ = pps; }

  /**
   * @brief Set the steady-clock delegate. Must return monotonic ns in the
   *        same domain as IPps timestamps.
   * @note RT-safe: stores function pointer pair.
   */
  void setSteadyClock(SteadyClockDelegate delegate) noexcept { steadyClock_ = delegate; }

  /**
   * @brief Set the TNT broadcast delegate.
   * @note RT-safe: stores function pointer pair. Every publish calls the delegate
   *       inline, so it must not allocate, block or wait.
   */
  void setBroadcastDelegate(BroadcastTntDelegate delegate) noexcept { broadcastTnt_ = delegate; }

  /**
   * @brief Set the wall-clock delegate used to anchor FREERUN.
   * @note Optional. If unset, FREERUN keeps the previous (stale) anchor.
   */
  void setWallClock(WallClockDelegate delegate) noexcept { wallClock_ = delegate; }

  /**
   * @brief Set the CAN-sync source delegate used in CAN_SYNC mode.
   * @note Optional. CAN_SYNC mode is a no-op until this delegate is
   *       wired and an ICan implementation exposes frame timestamps.
   */
  void setCanSyncSource(CanSyncDelegate delegate) noexcept { canSync_ = delegate; }

  /// Bring the base-class file-loading overload into scope alongside our
  /// in-memory struct overload below.
  using system_component::SystemComponentBase::loadTprm;

  /**
   * @brief Load TPRM-driven configuration from an in-memory struct.
   * @note RT-safe: small struct copy. Clamps driftFilterTaps to MAX_DRIFT_TAPS.
   */
  void loadTprm(const TimeServerTunableParams& params) noexcept;

  /**
   * @brief Boot-time ingest from the TPRM directory (framework contract).
   *
   * Reads the v3 payload for this component's fullUid when present and
   * applies it through loadTprm(params); absence leaves the designed
   * GPS-PRIMARY defaults in place.
   */
  [[nodiscard]] system_component::TprmIngest
  loadTprm(const std::filesystem::path& tprmDir) noexcept override;

  /** @brief Defaults are a designed configuration (PPS wiring is an app concern). */
  [[nodiscard]] bool paramsOptional() const noexcept override { return true; }

  /* ----------------------------- Runtime ----------------------------- */

  /**
   * @brief Run one frame. Polls the PPS source, advances state, broadcasts
   *        TNT on edges and on state transitions.
   * @param currentCycle Current scheduler cycle (used for MET).
   * @note RT-DEPENDS: on the PPS source's readCapture() in the PPS modes (a system call
   *       with LinuxPps), on the clock and CAN-sync delegates in the modes that call them,
   *       and, when it publishes (the first tick, each edge and each state transition), on
   *       the bus and the broadcast delegate: one broadcast through
   *       postBroadcastCommand(), whose pool acquire and queue pushes depend on contention
   *       from other threads. Its own work is O(driftFilterTaps) per edge and O(1)
   *       otherwise, with no lock and no allocation.
   */
  void tick(std::uint32_t currentCycle) noexcept;

  /* ----------------------------- Commands ----------------------------- */

  /**
   * @brief Accept a UTC reference time from a provider (GpsDriver, ground,
   *        or sim). Pending until the next PPS edge pairs with it.
   * @note RT-safe.
   */
  void handleSetReferenceTime(const SetReferenceTime& cmd) noexcept;

  /**
   * @brief Set absolute UTC immediately, without a PPS reference.
   *        Quality drops to COARSE; valid becomes VALID.
   * @note RT-DEPENDS: on the bus and the broadcast delegate. It publishes: one broadcast
   *       through postBroadcastCommand(), then the delegate. Its own work is O(1).
   */
  void handleSetTimeManual(const SetTimeManual& cmd) noexcept;

  /**
   * @brief Tear down all correlation state and return to NONE / UNKNOWN.
   * @note RT-safe.
   */
  void resetCorrelation() noexcept;

  /**
   * @brief Accept a remote primary's TNT in RELAY mode.
   *
   * RELAY mode has no local PPS source; correlation is established by
   * latching the local steady clock at the moment a remote TNT is
   * received. Quality is capped at COARSE because the network link
   * latency between primary and relay (UART, Ethernet SW stack, etc.)
   * is the dominant error term -- typically 0.1-5 ms.
   *
   * Has no effect outside RELAY mode (caller can still dispatch the
   * opcode; TimeServer just ignores it).
   *
   * @note RT-DEPENDS: on the bus and the broadcast delegate. In RELAY mode it publishes:
   *       one broadcast through postBroadcastCommand(), then the delegate. Its own work
   *       is O(1).
   */
  void handleAcceptRemoteTnt(const TimeAtNextTone& remote) noexcept;

  /* ----------------------------- Bus command opcodes ----------------------------- */

  /// SET_REFERENCE_TIME -- payload: SetReferenceTime, no response.
  static constexpr std::uint16_t OP_SET_REFERENCE_TIME = 0x0601;
  /// TIME_AT_NEXT_TONE -- outbound broadcast only; never received as a command.
  static constexpr std::uint16_t OP_TIME_AT_NEXT_TONE = 0x0602;
  /// GET_TIME_STATUS -- no payload, response: TimeServerOutput.
  static constexpr std::uint16_t OP_GET_TIME_STATUS = 0x0603;
  /// SET_TIME_MANUAL -- payload: SetTimeManual, no response.
  static constexpr std::uint16_t OP_SET_TIME_MANUAL = 0x0604;
  /// RESET_CORRELATION -- no payload, no response.
  static constexpr std::uint16_t OP_RESET_CORRELATION = 0x0605;
  /// ACCEPT_REMOTE_TNT -- payload: TimeAtNextTone (a remote primary's TNT).
  /// Used by RELAY mode to ingest TNT received over the network. No response.
  static constexpr std::uint16_t OP_ACCEPT_REMOTE_TNT = 0x0606;

  /**
   * @brief Dispatch a bus command to the appropriate handler.
   * @return CommandResult::SUCCESS on ACK, NOT_IMPLEMENTED for unknown
   *         opcodes (delegates to the base class for common opcodes
   *         0x0080-0x00FF), INVALID_PAYLOAD for malformed payloads.
   */
  [[nodiscard]] std::uint8_t handleCommand(std::uint16_t opcode,
                                           apex::compat::rospan<std::uint8_t> payload,
                                           std::vector<std::uint8_t>& response) noexcept override;

  /* ----------------------------- Inspection ----------------------------- */

  /** @brief Most recently published OUTPUT block. */
  [[nodiscard]] const TimeServerOutput& output() const noexcept { return output_; }

  /** @brief Most recently broadcast TNT. */
  [[nodiscard]] const TimeAtNextTone& currentTnt() const noexcept { return tnt_; }

  /** @brief Cumulative count of edges rejected as glitches. */
  [[nodiscard]] std::uint32_t glitchCount() const noexcept { return glitchCount_; }

  /** @brief Number of drift samples currently held by the moving average. */
  [[nodiscard]] std::size_t driftSampleCount() const noexcept { return driftSamplesCount_; }

  /** @brief Compute current UTC by interpolation. Returns 0 if no correlation. */
  [[nodiscard]] std::int64_t computeUtcNs(std::int64_t steadyNowNs) const noexcept;

  /**
   * @brief Compute current UTC nanoseconds using the configured steady-clock
   *        delegate. Returns 0 if no correlation or no steady clock wired.
   * @note RT-safe: O(1) -- one delegate call, one subtract, one add.
   */
  [[nodiscard]] std::int64_t currentUtcNs() const noexcept;

  /**
   * @brief Build a TimeProviderDelegate that returns current UTC microseconds
   *        for use as ActionComponent's ATS time source.
   * @return Delegate wired to read this TimeServer (no copy; pointer to *this).
   * @note RT-safe: O(1). The delegate uses TimeServer's configured steady
   *       clock, so a test that drives a synthetic SteadyClockDelegate sees
   *       deterministic UTC values out of the time provider too. Returns 0
   *       microseconds if correlation is not yet established.
   */
  [[nodiscard]] apex::time::TimeProviderDelegate utcTimeProvider() noexcept;

  /**
   * @brief Default monotonic-clock delegate suitable for setSteadyClock.
   * @return Delegate that calls clock_gettime(CLOCK_MONOTONIC).
   * @note POSIX-only.
   */
  [[nodiscard]] static SteadyClockDelegate defaultSteadyClock() noexcept;

  /**
   * @brief Default wall-clock delegate suitable for setWallClock.
   * @return Delegate that calls clock_gettime(CLOCK_REALTIME) and returns
   *         nanoseconds since the Unix epoch.
   * @note POSIX-only. NTP discipline (when active) keeps this within
   *       ~10 ms of UTC, which is the FREERUN accuracy goal.
   */
  [[nodiscard]] static WallClockDelegate defaultWallClock() noexcept;

protected:
  /// Lifecycle hook called from CoreComponentBase::init(). Registers the
  /// OUTPUT and TUNABLE_PARAM blocks with the registry so consumers can
  /// discover them by category + name without holding a TimeServer
  /// pointer. The correlation state itself is established by the first
  /// successful PPS edge plus reference, not at init().
  [[nodiscard]] std::uint8_t doInit() noexcept override;

private:
  void processEdge(std::int64_t edgeLocalNs, std::uint32_t edgePulseCount) noexcept;
  void tickPtpSync() noexcept;
  void tickCanSync() noexcept;
  [[nodiscard]] bool isIntervalValid(std::int64_t intervalNs) const noexcept;
  std::int32_t pushDriftSample(std::int64_t intervalNs) noexcept;
  void updateNextTonePrediction() noexcept;
  void publish() noexcept;
  void checkStaleness(std::int64_t nowNs) noexcept;
  void promoteQualityIfStable() noexcept;
  [[nodiscard]] std::int64_t now() const noexcept { return steadyClock_(); }

  // Wiring
  apex::hal::IPps* pps_ = nullptr;
  SteadyClockDelegate steadyClock_;
  BroadcastTntDelegate broadcastTnt_;
  WallClockDelegate wallClock_;
  CanSyncDelegate canSync_;

  // Configuration
  TimeServerTunableParams tprm_;

  // Published state
  TimeServerOutput output_{};
  TimeAtNextTone tnt_{};

  // Pending reference waiting to pair with the next edge
  bool refPending_ = false;
  std::int64_t pendingRefEpochNs_ = 0;
  std::uint8_t pendingRefSource_ = static_cast<std::uint8_t>(TimeSource::GPS);
  std::uint8_t pendingRefQuality_ = static_cast<std::uint8_t>(TimeQuality::FINE);
  bool haveReference_ = false;

  // Most recent edge state
  std::int64_t lastEdgeLocalNs_ = 0;
  std::int64_t lastEdgeEpochNs_ = 0;
  std::uint32_t lastEdgePulseCount_ = 0;
  bool haveLastEdge_ = false;

  // Drift estimation: ring buffer of (intervalNs - 1e9) samples, in ppb.
  std::int32_t driftSamples_[MAX_DRIFT_TAPS] = {};
  std::size_t driftSamplesHead_ = 0;
  std::size_t driftSamplesCount_ = 0;
  std::int64_t driftSampleSum_ = 0;
  std::int32_t driftPpb_ = 0;

  // Counters
  std::uint64_t metCycles_ = 0;
  std::uint32_t glitchCount_ = 0;
  std::uint32_t totalPpsCount_ = 0; // cumulative valid edges since boot

  // Sub-edge cadence pacing for PTP_SYNC and CAN_SYNC: re-anchor each
  // tick but only publish at 1 Hz so we match the broadcast cadence
  // primary/secondary modes hit naturally.
  std::int64_t lastPublishLocalNs_ = 0;
  bool havePublishMark_ = false;

  // State
  TimeValid valid_ = TimeValid::NONE;
  TimeQuality quality_ = TimeQuality::UNKNOWN;
  TimeSource source_ = TimeSource::ONBOARD;
  std::uint8_t flags_ = 0;
  bool firstTick_ = true;
};

} // namespace time_server
} // namespace system_core

#endif // APEX_SYSTEM_CORE_TIME_SERVER_HPP
