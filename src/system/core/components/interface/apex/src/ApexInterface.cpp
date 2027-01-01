/**
 * @file ApexInterface.cpp
 * @brief Implementation of ApexInterface with protocol-agnostic internal bus.
 *
 * APROTO encoding/decoding is confined to the external boundary:
 * - RX path: processAprotoPacket() decodes, routes payload + metadata internally.
 * - TX path: drainTelemetryOutboxes() wraps payload in APROTO for the wire.
 * - Internal messaging: payload-only buffers with metadata in struct fields.
 */

#include "src/system/core/components/interface/apex/inc/ApexInterface.hpp"
#include "src/system/core/components/interface/apex/inc/ComponentQueues.hpp"
#include "src/system/core/components/interface/apex/inc/InterfaceTlm.hpp"
#include "src/system/core/infrastructure/protocols/aproto/inc/AprotoCodec.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/IComponentResolver.hpp"
#include "src/system/core/infrastructure/protocols/framing/cobs/inc/COBSFraming.hpp"
#include "src/system/core/infrastructure/protocols/framing/slip/inc/SLIPFraming.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/SystemComponentBase.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/TprmPayload.hpp"
#include "src/system/core/infrastructure/logs/inc/SystemLog.hpp"
#include "src/utilities/compatibility/inc/compat_attributes.hpp"

#include <cstring>

#include <algorithm>
#include <array>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>

