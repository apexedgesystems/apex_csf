#ifndef APEX_SYSTEM_CORE_INTERFACE_APEX_HPP
#define APEX_SYSTEM_CORE_INTERFACE_APEX_HPP
/**
 * @file ApexInterface.hpp
 * @brief Interface component with protocol-agnostic internal bus and APROTO external boundary.
 *
 * Design:
 * - Single TCP socket for bidirectional cmd/tlm traffic.
 * - Configurable framing: SLIP (default) or COBS.
 * - Internal bus is protocol-free: MessageBuffer carries payload + metadata fields.
 * - APROTO encoding/decoding happens only at the external boundary:
 *   - RX: Decode APROTO, strip header, route payload + metadata to components.
 *   - TX: Wrap payload + metadata in APROTO header, frame with SLIP/COBS, send.
 * - Scheduler calls InterfaceBase::pollSockets(timeoutMs) on cadence.
 *
 * Command Routing:
 * - System opcodes (0x0000-0x00FF) are handled locally (PING, GET_STATUS, etc.).
 * - Component opcodes (0x0100+) are routed to component via Registry lookup.
 * - ACK/NAK responses are built and queued for TX.
 */

#include "src/system/core/components/interface/apex/inc/ApexInterfaceTunables.hpp"
#include "src/system/core/components/interface/apex/inc/BufferPool.hpp"
#include "src/system/core/components/interface/apex/inc/ComponentQueues.hpp"
#include "src/system/core/components/interface/apex/inc/FileTransferHandler.hpp"
#include "src/system/core/components/interface/apex/inc/InterfaceBase.hpp"
#include "src/system/core/infrastructure/protocols/aproto/inc/AprotoCodec.hpp"
#include "src/system/core/infrastructure/protocols/aproto/inc/AprotoTypes.hpp"
#include "src/system/core/infrastructure/protocols/framing/cobs/inc/COBSFraming.hpp"
#include "src/system/core/infrastructure/protocols/framing/slip/inc/SLIPFraming.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/IInternalBus.hpp"

#include <atomic>
#include <cstdint>

#include <array>
#include <memory>

namespace system_core {

// Forward declarations
namespace system_component {
class IComponentResolver;
class SystemComponentBase;
} // namespace system_component

namespace interface {

/* ----------------------------- Constants ----------------------------- */

/// NAK status code for dropped frames due to framing errors.
inline constexpr std::uint8_t NAK_STATUS_FRAMES_DROPPED = 0x07;

/* ----------------------------- ApexInterface ----------------------------- */

/**
 * @class ApexInterface
 * @brief Concrete interface with configurable framing and APROTO command routing.
 *
 * Provides a single TCP socket for bidirectional command/telemetry traffic.
 * Framing protocol (SLIP or COBS) is configurable via tunables.
 * Commands are routed to registered components via the Registry.
 *
 * Also implements IInternalBus for internal component-to-component messaging.
 */
class ApexInterface : public InterfaceBase, public system_component::IInternalBus {
public:
  /// Maximum decoded frame size. Must accommodate the largest possible APROTO packet:
  /// APROTO header (14) + crypto metadata (8, optional) + file chunk payload (2 + chunk_size)
  /// + CRC (4). With default 4096-byte chunks this is 4124 bytes; 8192 gives headroom.
  static constexpr std::size_t FRAME_BUFFER_MAX = 8192;

  /// How many clients the interface reads commands from at a time. Each has a frame of its
  /// own in the making, from its first byte until its connection ends; a client that sends
  /// while this many others have one is closed (rxClientsRefused()). Clients that only
  /// receive are not counted.
  static constexpr std::size_t RX_STREAMS_MAX = 8;

  ApexInterface() noexcept = default;

  ~ApexInterface() override = default;

  /**
   * @brief Build a SocketConfiguration from tunables and configure the base.
   *        Creates a single TCP server socket with the configured framing.
   *        Caller must shutdown() before reconfiguring.
   */
  [[nodiscard]] Status configure(const ApexInterfaceTunables& t) noexcept;

  /**
   * @brief Load interface tunables from TPRM directory.
   * @param tprmDir Directory containing extracted TPRM files.
   * @return true on success, false if load failed (uses defaults).
   * @note Reads "{componentId:06x}.tprm" (e.g., "000004.tprm") and calls configure().
   * @note NOT RT-safe: File I/O.
   */
  system_component::TprmIngest loadTprm(const std::filesystem::path& tprmDir) noexcept override;