namespace system_core {
namespace interface {

namespace aproto = protocols::aproto;

/* ----------------------------- ApexInterface Methods ----------------------------- */

Status ApexInterface::configure(const ApexInterfaceTunables& t) noexcept {
  tunables_ = t;

  // Log TPRM configuration.
  auto* log = componentLog();
  if (log != nullptr) {
    const char* framingStr = (t.framing == FramingType::SLIP) ? "SLIP" : "COBS";
    log->info(label(), "=== TPRM Configuration ===");
    log->info(label(), fmt::format("host={}, port={}", t.host.data(), t.port));
    log->info(label(), fmt::format("framing={}, crcEnabled={}", framingStr, t.crcEnabled));
    log->info(label(), fmt::format("cmdQueueCapacity={}, tlmQueueCapacity={}", t.cmdQueueCapacity,
                                   t.tlmQueueCapacity));
    log->info(label(), fmt::format("maxPayloadBytes={}, pollTimeoutMs={}", t.maxPayloadBytes,
                                   t.pollTimeoutMs));
    log->info(label(),
              fmt::format("droppedFrameReportThreshold={}", t.droppedFrameReportThreshold));
    log->info(label(), "==========================");
  }

  SocketConfiguration cfg{};
  cfg.maxIoBufferBytes = GLOBAL_BUFFER_MAX;

  // Single TCP endpoint with configured port.
  SocketEndpoint ep{};
  ep.transport = SocketTransport::TCP;
  ep.bindAddress = std::string(t.host.data());
  ep.port = t.port;

  cfg.endpoints.reserve(1);
  cfg.endpoints.push_back(std::move(ep));

  // Configure base (creates server).
  const Status ST = InterfaceBase::configureSockets(cfg);
  if (ST != Status::SUCCESS) {
    return ST;
  }

  // Decoder frame-size caps must accommodate the largest APROTO packet (header + payload + CRC),
  // which exceeds the I/O buffer size when file chunks use the full I/O buffer for data alone.
  const auto FRAME_CAP = static_cast<std::uint32_t>(FRAME_BUFFER_MAX);
  slipCfg_.maxFrameSize = FRAME_CAP;
  cobsCfg_.maxFrameSize = FRAME_CAP;

  return Status::SUCCESS;
}

system_component::TprmIngest
ApexInterface::loadTprm(const std::filesystem::path& tprmDir) noexcept {
  using system_component::TprmIngest;
  TprmIngest result = TprmIngest::LOADED;
  // Generate filename from fullUid (componentId << 8 | instance 0)
  // Note: Interface is always instance 0 and may load TPRM before registration
  const std::uint32_t FULL_UID = static_cast<std::uint32_t>(componentId()) << 8;
  std::filesystem::path tprmPath = tprmDir / tprmFilename(FULL_UID);

  ApexInterfaceTunables tunables{};

  if (!std::filesystem::exists(tprmPath)) {
    result = TprmIngest::DEFAULTS;
    // No TPRM file - use defaults (normal for apps that don't ship an interface TPRM)
    auto* log = componentLog();
    if (log != nullptr) {
      log->info(label(), fmt::format("No TPRM found at {}, using defaults", tprmPath.string()));
    }
  } else {
    // Present payloads verify against the v3 prelude; a rejected payload
    // leaves the defaults in place with the check's own fault code.
    using system_component::TprmPayloadCheck;
    const TprmPayloadCheck CHECK = system_component::readTprmPayload(tprmPath, FULL_UID, tunables);
    if (CHECK != TprmPayloadCheck::OK) {
      result = TprmIngest::REJECTED;
      tunables = ApexInterfaceTunables{};
      auto* log = componentLog();
      if (log != nullptr) {
        log->error(label(), system_component::toFaultCode(CHECK),
                   fmt::format("TPRM rejected ({}): {}", system_component::toString(CHECK),
                               tprmPath.string()));
      }
    }
  }

  // Configure sockets with tunables (defaults or loaded).
  const Status ST = configure(tunables);
  if (ST != Status::SUCCESS) {
    return TprmIngest::REJECTED;
  }

  // Register tunables for INSPECT readback
  registerData(data::DataCategory::TUNABLE_PARAM, "tunableParams", &tunables_,
               sizeof(ApexInterfaceTunables));

  setConfigured(true);
  return result;
}

/* ----------------------------- Frame Processing ----------------------------- */

ApexInterface::RxStream* ApexInterface::rxStreamOf(int client) noexcept {
  RxStream* free = nullptr;
  for (RxStream& stream : rxStreams_) {
    if (stream.used && stream.client == client) {
      return &stream;
    }
    if (!stream.used && free == nullptr) {
      free = &stream;
    }
  }
  if (free != nullptr) {
    free->used = true;
    free->client = client;
    free->slip = apex::protocols::slip::DecodeState{};
    free->cobs = apex::protocols::cobs::DecodeState{};
  }
  return free;
}

void ApexInterface::clientClosed(std::uint8_t /*serverId*/, int client) noexcept {
  for (RxStream& stream : rxStreams_) {
    if (stream.used && stream.client == client) {
      stream.used = false;
    }
  }
}

COMPAT_HOT
bool ApexInterface::processBytesRx(std::uint8_t serverId, int client,
                                   apex::compat::rospan<std::uint8_t> rxData) {
  const std::size_t IN_SIZE = rxData.size();
  if (COMPAT_UNLIKELY(IN_SIZE == 0U))
    return true;

  // We only have one server (serverId 0).
  if (COMPAT_UNLIKELY(serverId != 0U))
    return true;

  // The part of a frame a client has sent is that client's: another client's bytes are
  // decoded into another frame, and the part goes when its client's connection does.
  RxStream* const RX = rxStreamOf(client);
  if (COMPAT_UNLIKELY(RX == nullptr))
    return false;

  const bool USE_SLIP = (tunables_.framing == FramingType::SLIP);

  std::size_t consumed = 0U;
  while (consumed < IN_SIZE) {
    const std::size_t REMAINING = IN_SIZE - consumed;
    apex::compat::rospan<std::uint8_t> chunk(rxData.data() + consumed, REMAINING);

    if (USE_SLIP) {
      // Resume writing where previous partial decode left off. The decoder's w starts at 0
      // Each call advances the output pointer by frameLen (bytes already decoded) and
      // reduce capacity accordingly. On frame completion, frameLen gives the total size.
      const std::size_t ALREADY = RX->slip.frameLen;
      std::uint8_t* const OUT_PTR = RX->frame.data() + ALREADY;
      const std::size_t OUT_CAP = (ALREADY < FRAME_BUFFER_MAX) ? (FRAME_BUFFER_MAX - ALREADY) : 0;

      const auto R = apex::protocols::slip::decodeChunk(
          RX->slip, slipCfg_, apex::compat::bytes_span{chunk.data(), chunk.size()}, OUT_PTR,
          OUT_CAP);

      consumed += static_cast<std::size_t>(R.bytesConsumed);

      if (R.status == apex::protocols::slip::Status::NEED_MORE) {
        break;
      }
      if (COMPAT_UNLIKELY(R.status == apex::protocols::slip::Status::OUTPUT_FULL)) {
        reportDroppedFramesIfNeeded(serverId);
        continue;
      }
      if (COMPAT_UNLIKELY(R.status == apex::protocols::slip::Status::ERROR_OVERSIZE ||
                          R.status == apex::protocols::slip::Status::ERROR_MISSING_DELIMITER)) {
        reportDroppedFramesIfNeeded(serverId);
        continue;
      }
      if (R.frameCompleted) {
        // Total decoded frame size = bytes from prior calls + bytes from this call.
        const std::size_t TOTAL = ALREADY + static_cast<std::size_t>(R.bytesProduced);
        if (TOTAL > 0) {
          processAprotoPacket(serverId,
                              apex::compat::rospan<std::uint8_t>{RX->frame.data(), TOTAL});
        }
        RX->slip = apex::protocols::slip::DecodeState{};
      }
    } else { // COBS
      const std::size_t ALREADY = RX->cobs.frameLen;
      std::uint8_t* const OUT_PTR = RX->frame.data() + ALREADY;
      const std::size_t OUT_CAP = (ALREADY < FRAME_BUFFER_MAX) ? (FRAME_BUFFER_MAX - ALREADY) : 0;

      const auto R = apex::protocols::cobs::decodeChunk(
          RX->cobs, cobsCfg_, apex::compat::bytes_span{chunk.data(), chunk.size()}, OUT_PTR,
          OUT_CAP);

      consumed += static_cast<std::size_t>(R.bytesConsumed);

      if (R.status == apex::protocols::cobs::Status::NEED_MORE) {
        break;
      }
      if (COMPAT_UNLIKELY(R.status == apex::protocols::cobs::Status::OUTPUT_FULL)) {
        reportDroppedFramesIfNeeded(serverId);
        continue;
      }
      if (COMPAT_UNLIKELY(R.status == apex::protocols::cobs::Status::ERROR_OVERSIZE ||
                          R.status == apex::protocols::cobs::Status::ERROR_DECODE ||
                          R.status == apex::protocols::cobs::Status::ERROR_MISSING_DELIMITER)) {
        reportDroppedFramesIfNeeded(serverId);
        continue;
      }
      if (R.frameCompleted) {
        const std::size_t TOTAL = ALREADY + static_cast<std::size_t>(R.bytesProduced);
        if (TOTAL > 0) {
          processAprotoPacket(serverId,
                              apex::compat::rospan<std::uint8_t>{RX->frame.data(), TOTAL});
        }
        RX->cobs = apex::protocols::cobs::DecodeState{};
      }
    }
  }
  return true;
}

/* ----------------------------- TX Encoding ----------------------------- */

COMPAT_HOT
std::size_t ApexInterface::processBytesTx(std::uint8_t serverId,
                                          apex::compat::mutable_bytes_span outBuf) {
  const std::size_t CAP = outBuf.size();
  if (COMPAT_UNLIKELY(CAP == 0U))
    return 0U;

  // We only have one server (serverId 0).
  if (COMPAT_UNLIKELY(serverId != 0U))
    return 0U;

  MessageBuffer* buf = nullptr;
  if (COMPAT_UNLIKELY(!tryDequeueTxMessage(serverId, buf) || buf == nullptr || buf->length == 0)) {
    return 0U;
  }

  const bool USE_SLIP = (tunables_.framing == FramingType::SLIP);
  std::size_t produced = 0;

  if (USE_SLIP) {
    const auto R = apex::protocols::slip::encode(apex::compat::bytes_span{buf->data, buf->length},
                                                 outBuf.data(), CAP);
    produced = static_cast<std::size_t>(R.bytesProduced);
  } else {
    // COBS encode with trailing delimiter (default true adds 0x00 at end).
    const auto R = apex::protocols::cobs::encode(apex::compat::bytes_span{buf->data, buf->length},
                                                 outBuf.data(), CAP, true);
    produced = static_cast<std::size_t>(R.bytesProduced);
  }

  // Release buffer back to TX pool.
  releaseTxBuffer(buf);
  return produced;
}

/* ----------------------------- APROTO Processing ----------------------------- */

void ApexInterface::processAprotoPacket(std::uint8_t serverId,
                                        apex::compat::rospan<std::uint8_t> frame) noexcept {
  // Minimum packet size check.
  if (frame.size() < aproto::APROTO_HEADER_SIZE) {
    stats_.packetsInvalid.fetch_add(1U, std::memory_order_relaxed);
    return;
  }

  // Validate packet and create view.
  aproto::PacketView view{};
  const aproto::Status ST = aproto::createPacketView(frame, view);
  if (ST != aproto::Status::SUCCESS) {
    stats_.packetsInvalid.fetch_add(1U, std::memory_order_relaxed);
    return;
  }

  stats_.packetsReceived.fetch_add(1U, std::memory_order_relaxed);

  // Responses are ignored; only commands are processed.
  if (view.isResponse()) {
    // Make response available to app via RX pipe (telemetry passthrough).
    std::vector<std::uint8_t> msg(frame.data(), frame.data() + frame.size());
    pushRxMessage(serverId, std::move(msg));
    return;
  }

  // Try system opcodes first.
  if (handleSystemOpcode(serverId, view)) {
    stats_.systemCommands.fetch_add(1U, std::memory_order_relaxed);
    return;
  }

  // Route to component.
  stats_.routedCommands.fetch_add(1U, std::memory_order_relaxed);
  routeToComponent(serverId, view);
}

bool ApexInterface::handleSystemOpcode(std::uint8_t serverId,
                                       const aproto::PacketView& view) noexcept {
  const std::uint16_t OPCODE = view.header.opcode;

  // System opcodes are in range 0x0000-0x00FF.
  if (OPCODE > 0x00FF) {
    return false; // Not a system opcode.
  }

  switch (static_cast<aproto::SystemOpcode>(OPCODE)) {
  case aproto::SystemOpcode::NOOP:
    // Simple ACK, no payload.
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, 0);
    }
    return true;

  case aproto::SystemOpcode::PING:
    // Echo payload back.
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, 0, view.payload);
    }
    return true;

  case aproto::SystemOpcode::GET_STATUS:
    // Return interface status (could be extended with more data).
    if (view.ackRequested()) {
      std::array<std::uint8_t, 4> statusData{};
      statusData[0] = static_cast<std::uint8_t>(InterfaceBase::interfaceStatus());
      statusData[1] = componentResolver_ != nullptr ? 1 : 0; // Resolver attached.
      statusData[2] = static_cast<std::uint8_t>(tunables_.framing);
      statusData[3] = 0;
      enqueueAckNak(serverId, view.header, 0,
                    apex::compat::rospan<std::uint8_t>{statusData.data(), statusData.size()});
    }
    return true;

  case aproto::SystemOpcode::RESET:
    // The decoder of the client that sent this starts afresh after every frame, this one
    // included; another client's unfinished frame is not this command's to drop.
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, 0);
    }
    return true;

  case aproto::SystemOpcode::ACK:
  case aproto::SystemOpcode::NAK:
    // These are response opcodes - shouldn't arrive as commands.
    return true;

    /* ----------------------------- File Transfer Opcodes ----------------------------- */

  case aproto::SystemOpcode::FILE_BEGIN: {
    const std::uint8_t STATUS = fileTransfer_.handleBegin(view.payload.data(), view.payload.size());
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, STATUS);
    }
    return true;
  }

  case aproto::SystemOpcode::FILE_CHUNK: {
    const std::uint8_t STATUS = fileTransfer_.handleChunk(view.payload.data(), view.payload.size());
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, STATUS);
    }
    return true;
  }

  case aproto::SystemOpcode::FILE_END: {
    std::array<std::uint8_t, sizeof(aproto::FileEndResponse)> respData{};
    std::size_t respLen = 0;
    const std::uint8_t STATUS = fileTransfer_.handleEnd(respData.data(), respLen);
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, STATUS,
                    apex::compat::rospan<std::uint8_t>{respData.data(), respLen});
    }
    return true;
  }

  case aproto::SystemOpcode::FILE_ABORT: {
    const std::uint8_t STATUS = fileTransfer_.handleAbort();
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, STATUS);
    }
    return true;
  }

  case aproto::SystemOpcode::FILE_STATUS: {
    std::array<std::uint8_t, sizeof(aproto::FileStatusResponse)> respData{};
    std::size_t respLen = 0;
    const std::uint8_t STATUS = fileTransfer_.handleStatus(respData.data(), respLen);
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, STATUS,
                    apex::compat::rospan<std::uint8_t>{respData.data(), respLen});
    }
    return true;
  }

    /* ----------------------------- File Download Opcodes ----------------------------- */

  case aproto::SystemOpcode::FILE_GET: {
    std::array<std::uint8_t, sizeof(aproto::FileGetResponse)> respData{};
    std::size_t respLen = 0;
    const std::uint8_t STATUS =
        fileTransfer_.handleGet(view.payload.data(), view.payload.size(), respData.data(), respLen);
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, STATUS,
                    apex::compat::rospan<std::uint8_t>{respData.data(), respLen});
    }
    return true;
  }

  case aproto::SystemOpcode::FILE_READ_CHUNK: {
    // Response buffer sized to max chunk (4096) to hold the chunk data.
    std::array<std::uint8_t, 4096> respData{};
    std::size_t respLen = 0;
    const std::uint8_t STATUS = fileTransfer_.handleReadChunk(
        view.payload.data(), view.payload.size(), respData.data(), respLen);
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, STATUS,
                    apex::compat::rospan<std::uint8_t>{respData.data(), respLen});
    }
    return true;
  }

  default:
    // Opcodes 0x0080-0x00FF are base component opcodes (GET_COMMAND_COUNT,
    // GET_STATUS_INFO, etc.) handled by SystemComponentBase::handleCommand.
    // Route these to the target component instead of NAK'ing.
    if (OPCODE >= 0x0080) {
      return false; // Fall through to routeToComponent().
    }
    // Unknown system opcode below 0x0080 - NAK if requested.
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, 2); // Unknown opcode error.
    }
    return true;
  }
}