  /**
   * @brief Set component resolver for command routing.
   * @param resolver Pointer to component resolver (must remain valid during operation).
   * @note Call after configure() and before polling.
   * @note If not set, component routing returns ERROR_COMPONENT_NOT_FOUND.
   * @note The resolver is typically a RegistryBase or Executive adapter.
   */
  void setComponentResolver(system_component::IComponentResolver* resolver) noexcept {
    componentResolver_ = resolver;
  }

  /**
   * @brief Set filesystem root for file transfer operations.
   * @param fsRoot Root directory for file staging and delivery (typically .apex_fs/).
   * @note Call after configure() and before polling.
   * @note File transfer destinations are relative to this root.
   */
  void setFileSystemRoot(const std::filesystem::path& fsRoot) noexcept {
    fileTransfer_ = FileTransferHandler(fsRoot); // Move-assign from temporary.
  }

  /**
   * @brief Get the configured framing type.
   * @return Current framing type (SLIP or COBS).
   */
  [[nodiscard]] FramingType framingType() const noexcept { return tunables_.framing; }

  /**
   * @brief Handle commands addressed to the interface.
   * @param opcode Command opcode.
   * @param payload Command payload.
   * @param response Response payload (output).
   * @return 0 on success, nonzero error code on failure.
   * @note Handles system opcodes (NOOP, PING, GET_STATUS, RESET).
   */
  [[nodiscard]] std::uint8_t handleCommand(std::uint16_t opcode,
                                           apex::compat::rospan<std::uint8_t> payload,
                                           std::vector<std::uint8_t>& response) noexcept override;

  /* ----------------------------- Queue Management ----------------------------- */

  /**
   * @brief Allocate command/telemetry queues for a component.
   * @param fullUid Component's fullUid.
   * @return Pointer to allocated queues, or nullptr on failure.
   * @note NOT RT-safe: Call during registration, before freeze.
   */
  ComponentQueues* allocateQueues(std::uint32_t fullUid) noexcept {
    return queueMgr_.allocate(fullUid);
  }

  /**
   * @brief Get queues for a component.
   * @param fullUid Component's fullUid.
   * @return Pointer to queues, or nullptr if not found.
   * @note RT-safe.
   * @note The pointer is for posting and for reading the queues' state. Each queue has one
   *       consumer, the drain that pops it; nothing else may pop it (ComponentQueues).
   */
  [[nodiscard]] ComponentQueues* getQueues(std::uint32_t fullUid) noexcept {
    return queueMgr_.get(fullUid);
  }

  /**
   * @brief Freeze queue allocation (call after all components registered).
   * @note After freeze, allocateQueues() returns nullptr.
   */
  void freezeQueues() noexcept { queueMgr_.freeze(); }

  /**
   * @brief Drain telemetry from all component outboxes and transmit.
   * @note Call from the external-I/O thread only, where pollSockets() runs. The drain is
   *       the outboxes' one consumer and uses that thread's encode scratch and its frame
   *       counter; no other thread may pop an outbox while it can run.
   * @note RT-DEPENDS: no lock and no allocation. It runs until every outbox is empty, so
   *       the outboxes' capacity bounds its work only while no producer refills one. Each
   *       message is a pop, an encode into fixed scratch, enqueueTxMessage() and a
   *       BufferPool::release() (BufferPool.hpp, RT-Safety).
   */
  void drainTelemetryOutboxes() noexcept;

  /**
   * @brief Emit pending COMPLETION frames for executed queued commands.
   *
   * The command drain runs on the task thread; frame encoding and TX
   * belong to the external-I/O thread (its scratch buffers, its
   * production side of the TX pipe). Executed commands cross back on
   * a pool-buffer outbox: this drain pops, emits, and releases.
   * @note Call from the external-I/O cycle (pollSockets path).
   * @note RT-DEPENDS: no lock and no allocation; per completed command a queue pop, a frame
   *       encode, enqueueTxMessage() and a BufferPool::release() (BufferPool.hpp, RT-Safety).
   */
  void drainCompletionFrames() noexcept;