void ApexInterface::routeToComponent(std::uint8_t serverId,
                                     const aproto::PacketView& view) noexcept {
  const std::uint32_t FULL_UID = view.header.fullUid;

  // Check resolver availability.
  if (COMPAT_UNLIKELY(componentResolver_ == nullptr)) {
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, 3); // No resolver error.
    }
    return;
  }

  // Lookup component.
  auto* comp = componentResolver_->getComponent(FULL_UID);
  if (COMPAT_UNLIKELY(comp == nullptr)) {
    if (view.ackRequested()) {
      enqueueAckNak(serverId, view.header, 4); // Component not found.
    }
    return;
  }

  // Try async queue routing first (if component has allocated queues).
  ComponentQueues* queues = queueMgr_.get(FULL_UID);
  if (queues != nullptr) {
    // Allocate MessageBuffer from pool (payload only, no protocol header).
    MessageBuffer* buf = bufferPool_.acquire(view.payload.size());
    if (buf == nullptr) {
      // Pool exhausted - fall through to sync handling.
      stats_.cmdQueueOverflows.fetch_add(1U, std::memory_order_relaxed);
    } else {
      // Copy payload only into buffer; metadata in struct fields.
      if (!view.payload.empty()) {
        std::memcpy(buf->data, view.payload.data(), view.payload.size());
      }
      buf->length = view.payload.size();
      buf->fullUid = view.header.fullUid;
      buf->opcode = view.header.opcode;
      buf->sequence = view.header.sequence;
      buf->internalOrigin = false; // External command.
      buf->originServerId = serverId;
      buf->ackRequested = view.ackRequested();

      // Push pointer to component's command inbox.
      if (COMPAT_LIKELY(queues->cmdInbox.tryPush(buf))) {
        // Queued successfully - component will process in step(). An
        // interim QUEUED frame acknowledges acceptance; the outcome
        // follows as a COMPLETION frame when the drain executes it.
        if (view.ackRequested()) {
          enqueueAckNak(serverId, view.header, 0, {}, aproto::AckStage::QUEUED);
        }
        return;
      }
      // Queue full - release buffer and fall through to sync handling.
      bufferPool_.release(buf);
      stats_.cmdQueueOverflows.fetch_add(1U, std::memory_order_relaxed);
    }
  }

  // Sync fallback: Dispatch command directly.
  std::vector<std::uint8_t> response;
  const std::uint8_t STATUS = comp->handleCommand(view.header.opcode, view.payload, response);

  // Build and queue response if requested.
  if (view.ackRequested()) {
    apex::compat::rospan<std::uint8_t> respSpan{};
    if (!response.empty()) {
      respSpan = apex::compat::rospan<std::uint8_t>{response.data(), response.size()};
    }
    enqueueAckNak(serverId, view.header, STATUS, respSpan);
  }

  // Also push raw command to RX pipe for app-level visibility.
  std::vector<std::uint8_t> cmdCopy(view.raw.data(), view.raw.data() + view.raw.size());
  pushRxMessage(serverId, std::move(cmdCopy));
}

void ApexInterface::enqueueAckNak(std::uint8_t serverId, const aproto::AprotoHeader& cmdHeader,
                                  std::uint8_t statusCode,
                                  apex::compat::rospan<std::uint8_t> responsePayload,
                                  aproto::AckStage stage) noexcept {
  // Build response header.
  const bool IS_ACK = (statusCode == 0);
  const std::uint16_t RESP_OPCODE = IS_ACK ? static_cast<std::uint16_t>(aproto::SystemOpcode::ACK)
                                           : static_cast<std::uint16_t>(aproto::SystemOpcode::NAK);

  // Calculate payload size: standard AckPayload + optional response data.
  const std::size_t ACK_SIZE = aproto::APROTO_ACK_PAYLOAD_SIZE;
  const std::size_t TOTAL_PAYLOAD = ACK_SIZE + responsePayload.size();

  if (TOTAL_PAYLOAD > aproto::APROTO_MAX_PAYLOAD) {
    // Payload too large - drop response.
    return;
  }

  // Build AckPayload.
  aproto::AckPayload ack{};
  ack.cmdOpcode = cmdHeader.opcode;
  ack.cmdSequence = cmdHeader.sequence;
  ack.status = statusCode;
  ack.stage = static_cast<std::uint8_t>(stage);
  std::memset(ack.reserved, 0, sizeof(ack.reserved));

  // Assemble full payload into the response scratch (no heap allocation).
  std::memcpy(responsePayloadBuf_.data(), &ack, ACK_SIZE);
  if (!responsePayload.empty()) {
    std::memcpy(responsePayloadBuf_.data() + ACK_SIZE, responsePayload.data(),
                responsePayload.size());
  }

  // Build response header.
  aproto::AprotoHeader respHdr =
      aproto::buildHeader(cmdHeader.fullUid,  // Echo back source UID.
                          RESP_OPCODE,        // ACK or NAK.
                          cmdHeader.sequence, // Echo sequence for correlation.
                          static_cast<std::uint16_t>(TOTAL_PAYLOAD), // Payload length.
                          true,                                      // isResponse = true.
                          false,  // No ACK requested for responses.
                          false); // No CRC for simplicity.

  // Encode packet into responseBuf_ scratch.
  std::size_t bytesWritten = 0;
  const aproto::Status ST = aproto::encodePacket(
      respHdr, apex::compat::rospan<std::uint8_t>{responsePayloadBuf_.data(), TOTAL_PAYLOAD},
      apex::compat::mutable_bytes_span{responseBuf_.data(), responseBuf_.size()}, bytesWritten);

  if (ST != aproto::Status::SUCCESS || bytesWritten == 0) {
    return;
  }

  // Enqueue into pre-allocated TxFrame slot (no heap allocation).
  enqueueTxMessage(serverId, apex::compat::rospan<std::uint8_t>{responseBuf_.data(), bytesWritten});
  stats_.responsesQueued.fetch_add(1U, std::memory_order_relaxed);
}

/* ----------------------------- Queue Draining ----------------------------- */

void ApexInterface::drainTelemetryOutboxes() noexcept {
  // Server ID 0 (single TCP socket).
  constexpr std::uint8_t SERVER_ID = 0;

  queueMgr_.forEach([this](std::uint32_t /*fullUid*/, ComponentQueues& q) {
    MessageBuffer* buf = nullptr;
    // The external I/O thread is the outboxes' one consumer.
    while (q.tlmOutbox.tryPopSoleConsumer(buf)) {
      if (buf == nullptr) {
        continue;
      }

      // Wrap payload in APROTO at the external boundary.
      const aproto::AprotoHeader HDR = aproto::buildHeader(
          buf->fullUid, buf->opcode, telemetrySeq_++, static_cast<std::uint16_t>(buf->length),
          true,   // isResponse (telemetry).
          false,  // No ACK requested.
          false); // No CRC.

      std::size_t bytesWritten = 0;
      const aproto::Status ST = aproto::encodePacket(
          HDR, apex::compat::rospan<std::uint8_t>{buf->data, buf->length},
          apex::compat::mutable_bytes_span{responseBuf_.data(), responseBuf_.size()}, bytesWritten);

      if (ST == aproto::Status::SUCCESS && bytesWritten > 0) {
        enqueueTxMessage(SERVER_ID,
                         apex::compat::rospan<std::uint8_t>{responseBuf_.data(), bytesWritten});
        // One thread drains the outboxes, so this counter has one writer: a load and a store,
        // where an atomic add would be a read-modify-write that no reader needs.
        stats_.telemetryFrames.store(stats_.telemetryFrames.load(std::memory_order_relaxed) + 1U,
                                     std::memory_order_relaxed);
      }

      // Release buffer back to pool.
      bufferPool_.release(buf);
    }
  });
}

void ApexInterface::drainCompletionFrames() noexcept {
  MessageBuffer* buf = nullptr;
  while (completionOutbox_.tryPop(buf)) {
    if (buf == nullptr) {
      continue;
    }
    aproto::AprotoHeader hdr{};
    hdr.fullUid = buf->fullUid;
    hdr.opcode = buf->opcode;
    hdr.sequence = buf->sequence;
    apex::compat::rospan<std::uint8_t> respSpan{};
    if (buf->length > 0) {
      respSpan = apex::compat::rospan<std::uint8_t>{buf->data, buf->length};
    }
    enqueueAckNak(buf->originServerId, hdr, buf->status, respSpan, aproto::AckStage::COMPLETION);
    bufferPool_.release(buf);
  }
}