  /**
   * @brief Process pending commands for all registered components.
   * @param maxPerComponent Maximum commands to process per component (0 = unlimited).
   * @return Total number of commands processed across all components.
   * @note Call from the thread that owns component dispatch only: at the start of the
   *       scheduler tick, before task execution, and in the startup flush before the first
   *       tick. The drain is the inboxes' one consumer; no other thread may pop an inbox
   *       while it can run.
   * @note RT-DEPENDS: on the components. Each command runs its component's handleCommand()
   *       here, with a response vector the handler may grow on the heap. The drain's own
   *       work per command is a pop, at most one completion push and one
   *       BufferPool::release() (BufferPool.hpp, RT-Safety). With maxPerComponent 0 an inbox
   *       is drained until it is empty, however long its producers keep it filled.
   */
  std::size_t drainCommandsToComponents(std::size_t maxPerComponent = 0) noexcept;

  /* ----------------------------- Internal Messaging ----------------------------- */

  /**
   * @brief Post internal command to a component (model-to-model messaging).
   * @param srcFullUid Source component's fullUid.
   * @param dstFullUid Target component's fullUid.
   * @param opcode Command opcode.
   * @param payload Command payload.
   * @return true if queued successfully, false if queue full or component not found.
   * @note RT-DEPENDS: a buffer pool acquire and a queue push; no lock, no allocation
   *       (BufferPool.hpp, RT-Safety).
   * @note Sets internalOrigin=1 flag to distinguish from external commands.
   * @note Implements IInternalBus interface.
   */
  bool postInternalCommand(std::uint32_t srcFullUid, std::uint32_t dstFullUid, std::uint16_t opcode,
                           apex::compat::rospan<std::uint8_t> payload) noexcept override;

  /**
   * @brief Post internal telemetry to external interface (broadcast to socket).
   * @param srcFullUid Source component's fullUid.
   * @param opcode Telemetry opcode.
   * @param payload Telemetry payload.
   * @return true if queued successfully.
   * @note RT-DEPENDS: a buffer pool acquire and a queue push; no lock, no allocation
   *       (BufferPool.hpp, RT-Safety).
   * @note Sets internalOrigin=1 flag.
   * @note Implements IInternalBus interface.
   */
  bool postInternalTelemetry(std::uint32_t srcFullUid, std::uint16_t opcode,
                             apex::compat::rospan<std::uint8_t> payload) noexcept override;

  /**
   * @brief Post command to multiple components (multicast).
   * @param srcFullUid Source component's fullUid.
   * @param dstFullUids Span of target component fullUids.
   * @param opcode Command opcode.
   * @param payload Command payload (shared read-only by all recipients).
   * @return Number of components successfully queued.
   * @note RT-DEPENDS: one buffer pool acquire and a queue push per recipient, who share the
   *       one buffer by reference count; no lock, no allocation (BufferPool.hpp, RT-Safety).
   * @note Implements IInternalBus interface.
   */
  std::size_t postMulticastCommand(std::uint32_t srcFullUid,
                                   apex::compat::rospan<std::uint32_t> dstFullUids,
                                   std::uint16_t opcode,
                                   apex::compat::rospan<std::uint8_t> payload) noexcept override;

  /**
   * @brief Post command to all registered components (broadcast).
   * @param srcFullUid Source component's fullUid.
   * @param opcode Command opcode.
   * @param payload Command payload (shared read-only by all recipients).
   * @return Number of components successfully queued.
   * @note RT-DEPENDS: as postMulticastCommand().
   * @note Excludes source component from recipients.
   * @note Implements IInternalBus interface.
   */
  std::size_t postBroadcastCommand(std::uint32_t srcFullUid, std::uint16_t opcode,
                                   apex::compat::rospan<std::uint8_t> payload) noexcept override;

protected:
  // Decode one client's inbound bytes using configured framing.
  [[nodiscard]] bool processBytesRx(std::uint8_t serverId, int client,
                                    apex::compat::rospan<std::uint8_t> rxData) override;

  // Free the receive stream of a client whose connection ended.
  void clientClosed(std::uint8_t serverId, int client) noexcept override;

  // Produce encoded bytes using configured framing.
  std::size_t processBytesTx(std::uint8_t serverId,
                             apex::compat::mutable_bytes_span outBuf) override;

private:
  /* ----------------------------- APROTO Processing ----------------------------- */

  /**
   * @brief Process a complete decoded frame as an APROTO packet.
   * @param serverId Server that received the frame.
   * @param frame Decoded frame bytes (raw APROTO packet).
   * @note Validates packet, routes commands, builds responses.
   */
  void processAprotoPacket(std::uint8_t serverId,
                           apex::compat::rospan<std::uint8_t> frame) noexcept;

  /**
   * @brief Handle system-level opcodes (0x0000-0x00FF).
   * @param serverId Server for response.
   * @param view Validated packet view.
   * @return true if handled (response queued), false if not a system opcode.
   */
  bool handleSystemOpcode(std::uint8_t serverId,
                          const protocols::aproto::PacketView& view) noexcept;

  /**
   * @brief Route command to component via Registry.
   * @param serverId Server for response.
   * @param view Validated packet view.
   * @note Looks up component by fullUid, calls handleCommand(), queues ACK/NAK.
   */
  void routeToComponent(std::uint8_t serverId, const protocols::aproto::PacketView& view) noexcept;

  /**
   * @brief Build and enqueue an APROTO ACK/NAK response.
   * @param serverId Server for response.
   * @param cmdHeader Original command header.
   * @param statusCode Response status (0=ACK, nonzero=NAK error code).
   * @param responsePayload Optional response payload data.
   * @param stage Position of this frame in the command's response
   *              lifecycle (every frame repeats the cmdSequence; the
   *              stage byte tells ground which frame it is).
   */
  void
  enqueueAckNak(std::uint8_t serverId, const protocols::aproto::AprotoHeader& cmdHeader,
                std::uint8_t statusCode, apex::compat::rospan<std::uint8_t> responsePayload = {},
                protocols::aproto::AckStage stage = protocols::aproto::AckStage::RESULT) noexcept;

  /**
   * @brief Send NAK for dropped frames if threshold reached.
   * @param serverId Server for response.
   * @note Called after framing errors. Sends NAK with dropped count in payload.
   */
  void reportDroppedFramesIfNeeded(std::uint8_t serverId) noexcept;

  /* ----------------------------- Data Members ----------------------------- */

  // Component resolver for lookup (not owned, must be set before polling).
  system_component::IComponentResolver* componentResolver_{nullptr};

  // Buffer pool for zero-copy messaging.
  BufferPool bufferPool_;

  // Per-component queue pairs for async routing.
  QueueManager queueMgr_;

  /// Executed queued commands awaiting their COMPLETION frame:
  /// producer = task-thread command drain, consumer = external I/O.
  apex::concurrency::SPSCQueue<MessageBuffer*> completionOutbox_{64};

  // Active tunables.
  ApexInterfaceTunables tunables_{};

  // Decoder limits, the same for every client (one framing is active by selection).
  apex::protocols::slip::DecodeConfig slipCfg_{};
  apex::protocols::cobs::DecodeConfig cobsCfg_{};

  // What is read of one client's stream so far: the decoder's state and the frame it is
  // decoding into. Sized to FRAME_BUFFER_MAX (not GLOBAL_BUFFER_MAX) so decoded APROTO
  // packets with large payloads (e.g. 4096-byte file chunks + 14-byte header + CRC) fit
  // without truncation.
  struct RxStream {
    bool used{false};
    int client{0};
    apex::protocols::slip::DecodeState slip{};
    apex::protocols::cobs::DecodeState cobs{};
    alignas(64) std::array<std::uint8_t, FRAME_BUFFER_MAX> frame{};
  };

  /// The stream of a client: its own, or a free one taken for it. Null when every stream
  /// is another client's.
  [[nodiscard]] RxStream* rxStreamOf(int client) noexcept;

  std::array<RxStream, RX_STREAMS_MAX> rxStreams_{};

  // Scratch for a response: its payload is put together in the first, the packet encoded
  // into the second. Neither holds a request, so a response may carry bytes of the request
  // it answers.
  alignas(64) std::array<std::uint8_t, FRAME_BUFFER_MAX> responsePayloadBuf_{};
  alignas(64) std::array<std::uint8_t, FRAME_BUFFER_MAX> responseBuf_{};

  // Dropped frame tracking for framing error reporting.
  std::uint32_t droppedFrameCount_{0};

  // Internal command sequence counter. Tasks on different workers post at once, so each
  // command takes its number in one atomic step.
  std::atomic<std::uint16_t> internalSeq_{0};

  // Telemetry frame sequence counter. A frame takes its number where it is framed, on the one
  // thread that drains the outboxes, so the numbers follow the order on the wire and cost the
  // posting tasks nothing.
  std::uint16_t telemetrySeq_{0};

  // File transfer handler for chunked file delivery over APROTO.
  FileTransferHandler fileTransfer_;

public:
  /* ----------------------------- Statistics ----------------------------- */