std::size_t ApexInterface::drainCommandsToComponents(std::size_t maxPerComponent) noexcept {
  std::size_t total = 0;

  queueMgr_.forEach([this, maxPerComponent, &total](std::uint32_t fullUid, ComponentQueues& q) {
    // Look up component via resolver.
    if (componentResolver_ == nullptr) {
      return;
    }

    auto* comp = componentResolver_->getComponent(fullUid);
    if (comp == nullptr) {
      return;
    }

    // Process commands from queue (pointer-based).
    std::size_t count = 0;
    MessageBuffer* buf = nullptr;

    // The thread that owns component dispatch is the inboxes' one consumer.
    while (q.cmdInbox.tryPopSoleConsumer(buf)) {
      if (buf == nullptr) {
        continue;
      }

      // Dispatch to component using metadata fields directly (no APROTO re-parse).
      std::vector<std::uint8_t> response;
      const std::uint8_t RESULT = comp->handleCommand(
          buf->opcode, apex::compat::rospan<std::uint8_t>{buf->data, buf->length}, response);

      // A queued external command's outcome leaves the vehicle as a
      // COMPLETION frame: same cmdSequence the QUEUED frame carried,
      // real status, response bytes in the extra. Frame encoding and
      // TX production belong to the external-I/O thread (its scratch,
      // its side of the TX pipe), so this drain -- which runs on the
      // task thread -- retains the buffer with the outcome written in
      // place and hands it across on the completion outbox instead of
      // emitting here.
      if (buf->ackRequested && !buf->internalOrigin) {
        const std::size_t COPY = std::min(response.size(), buf->capacity);
        if (COPY > 0) {
          std::memcpy(buf->data, response.data(), COPY);
        }
        buf->length = COPY;
        buf->status = RESULT;
        if (COMPAT_LIKELY(completionOutbox_.tryPush(buf))) {
          buf = nullptr; // Ownership crossed to the outbox.
        } else {
          stats_.completionDrops.fetch_add(1U, std::memory_order_relaxed);
        }
      }

      // Release buffer after processing (unless the outbox owns it).
      if (buf != nullptr) {
        bufferPool_.release(buf);
      }

      ++count;
      ++total;

      // Check limit.
      if (maxPerComponent > 0 && count >= maxPerComponent) {
        break;
      }
    }
  });

  return total;
}

/* ----------------------------- Command Handling ----------------------------- */

std::uint8_t ApexInterface::handleCommand(std::uint16_t opcode,
                                          apex::compat::rospan<std::uint8_t> payload,
                                          std::vector<std::uint8_t>& response) noexcept {
  // Interface-specific opcodes.
  if (opcode == static_cast<std::uint16_t>(InterfaceTlmOpcode::GET_STATS)) {
    // GET_STATS (0x0100) - Return packed health telemetry.
    InterfaceHealthTlm tlm{};
    const StatsSnapshot S = statsSnapshot();
    tlm.packetsReceived = S.packetsReceived;
    tlm.packetsInvalid = S.packetsInvalid;
    tlm.systemCommands = S.systemCommands;
    tlm.routedCommands = S.routedCommands;
    tlm.responsesQueued = S.responsesQueued;
    tlm.telemetryFrames = S.telemetryFrames;
    tlm.framingErrors = S.framingErrors;
    tlm.internalCommandsSent = S.internalCommandsSent;
    tlm.internalTelemetrySent = S.internalTelemetrySent;
    tlm.internalCommandsFailed = S.internalCommandsFailed;
    tlm.multicastCommandsSent = S.multicastCommandsSent;
    tlm.broadcastCommandsSent = S.broadcastCommandsSent;
    tlm.cmdQueueOverflows = S.cmdQueueOverflows;
    tlm.tlmQueueOverflows = S.tlmQueueOverflows;
    response.resize(sizeof(tlm));
    std::memcpy(response.data(), &tlm, sizeof(tlm));
    return 0; // SUCCESS
  }
  if (opcode == 0x0082) {
    // GET_INTERFACE_STATS (legacy) - Return the raw statistics structure:
    // the plain snapshot, whose layout is the counters in order.
    const StatsSnapshot S = statsSnapshot();
    response.resize(sizeof(StatsSnapshot));
    std::memcpy(response.data(), &S, sizeof(StatsSnapshot));
    return 0; // SUCCESS
  }

  // Delegate to base class for common component opcodes (0x0080-0x0081).
  return system_component::SystemComponentBase::handleCommand(opcode, payload, response);
}

/* ----------------------------- Dropped Frame Reporting ----------------------------- */

void ApexInterface::reportDroppedFramesIfNeeded(std::uint8_t serverId) noexcept {
  // Increment dropped frame counter.
  ++droppedFrameCount_;
  stats_.framingErrors.fetch_add(1U, std::memory_order_relaxed);

  // Check if threshold reached (0 = disabled).
  const std::uint16_t THRESHOLD = tunables_.droppedFrameReportThreshold;
  if (THRESHOLD == 0 || droppedFrameCount_ < THRESHOLD) {
    return;
  }

  // Build NAK with dropped frame count as payload.
  aproto::AprotoHeader nakHdr =
      aproto::buildHeader(fullUid(), // Interface fullUid.
                          static_cast<std::uint16_t>(aproto::SystemOpcode::NAK),
                          0,      // Sequence 0 for unsolicited NAK.
                          4,      // Payload = 4 bytes (dropped count).
                          true,   // isResponse.
                          false,  // No ACK requested.
                          false); // No CRC.

  // Payload: 4-byte dropped count (little-endian).
  std::array<std::uint8_t, 4> payload{};
  std::memcpy(payload.data(), &droppedFrameCount_, 4);

  // Build standard AckPayload.
  aproto::AckPayload ack{};
  ack.cmdOpcode = 0;
  ack.cmdSequence = 0;
  ack.status = NAK_STATUS_FRAMES_DROPPED;
  std::memset(ack.reserved, 0, sizeof(ack.reserved));

  // Combine AckPayload + dropped count into the response scratch (no heap allocation).
  const std::size_t ACK_SIZE = aproto::APROTO_ACK_PAYLOAD_SIZE;
  const std::size_t TOTAL_SIZE = ACK_SIZE + payload.size();
  std::memcpy(responsePayloadBuf_.data(), &ack, ACK_SIZE);
  std::memcpy(responsePayloadBuf_.data() + ACK_SIZE, payload.data(), payload.size());

  // Encode into responseBuf_ scratch and enqueue.
  std::size_t bytesWritten = 0;
  const aproto::Status ST = aproto::encodePacket(
      nakHdr, apex::compat::rospan<std::uint8_t>{responsePayloadBuf_.data(), TOTAL_SIZE},
      apex::compat::mutable_bytes_span{responseBuf_.data(), responseBuf_.size()}, bytesWritten);

  if (ST == aproto::Status::SUCCESS && bytesWritten > 0) {
    enqueueTxMessage(serverId,
                     apex::compat::rospan<std::uint8_t>{responseBuf_.data(), bytesWritten});
  }

  // Reset counter after reporting.
  droppedFrameCount_ = 0;
}