  /// Statistics counters for command/telemetry tracking.
  /**
   * @struct Stats
   * @brief Live counters. Each is written by whichever thread runs the
   *        path it counts -- the I/O thread for the wire and the pushed
   *        telemetry it frames, the task thread or a worker for the
   *        internal bus -- and read by GET_STATS on the task thread, by
   *        the legacy raw snapshot and by the shutdown summary. Each is
   *        a relaxed atomic: a reader takes a torn-free value per field
   *        with no ordering claimed between fields. `snapshot()` is the
   *        plain copy for the wire.
   */
  struct Stats {
    std::atomic<std::uint32_t> packetsReceived{0}; ///< Valid APROTO packets received from socket.
    std::atomic<std::uint32_t> packetsInvalid{0};  ///< Invalid packets (too small, parse error).
    std::atomic<std::uint32_t> systemCommands{0};  ///< System opcodes handled (NOOP, PING, etc.).
    std::atomic<std::uint32_t> routedCommands{0};  ///< Commands routed to components.
    std::atomic<std::uint32_t> responsesQueued{0}; ///< ACK/NAK responses queued.
    std::atomic<std::uint32_t> telemetryFrames{0}; ///< Telemetry frames transmitted to socket.
    std::atomic<std::uint32_t> framingErrors{0};   ///< Framing decode errors (SLIP/COBS).
    std::atomic<std::uint32_t> internalCommandsSent{
        0}; ///< Internal commands posted (model-to-model).
    std::atomic<std::uint32_t> internalTelemetrySent{
        0}; ///< Internal telemetry posted (model-to-external).
    std::atomic<std::uint32_t> internalCommandsFailed{
        0}; ///< Internal commands failed (queue full or not found).
    std::atomic<std::uint32_t> multicastCommandsSent{0}; ///< Multicast commands posted.
    std::atomic<std::uint32_t> broadcastCommandsSent{0}; ///< Broadcast commands posted.
    std::atomic<std::uint32_t> cmdQueueOverflows{0};     ///< Command inbox full events.
    std::atomic<std::uint32_t> completionDrops{
        0}; ///< Completion outbox full events (outcome lost).
    std::atomic<std::uint32_t> tlmQueueOverflows{0}; ///< Telemetry outbox full events.
  };

  /**
   * @struct StatsSnapshot
   * @brief Plain copy of the counters in declaration order: the wire
   *        form of the legacy raw statistics reply (15 x uint32).
   */
  struct StatsSnapshot {
    std::uint32_t packetsReceived{0};       ///< Valid APROTO packets received from socket.
    std::uint32_t packetsInvalid{0};        ///< Invalid packets (too small, parse error).
    std::uint32_t systemCommands{0};        ///< System opcodes handled (NOOP, PING, etc.).
    std::uint32_t routedCommands{0};        ///< Commands routed to components.
    std::uint32_t responsesQueued{0};       ///< ACK/NAK responses queued.
    std::uint32_t telemetryFrames{0};       ///< Telemetry frames transmitted to socket.
    std::uint32_t framingErrors{0};         ///< Framing decode errors (SLIP/COBS).
    std::uint32_t internalCommandsSent{0};  ///< Internal commands posted (model-to-model).
    std::uint32_t internalTelemetrySent{0}; ///< Internal telemetry posted (model-to-external).
    std::uint32_t internalCommandsFailed{
        0};                                 ///< Internal commands failed (queue full or not found).
    std::uint32_t multicastCommandsSent{0}; ///< Multicast commands posted.
    std::uint32_t broadcastCommandsSent{0}; ///< Broadcast commands posted.
    std::uint32_t cmdQueueOverflows{0};     ///< Command inbox full events.
    std::uint32_t completionDrops{0};       ///< Completion outbox full events (outcome lost).
    std::uint32_t tlmQueueOverflows{0};     ///< Telemetry outbox full events.
  };
  static_assert(sizeof(StatsSnapshot) == 15U * sizeof(std::uint32_t));

  /** @brief Live counters (read-only; each field loads atomically). */
  [[nodiscard]] const Stats& stats() const noexcept { return stats_; }

  /** @brief Plain copy of every counter, one relaxed load per field. */
  [[nodiscard]] StatsSnapshot statsSnapshot() const noexcept;

  /** @brief Log statistics summary. Call during shutdown. */
  void logStatsSummary() noexcept;

private:
  Stats stats_{};
};

} // namespace interface
} // namespace system_core

#endif // APEX_SYSTEM_CORE_INTERFACE_APEX_HPP