/* ----------------------------- Internal Messaging ----------------------------- */

bool ApexInterface::postInternalCommand(std::uint32_t srcFullUid, std::uint32_t dstFullUid,
                                        std::uint16_t opcode,
                                        apex::compat::rospan<std::uint8_t> payload) noexcept {
  (void)srcFullUid; // Reserved for future use (audit trail, access control).

  // Get target component's queues.
  auto* queues = queueMgr_.get(dstFullUid);
  if (queues == nullptr) {
    stats_.internalCommandsFailed.fetch_add(1U, std::memory_order_relaxed);
    return false; // Component not found.
  }

  // Allocate MessageBuffer from pool (payload only, no protocol header).
  MessageBuffer* buf = bufferPool_.acquire(payload.size());
  if (buf == nullptr) {
    stats_.internalCommandsFailed.fetch_add(1U, std::memory_order_relaxed);
    return false; // Pool exhausted.
  }

  // Setup metadata (routing info lives in struct fields, not serialized).
  buf->fullUid = dstFullUid;
  buf->opcode = opcode;
  buf->sequence = internalSeq_.fetch_add(1U, std::memory_order_relaxed);
  buf->internalOrigin = true;

  // Copy payload directly (no protocol header encoding).
  if (!payload.empty()) {
    std::memcpy(buf->data, payload.data(), payload.size());
  }
  buf->length = payload.size();

  // Push the pointer to cmdInbox: no lock, no allocation.
  const bool success = queues->cmdInbox.tryPush(buf);
  if (success) {
    stats_.internalCommandsSent.fetch_add(1U, std::memory_order_relaxed);
  } else {
    // Queue full - release buffer.
    bufferPool_.release(buf);
    stats_.internalCommandsFailed.fetch_add(1U, std::memory_order_relaxed);
    stats_.cmdQueueOverflows.fetch_add(1U, std::memory_order_relaxed);
  }
  return success;
}

bool ApexInterface::postInternalTelemetry(std::uint32_t srcFullUid, std::uint16_t opcode,
                                          apex::compat::rospan<std::uint8_t> payload) noexcept {
  // Get source component's queues (telemetry goes to outbox).
  auto* queues = queueMgr_.get(srcFullUid);
  if (queues == nullptr) {
    return false; // Component not found.
  }

  // Allocate MessageBuffer from pool (payload only, no protocol header).
  MessageBuffer* buf = bufferPool_.acquire(payload.size());
  if (buf == nullptr) {
    stats_.tlmQueueOverflows.fetch_add(1U, std::memory_order_relaxed);
    return false; // Pool exhausted.
  }

  // Setup metadata (routing info lives in struct fields, not serialized).
  buf->fullUid = srcFullUid;
  buf->opcode = opcode;
  buf->internalOrigin = true;

  // Copy payload directly (no protocol header encoding).
  if (!payload.empty()) {
    std::memcpy(buf->data, payload.data(), payload.size());
  }
  buf->length = payload.size();

  // Push the pointer to tlmOutbox: no lock, no allocation.
  const bool success = queues->tlmOutbox.tryPush(buf);
  if (success) {
    stats_.internalTelemetrySent.fetch_add(1U, std::memory_order_relaxed);
  } else {
    // Queue full - release buffer.
    bufferPool_.release(buf);
    stats_.internalCommandsFailed.fetch_add(1U, std::memory_order_relaxed);
    stats_.tlmQueueOverflows.fetch_add(1U, std::memory_order_relaxed);
  }
  return success;
}

std::size_t ApexInterface::postMulticastCommand(
    std::uint32_t srcFullUid, apex::compat::rospan<std::uint32_t> dstFullUids, std::uint16_t opcode,
    apex::compat::rospan<std::uint8_t> payload) noexcept {
  (void)srcFullUid; // Reserved for future use.

  if (dstFullUids.empty()) {
    return 0;
  }

  // Count valid recipients first.
  std::size_t validCount = 0;
  for (auto uid : dstFullUids) {
    if (queueMgr_.get(uid) != nullptr) {
      ++validCount;
    }
  }

  if (validCount == 0) {
    return 0;
  }

  // Acquire single buffer (payload only, no protocol header).
  MessageBuffer* buf = bufferPool_.acquire(payload.size());
  if (buf == nullptr) {
    stats_.internalCommandsFailed.fetch_add(1U, std::memory_order_relaxed);
    return 0; // Pool exhausted.
  }

  // Setup metadata (routing info lives in struct fields, not serialized).
  buf->fullUid = 0; // Multicast has no single target.
  buf->opcode = opcode;
  buf->sequence = internalSeq_.fetch_add(1U, std::memory_order_relaxed);
  buf->internalOrigin = true;

  // Copy payload directly (no protocol header encoding).
  if (!payload.empty()) {
    std::memcpy(buf->data, payload.data(), payload.size());
  }
  buf->length = payload.size();

  // Set refcount to number of valid recipients.
  buf->setRefCount(static_cast<std::uint32_t>(validCount));

  // Push same pointer to all recipient queues.
  std::size_t queued = 0;
  for (auto uid : dstFullUids) {
    auto* q = queueMgr_.get(uid);
    if (q != nullptr && q->cmdInbox.tryPush(buf)) {
      ++queued;
    }
  }

  // If some pushes failed, adjust refcount by releasing for each failed push.
  if (queued < validCount) {
    for (std::size_t i = 0; i < (validCount - queued); ++i) {
      bufferPool_.release(buf); // Decrements refcount.
    }
  }

  if (queued > 0) {
    stats_.multicastCommandsSent.fetch_add(1U, std::memory_order_relaxed);
    stats_.internalCommandsSent.fetch_add(static_cast<std::uint32_t>(queued),
                                          std::memory_order_relaxed);
  }
  return queued;
}

std::size_t
ApexInterface::postBroadcastCommand(std::uint32_t srcFullUid, std::uint16_t opcode,
                                    apex::compat::rospan<std::uint8_t> payload) noexcept {
  // Collect all UIDs except source (stack-based array for RT-safety).
  constexpr std::size_t MAX_BROADCAST_TARGETS = 64;
  std::array<std::uint32_t, MAX_BROADCAST_TARGETS> targets{};
  std::size_t count = 0;

  queueMgr_.forEach([&](std::uint32_t uid, ComponentQueues&) {
    if (uid != srcFullUid && count < MAX_BROADCAST_TARGETS) {
      targets[count++] = uid;
    }
  });

  if (count == 0) {
    return 0;
  }

  const std::size_t result =
      postMulticastCommand(srcFullUid, {targets.data(), count}, opcode, payload);
  if (result > 0) {
    stats_.broadcastCommandsSent.fetch_add(1U, std::memory_order_relaxed);
  }
  return result;
}

/* ----------------------------- Statistics ----------------------------- */

ApexInterface::StatsSnapshot ApexInterface::statsSnapshot() const noexcept {
  StatsSnapshot snap{};
  snap.packetsReceived = stats_.packetsReceived.load(std::memory_order_relaxed);
  snap.packetsInvalid = stats_.packetsInvalid.load(std::memory_order_relaxed);
  snap.systemCommands = stats_.systemCommands.load(std::memory_order_relaxed);
  snap.routedCommands = stats_.routedCommands.load(std::memory_order_relaxed);
  snap.responsesQueued = stats_.responsesQueued.load(std::memory_order_relaxed);
  snap.telemetryFrames = stats_.telemetryFrames.load(std::memory_order_relaxed);
  snap.framingErrors = stats_.framingErrors.load(std::memory_order_relaxed);
  snap.internalCommandsSent = stats_.internalCommandsSent.load(std::memory_order_relaxed);
  snap.internalTelemetrySent = stats_.internalTelemetrySent.load(std::memory_order_relaxed);
  snap.internalCommandsFailed = stats_.internalCommandsFailed.load(std::memory_order_relaxed);
  snap.multicastCommandsSent = stats_.multicastCommandsSent.load(std::memory_order_relaxed);
  snap.broadcastCommandsSent = stats_.broadcastCommandsSent.load(std::memory_order_relaxed);
  snap.cmdQueueOverflows = stats_.cmdQueueOverflows.load(std::memory_order_relaxed);
  snap.completionDrops = stats_.completionDrops.load(std::memory_order_relaxed);
  snap.tlmQueueOverflows = stats_.tlmQueueOverflows.load(std::memory_order_relaxed);
  return snap;
}

void ApexInterface::logStatsSummary() noexcept {
  auto* log = componentLog();
  if (log == nullptr) {
    return;
  }

  log->info(label(), "=== Interface Statistics ===");
  log->info(label(), "External Interface:");
  log->info(label(), fmt::format("  Packets received: {}",
                                 stats_.packetsReceived.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Packets invalid: {}",
                                 stats_.packetsInvalid.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  System commands: {}",
                                 stats_.systemCommands.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Routed commands: {}",
                                 stats_.routedCommands.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Responses queued: {}",
                                 stats_.responsesQueued.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Telemetry frames: {}",
                                 stats_.telemetryFrames.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Framing errors: {}",
                                 stats_.framingErrors.load(std::memory_order_relaxed)));
  log->info(label(), "Internal Bus:");
  log->info(label(), fmt::format("  Commands sent: {}",
                                 stats_.internalCommandsSent.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Telemetry sent: {}",
                                 stats_.internalTelemetrySent.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Commands failed: {}",
                                 stats_.internalCommandsFailed.load(std::memory_order_relaxed)));
  log->info(label(), "Queue Health:");
  log->info(label(), fmt::format("  Cmd queue overflows: {}",
                                 stats_.cmdQueueOverflows.load(std::memory_order_relaxed)));
  log->info(label(), fmt::format("  Tlm queue overflows: {}",
                                 stats_.tlmQueueOverflows.load(std::memory_order_relaxed)));
  if (txDropCount() > 0) {
    log->warning(label(), static_cast<std::uint8_t>(1),
                 fmt::format("  TX frames dropped at wire boundary: {}", txDropCount()));
  } else {
    log->info(label(), "  TX frames dropped at wire boundary: 0");
  }
  if (txPartialFrameCloses() > 0) {
    log->warning(
        label(), static_cast<std::uint8_t>(1),
        fmt::format("  TCP clients closed for a part-written frame: {}", txPartialFrameCloses()));
  }
  if (rxClientsRefused() > 0) {
    log->warning(
        label(), static_cast<std::uint8_t>(1),
        fmt::format("  TCP clients closed with no receive stream free: {}", rxClientsRefused()));
  }
  log->info(label(), fmt::format("  Completion drops: {}",
                                 stats_.completionDrops.load(std::memory_order_relaxed)));
  log->info(label(), "=============================");
}

} // namespace interface
} // namespace system_core
