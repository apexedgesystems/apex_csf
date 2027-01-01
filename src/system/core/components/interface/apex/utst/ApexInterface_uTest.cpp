/**
 * @file ApexInterface_uTest.cpp
 * @brief End-to-end tests for ApexInterface with APROTO over SLIP/COBS framing.
 */

#include "src/system/core/components/interface/apex/inc/ApexInterface.hpp"
#include "src/system/core/components/interface/apex/inc/InterfaceTlm.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/IComponentResolver.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/SystemComponentBase.hpp"
#include "src/system/core/components/interface/apex/inc/ApexInterfaceTunables.hpp"
#include "src/system/core/infrastructure/protocols/aproto/inc/AprotoCodec.hpp"
#include "src/system/core/infrastructure/protocols/aproto/inc/AprotoTypes.hpp"
#include "src/system/core/infrastructure/protocols/framing/cobs/inc/COBSFraming.hpp"
#include "src/system/core/infrastructure/protocols/framing/slip/inc/SLIPFraming.hpp"
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketClient.hpp"
#include "src/utilities/compatibility/inc/compat_span.hpp"
#include "src/utilities/concurrency/utst/support/Crew.hpp"

#include <cstdint>
#include <cstring>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>

using namespace std::chrono_literals;
using system_core::interface::ApexInterface;
using system_core::interface::ApexInterfaceTunables;
using system_core::interface::FramingType;
using system_core::interface::InterfaceBase;
using system_core::interface::Status;

using apex::protocols::tcp::TCP_CLIENT_SUCCESS;
using apex::protocols::tcp::TcpSocketClient;

namespace aproto = system_core::protocols::aproto;

namespace {

/* ----------------------------- Helpers ----------------------------- */

/**
 * @brief SLIP-encode a payload.
 */
std::vector<std::uint8_t> slipEncode(apex::compat::bytes_span payload) {
  std::vector<std::uint8_t> out(payload.size() * 2 + 8);
  const auto R = apex::protocols::slip::encode(payload, out.data(), out.size());
  out.resize(static_cast<std::size_t>(R.bytesProduced));
  return out;
}

/**
 * @brief COBS-encode a payload (without trailing delimiter).
 */
std::vector<std::uint8_t> cobsEncode(apex::compat::bytes_span payload) {
  std::vector<std::uint8_t> out(payload.size() + payload.size() / 254 + 4);
  const auto R = apex::protocols::cobs::encode(payload, out.data(), out.size(), false);
  out.resize(static_cast<std::size_t>(R.bytesProduced));
  return out;
}

/**
 * @brief Build an APROTO packet with optional payload.
 */
std::vector<std::uint8_t> buildAprotoPacket(std::uint32_t fullUid, std::uint16_t opcode,
                                            std::uint16_t sequence,
                                            apex::compat::rospan<std::uint8_t> payload,
                                            bool ackRequested = true) {
  aproto::AprotoHeader hdr =
      aproto::buildHeader(fullUid, opcode, sequence, static_cast<std::uint16_t>(payload.size()),
                          false, // isResponse
                          ackRequested,
                          false); // includeCrc

  std::vector<std::uint8_t> packet(aproto::APROTO_HEADER_SIZE + payload.size());
  std::size_t bytesWritten = 0;
  [[maybe_unused]] aproto::Status enc_st = aproto::encodePacket(
      hdr, payload, apex::compat::mutable_bytes_span{packet.data(), packet.size()}, bytesWritten);
  packet.resize(bytesWritten);
  return packet;
}

/**
 * @brief Read until >=1 SLIP frame completes; return the latest completed frame.
 */
bool readAndDecodeSlipFrame(TcpSocketClient& client, std::vector<std::uint8_t>& decoded,
                            int perReadTimeoutMs, std::chrono::milliseconds overallTimeout = 2s) {
  std::vector<std::uint8_t> accum;
  std::array<std::uint8_t, 2048> buf{};

  apex::protocols::slip::DecodeConfig cfg{};
  apex::protocols::slip::DecodeState st{};

  std::vector<std::uint8_t> out(4096);
  std::vector<std::uint8_t> lastFrame;
  bool got = false;

  const auto DEADLINE = std::chrono::steady_clock::now() + overallTimeout;
  while (std::chrono::steady_clock::now() < DEADLINE) {
    std::string err;
    const ssize_t NREAD = client.read(buf, perReadTimeoutMs, err);
    if (NREAD > 0) {
      accum.insert(accum.end(), buf.begin(), buf.begin() + static_cast<std::size_t>(NREAD));

      for (;;) {
        if (out.size() < accum.size() + 8)
          out.resize(accum.size() + 8);

        const auto R = apex::protocols::slip::decodeChunk(
            st, cfg, apex::compat::bytes_span{accum.data(), accum.size()}, out.data(), out.size());

        if (R.status == apex::protocols::slip::Status::OUTPUT_FULL) {
          out.resize(out.size() * 2);
          continue;
        }

        if (R.frameCompleted && R.bytesProduced > 0) {
          lastFrame.assign(out.begin(), out.begin() + R.bytesProduced);
          got = true;

          if (R.bytesConsumed > 0 && R.bytesConsumed <= accum.size()) {
            accum.erase(accum.begin(),
                        accum.begin() + static_cast<std::ptrdiff_t>(R.bytesConsumed));
          } else {
            accum.clear();
          }
          st = apex::protocols::slip::DecodeState{};
          continue;
        }

        if (R.status == apex::protocols::slip::Status::NEED_MORE)
          break;

        if (R.bytesConsumed > 0 && R.bytesConsumed <= accum.size()) {
          accum.erase(accum.begin(), accum.begin() + static_cast<std::ptrdiff_t>(R.bytesConsumed));
        } else {
          accum.clear();
        }
        st = apex::protocols::slip::DecodeState{};
        if (accum.empty())
          break;
      }

      if (got) {
        decoded.swap(lastFrame);
        return true;
      }
    }
  }
  return false;
}

/**
 * @brief Read until >=1 COBS frame (terminated by 0x00) completes; return the latest.
 */
bool readAndDecodeCobsFrame(TcpSocketClient& client, std::vector<std::uint8_t>& decoded,
                            int perReadTimeoutMs, std::chrono::milliseconds overallTimeout = 2s) {
  std::vector<std::uint8_t> accum;
  std::array<std::uint8_t, 2048> buf{};

  apex::protocols::cobs::DecodeConfig cfg{};
  apex::protocols::cobs::DecodeState st{};

  std::vector<std::uint8_t> out(4096);
  std::vector<std::uint8_t> lastFrame;
  bool got = false;

  const auto DEADLINE = std::chrono::steady_clock::now() + overallTimeout;
  while (std::chrono::steady_clock::now() < DEADLINE) {
    std::string err;
    const ssize_t NREAD = client.read(buf, perReadTimeoutMs, err);
    if (NREAD > 0) {
      accum.insert(accum.end(), buf.begin(), buf.begin() + static_cast<std::size_t>(NREAD));

      for (;;) {
        auto it = std::find(accum.begin(), accum.end(), static_cast<std::uint8_t>(0x00));
        if (it == accum.end())
          break;

        const std::size_t IN_LEN = static_cast<std::size_t>(std::distance(accum.begin(), it)) + 1;
        if (out.size() < IN_LEN + 8)
          out.resize(IN_LEN + 8);

        const auto R = apex::protocols::cobs::decodeChunk(
            st, cfg, apex::compat::bytes_span{accum.data(), IN_LEN}, out.data(), out.size());

        if (R.bytesConsumed > 0 && R.bytesConsumed <= accum.size()) {
          accum.erase(accum.begin(), accum.begin() + static_cast<std::ptrdiff_t>(R.bytesConsumed));
        } else {
          accum.clear();
        }

        if (R.status == apex::protocols::cobs::Status::OUTPUT_FULL) {
          out.resize(out.size() * 2);
          continue;
        }

        if (R.status == apex::protocols::cobs::Status::OK && R.frameCompleted &&
            R.bytesProduced > 0) {
          lastFrame.assign(out.begin(), out.begin() + R.bytesProduced);
          got = true;
        }

        st = apex::protocols::cobs::DecodeState{};
      }

      if (got) {
        decoded.swap(lastFrame);
        return true;
      }
    }
  }
  return false;
}

/**
 * @brief Validate received APROTO packet is an ACK response.
 */
bool validateAckResponse(const std::vector<std::uint8_t>& packet, std::uint16_t expectedOpcode,
                         std::uint16_t expectedSeq, std::uint8_t expectedStatus = 0,
                         aproto::AckStage expectedStage = aproto::AckStage::RESULT,
                         std::vector<std::uint8_t>* extraOut = nullptr) {
  if (packet.size() < aproto::APROTO_HEADER_SIZE + aproto::APROTO_ACK_PAYLOAD_SIZE) {
    return false;
  }

  aproto::PacketView view{};
  if (aproto::createPacketView(apex::compat::rospan<std::uint8_t>{packet.data(), packet.size()},
                               view) != aproto::Status::SUCCESS) {
    return false;
  }

  // Should be a response.
  if (!view.isResponse()) {
    return false;
  }

  // Should be ACK or NAK opcode.
  const bool IS_ACK = (view.header.opcode == static_cast<std::uint16_t>(aproto::SystemOpcode::ACK));
  const bool IS_NAK = (view.header.opcode == static_cast<std::uint16_t>(aproto::SystemOpcode::NAK));
  if (!IS_ACK && !IS_NAK) {
    return false;
  }

  // Parse AckPayload.
  if (view.payload.size() < aproto::APROTO_ACK_PAYLOAD_SIZE) {
    return false;
  }

  aproto::AckPayload ack{};
  std::memcpy(&ack, view.payload.data(), sizeof(ack));

  if (ack.cmdOpcode != expectedOpcode) {
    return false;
  }
  if (ack.cmdSequence != expectedSeq) {
    return false;
  }
  if (ack.status != expectedStatus) {
    return false;
  }
  if (ack.stage != static_cast<std::uint8_t>(expectedStage)) {
    return false;
  }
  if (extraOut != nullptr) {
    extraOut->assign(view.payload.begin() + aproto::APROTO_ACK_PAYLOAD_SIZE, view.payload.end());
  }

  return true;
}

/**
 * @brief Component double whose handleCommand echoes the payload reversed.
 */
class QueuedEchoComponent final : public system_core::system_component::SystemComponentBase {
public:
  [[nodiscard]] std::uint16_t componentId() const noexcept override { return 200; }
  [[nodiscard]] const char* componentName() const noexcept override { return "QueuedEcho"; }

protected:
  [[nodiscard]] std::uint8_t doInit() noexcept override { return 0; }

public:
  [[nodiscard]] std::uint8_t handleCommand(std::uint16_t /*opcode*/,
                                           apex::compat::rospan<std::uint8_t> payload,
                                           std::vector<std::uint8_t>& response) noexcept override {
    response.assign(payload.begin(), payload.end());
    std::reverse(response.begin(), response.end());
    calls.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  std::atomic<int> calls{0};
};

/**
 * @brief Resolver double mapping exactly one fullUid.
 */
class SingleResolver final : public system_core::system_component::IComponentResolver {
public:
  SingleResolver(std::uint32_t uid,
                 system_core::system_component::SystemComponentBase* comp) noexcept
      : uid_(uid), comp_(comp) {}
  [[nodiscard]] system_core::system_component::SystemComponentBase*
  getComponent(std::uint32_t fullUid) noexcept override {
    return fullUid == uid_ ? comp_ : nullptr;
  }
  [[nodiscard]] const system_core::system_component::SystemComponentBase*
  getComponent(std::uint32_t fullUid) const noexcept override {
    return fullUid == uid_ ? comp_ : nullptr;
  }

private:
  std::uint32_t uid_;
  system_core::system_component::SystemComponentBase* comp_;
};

/// The interface with its receive entry exposed, so a test can play the
/// external I/O thread: receiving a command frames and queues its reply.
class TwoThreadInterface : public ApexInterface {
public:
  using ApexInterface::processBytesRx;
};

} // namespace

/* ----------------------------- Tests ----------------------------- */

/** @test A queued command's outcome reaches ground: QUEUED then COMPLETION. */
TEST(ApexInterfaceTest, QueuedCommandEmitsCompletionFrame) {
  ApexInterface iface;

  ApexInterfaceTunables tun{};
  {
    std::string host = "127.0.0.1";
    std::snprintf(tun.host.data(), tun.host.size(), "%s", host.c_str());
  }
  tun.port = 6203;
  tun.framing = FramingType::SLIP;

  ASSERT_EQ(iface.configure(tun), Status::SUCCESS);

  // A routed component with an inbox: commands to it take the queued
  // path (interim QUEUED frame at accept, COMPLETION at drain).
  constexpr std::uint32_t TARGET_UID = 0x00C900;
  QueuedEchoComponent echo;
  SingleResolver resolver(TARGET_UID, &echo);
  iface.setComponentResolver(&resolver);
  ASSERT_NE(iface.allocateQueues(TARGET_UID), nullptr);
  iface.freezeQueues();

  std::atomic_bool run{true};
  std::atomic<std::size_t> drained{0};
  std::thread poller([&]() {
    while (run.load(std::memory_order_relaxed)) {
      iface.drainCompletionFrames(); // EXT_IO side of the completion hand-off.
      iface.pollSockets(25);
      iface.drainTelemetryOutboxes();
      drained.fetch_add(iface.drainCommandsToComponents(), std::memory_order_relaxed);
      std::this_thread::sleep_for(1ms);
    }
  });

  std::this_thread::sleep_for(100ms);

  TcpSocketClient cli("127.0.0.1", std::to_string(tun.port));
  std::string err;
  ASSERT_EQ(cli.init(1000, err), TCP_CLIENT_SUCCESS) << err;

  // Component-range opcode: below 0x0080 the router treats commands as
  // (unknown) system opcodes and NAKs without touching the resolver.
  const std::uint16_t OPCODE = 0x0642;
  const std::uint16_t SEQ = 77;
  const std::array<std::uint8_t, 4> PAYLOAD{0x01, 0x02, 0x03, 0x04};
  auto packet = buildAprotoPacket(
      TARGET_UID, OPCODE, SEQ, apex::compat::rospan<std::uint8_t>{PAYLOAD.data(), PAYLOAD.size()});

  auto enc = slipEncode(apex::compat::bytes_span{packet.data(), packet.size()});
  std::string writeErr;
  const ssize_t NWRITE =
      cli.write(apex::compat::bytes_span{enc.data(), enc.size()}, 1000, writeErr);
  ASSERT_EQ(NWRITE, static_cast<ssize_t>(enc.size())) << writeErr;

  // Frame 1: interim QUEUED acknowledgment (status 0, empty extra).
  std::vector<std::uint8_t> frame;
  ASSERT_TRUE(readAndDecodeSlipFrame(cli, frame, 500)) << "QUEUED frame timeout";
  EXPECT_TRUE(validateAckResponse(frame, OPCODE, SEQ, 0, aproto::AckStage::QUEUED))
      << "first frame must be the QUEUED interim ack";

  // Frame 2: deferred COMPLETION with the component's response bytes.
  std::vector<std::uint8_t> extra;
  const bool GOT_COMPLETION = readAndDecodeSlipFrame(cli, frame, 500);
  const int HANDLER_CALLS = echo.calls.load(std::memory_order_relaxed);
  if (!GOT_COMPLETION) {
    run = false;
    poller.join();
    FAIL() << "COMPLETION timeout (handler calls: " << HANDLER_CALLS
           << ", drained: " << drained.load() << ")";
  }
  EXPECT_TRUE(validateAckResponse(frame, OPCODE, SEQ, 0, aproto::AckStage::COMPLETION, &extra))
      << "second frame must be the COMPLETION result";
  const std::vector<std::uint8_t> REVERSED{0x04, 0x03, 0x02, 0x01};
  EXPECT_EQ(extra, REVERSED) << "completion extra must carry the handler's response";

  run = false;
  poller.join();
  EXPECT_EQ(iface.shutdown(), Status::SUCCESS);
}

/** @test APROTO NOOP command over SLIP returns ACK with correct correlation. */
TEST(ApexInterfaceTest, AprotoNoopOverSlip) {
  ApexInterface iface;

  ApexInterfaceTunables tun{};
  {
    std::string host = "127.0.0.1";
    std::snprintf(tun.host.data(), tun.host.size(), "%s", host.c_str());
  }
  tun.port = 6200;
  tun.framing = FramingType::SLIP;

  ASSERT_EQ(iface.configure(tun), Status::SUCCESS);

  std::atomic_bool run{true};
  std::thread poller([&]() {
    while (run.load(std::memory_order_relaxed)) {
      iface.pollSockets(25);
      // Process queued commands (tick-synchronized in real system).
      iface.drainTelemetryOutboxes();
      iface.drainCommandsToComponents();
      std::this_thread::sleep_for(1ms);
    }
  });

  std::this_thread::sleep_for(100ms);

  TcpSocketClient cli("127.0.0.1", std::to_string(tun.port));
  std::string err;
  ASSERT_EQ(cli.init(1000, err), TCP_CLIENT_SUCCESS) << err;

  // Build APROTO NOOP command (addressed to interface fullUid=0x0400).
  const std::uint16_t OPCODE = static_cast<std::uint16_t>(aproto::SystemOpcode::NOOP);
  const std::uint16_t SEQ = 42;
  const std::uint32_t IFACE_UID = iface.fullUid();
  auto packet = buildAprotoPacket(IFACE_UID, OPCODE, SEQ, {});

  // SLIP-encode and send.
  auto enc = slipEncode(apex::compat::bytes_span{packet.data(), packet.size()});
  std::string writeErr;
  const ssize_t NWRITE =
      cli.write(apex::compat::bytes_span{enc.data(), enc.size()}, 1000, writeErr);
  ASSERT_EQ(NWRITE, static_cast<ssize_t>(enc.size())) << writeErr;

  // Read and validate ACK response.
  std::vector<std::uint8_t> response;
  ASSERT_TRUE(readAndDecodeSlipFrame(cli, response, 500)) << "ACK timeout";
  EXPECT_TRUE(validateAckResponse(response, OPCODE, SEQ, 0)) << "Invalid ACK";

  // Stop and join the poller before shutdown, so shutdown() does not race the
  // in-flight pollSockets()/tryDequeueTxMessage() on the TX SPSC queue.
  run = false;
  poller.join();
  auto shutStatus = iface.shutdown();
  EXPECT_EQ(shutStatus, Status::SUCCESS);
}

/** @test APROTO PING command over SLIP echoes payload back. */
TEST(ApexInterfaceTest, AprotoPingOverSlip) {
  ApexInterface iface;

  ApexInterfaceTunables tun{};
  {
    std::string host = "127.0.0.1";
    std::snprintf(tun.host.data(), tun.host.size(), "%s", host.c_str());
  }
  tun.port = 6210;
  tun.framing = FramingType::SLIP;

  ASSERT_EQ(iface.configure(tun), Status::SUCCESS);

  std::atomic_bool run{true};
  std::thread poller([&]() {
    while (run.load(std::memory_order_relaxed)) {
      iface.pollSockets(25);
      // Process queued commands (tick-synchronized in real system).
      iface.drainTelemetryOutboxes();
      iface.drainCommandsToComponents();
      std::this_thread::sleep_for(1ms);
    }
  });

  std::this_thread::sleep_for(100ms);

  TcpSocketClient cli("127.0.0.1", std::to_string(tun.port));
  std::string err;
  ASSERT_EQ(cli.init(1000, err), TCP_CLIENT_SUCCESS) << err;

  // Build APROTO PING command with payload (addressed to interface fullUid=0x0400).
  const std::uint16_t OPCODE = static_cast<std::uint16_t>(aproto::SystemOpcode::PING);
  const std::uint16_t SEQ = 100;
  const std::uint32_t IFACE_UID = iface.fullUid();
  std::vector<std::uint8_t> pingPayload = {0xDE, 0xAD, 0xBE, 0xEF};
  auto packet =
      buildAprotoPacket(IFACE_UID, OPCODE, SEQ,
                        apex::compat::rospan<std::uint8_t>{pingPayload.data(), pingPayload.size()});

  // SLIP-encode and send.
  auto enc = slipEncode(apex::compat::bytes_span{packet.data(), packet.size()});
  std::string writeErr;
  const ssize_t NWRITE =
      cli.write(apex::compat::bytes_span{enc.data(), enc.size()}, 1000, writeErr);
  ASSERT_EQ(NWRITE, static_cast<ssize_t>(enc.size())) << writeErr;

  // Read response.
  std::vector<std::uint8_t> response;
  ASSERT_TRUE(readAndDecodeSlipFrame(cli, response, 500)) << "PING response timeout";

  // Validate it's an ACK.
  ASSERT_GE(response.size(), aproto::APROTO_HEADER_SIZE + aproto::APROTO_ACK_PAYLOAD_SIZE);
  aproto::PacketView view{};
  ASSERT_EQ(aproto::createPacketView(
                apex::compat::rospan<std::uint8_t>{response.data(), response.size()}, view),
            aproto::Status::SUCCESS);
  EXPECT_TRUE(view.isResponse());
  EXPECT_EQ(view.header.opcode, static_cast<std::uint16_t>(aproto::SystemOpcode::ACK));

  // Check that echoed payload follows AckPayload.
  ASSERT_GE(view.payload.size(), aproto::APROTO_ACK_PAYLOAD_SIZE + pingPayload.size());
  std::vector<std::uint8_t> echoedPayload(view.payload.data() + aproto::APROTO_ACK_PAYLOAD_SIZE,
                                          view.payload.data() + aproto::APROTO_ACK_PAYLOAD_SIZE +
                                              pingPayload.size());
  EXPECT_EQ(echoedPayload, pingPayload);

  // Stop and join the poller before shutdown, so shutdown() does not race the
  // in-flight pollSockets()/tryDequeueTxMessage() on the TX SPSC queue.
  run = false;
  poller.join();
  auto shutStatus = iface.shutdown();
  EXPECT_EQ(shutStatus, Status::SUCCESS);
}

/** @test APROTO NOOP command over COBS returns ACK.
 *  @note Disabled - COBS framing has issues with TX callback timing.
 */
TEST(ApexInterfaceTest, DISABLED_AprotoNoopOverCobs) {
  ApexInterface iface;

  ApexInterfaceTunables tun{};
  {
    std::string host = "127.0.0.1";
    std::snprintf(tun.host.data(), tun.host.size(), "%s", host.c_str());
  }
  tun.port = 6220;
  tun.framing = FramingType::COBS;

  ASSERT_EQ(iface.configure(tun), Status::SUCCESS);

  std::atomic_bool run{true};
  std::thread poller([&]() {
    while (run.load(std::memory_order_relaxed)) {
      iface.pollSockets(25);
      std::this_thread::sleep_for(1ms);
    }
  });

  std::this_thread::sleep_for(150ms);

  TcpSocketClient cli("127.0.0.1", std::to_string(tun.port));
  std::string err;
  ASSERT_EQ(cli.init(1000, err), TCP_CLIENT_SUCCESS) << err;

  // Build APROTO NOOP command.
  const std::uint16_t OPCODE = static_cast<std::uint16_t>(aproto::SystemOpcode::NOOP);
  const std::uint16_t SEQ = 77;
  auto packet = buildAprotoPacket(0, OPCODE, SEQ, {});

  // COBS-encode with delimiter.
  auto enc = cobsEncode(apex::compat::bytes_span{packet.data(), packet.size()});
  enc.push_back(0x00);

  std::string writeErr;
  const ssize_t NWRITE =
      cli.write(apex::compat::bytes_span{enc.data(), enc.size()}, 1000, writeErr);
  ASSERT_EQ(NWRITE, static_cast<ssize_t>(enc.size())) << writeErr;

  // Give server time to process and respond.
  std::this_thread::sleep_for(50ms);

  // Read and validate ACK response.
  std::vector<std::uint8_t> response;
  ASSERT_TRUE(readAndDecodeCobsFrame(cli, response, 500, 3s)) << "ACK timeout";
  EXPECT_TRUE(validateAckResponse(response, OPCODE, SEQ, 0)) << "Invalid ACK";

  // Stop and join the poller before shutdown, so shutdown() does not race the
  // in-flight pollSockets()/tryDequeueTxMessage() on the TX SPSC queue.
  run = false;
  poller.join();
  auto shutStatus = iface.shutdown();
  EXPECT_EQ(shutStatus, Status::SUCCESS);
}

/** @test Command to unknown component returns NAK with component-not-found status. */
TEST(ApexInterfaceTest, AprotoUnknownComponentNak) {
  ApexInterface iface;

  ApexInterfaceTunables tun{};
  {
    std::string host = "127.0.0.1";
    std::snprintf(tun.host.data(), tun.host.size(), "%s", host.c_str());
  }
  tun.port = 6230;
  tun.framing = FramingType::SLIP;

  ASSERT_EQ(iface.configure(tun), Status::SUCCESS);
  // Note: No registry set, so component routing will fail.

  std::atomic_bool run{true};
  std::thread poller([&]() {
    while (run.load(std::memory_order_relaxed)) {
      iface.pollSockets(25);
      std::this_thread::sleep_for(1ms);
    }
  });

  std::this_thread::sleep_for(100ms);

  TcpSocketClient cli("127.0.0.1", std::to_string(tun.port));
  std::string err;
  ASSERT_EQ(cli.init(1000, err), TCP_CLIENT_SUCCESS) << err;

  // Build APROTO command to a component (opcode > 0xFF routes to component).
  const std::uint32_t UNKNOWN_UID = 0x12345600;
  const std::uint16_t COMP_OPCODE = 0x0100; // Component-level opcode.
  const std::uint16_t SEQ = 99;
  auto packet = buildAprotoPacket(UNKNOWN_UID, COMP_OPCODE, SEQ, {});

  // SLIP-encode and send.
  auto enc = slipEncode(apex::compat::bytes_span{packet.data(), packet.size()});
  std::string writeErr;
  const ssize_t NWRITE =
      cli.write(apex::compat::bytes_span{enc.data(), enc.size()}, 1000, writeErr);
  ASSERT_EQ(NWRITE, static_cast<ssize_t>(enc.size())) << writeErr;

  // Read response - should be NAK with status 3 (no registry).
  std::vector<std::uint8_t> response;
  ASSERT_TRUE(readAndDecodeSlipFrame(cli, response, 200)) << "NAK timeout";
  EXPECT_TRUE(validateAckResponse(response, COMP_OPCODE, SEQ, 3)) << "Expected NAK with status 3";

  // Stop and join the poller before shutdown, so shutdown() does not race the
  // in-flight pollSockets()/tryDequeueTxMessage() on the TX SPSC queue.
  run = false;
  poller.join();
  auto shutStatus = iface.shutdown();
  EXPECT_EQ(shutStatus, Status::SUCCESS);
}

/** @test TX-boundary drops are counted, never silent: with no flush
 * running, enqueues beyond the pipe/pool capacity must increment
 * txDropCount() by exactly the overflow, and frames up to capacity
 * must never count as dropped. */
TEST(ApexInterfaceTest, TxBoundaryDropsAreCounted) {
  ApexInterface iface;

  ApexInterfaceTunables tun{};
  {
    std::string host = "127.0.0.1";
    std::snprintf(tun.host.data(), tun.host.size(), "%s", host.c_str());
  }
  tun.port = 6205;
  tun.framing = FramingType::SLIP;

  ASSERT_EQ(iface.configure(tun), Status::SUCCESS);

  constexpr std::uint32_t SRC_UID = 0x00CA00;
  ASSERT_NE(iface.allocateQueues(SRC_UID), nullptr);
  iface.freezeQueues();

  const std::size_t PIPE_CAP = iface.ioConfig().pipeCapacityMessages;
  constexpr std::size_t OUTBOX_BATCH = 64; // tlmQueueCapacity default
  constexpr std::size_t OVERFLOW_FRAMES = 64;
  ASSERT_EQ(PIPE_CAP % OUTBOX_BATCH, 0U) << "test assumes whole batches";

  const std::array<std::uint8_t, 16> PAYLOAD{};

  // Fill exactly to capacity: every frame must be accepted and none
  // may count as dropped.
  for (std::size_t sent = 0; sent < PIPE_CAP; sent += OUTBOX_BATCH) {
    for (std::size_t i = 0; i < OUTBOX_BATCH; ++i) {
      ASSERT_TRUE(iface.postInternalTelemetry(SRC_UID, static_cast<std::uint16_t>(0x0350),
                                              {PAYLOAD.data(), PAYLOAD.size()}));
    }
    iface.drainTelemetryOutboxes();
  }
  EXPECT_EQ(iface.txDropCount(), 0U) << "no drop may be counted below capacity";

  // Overflow: with nothing flushing, every additional frame must be
  // dropped AND counted (pool exhausted or pipe full -- both sites
  // feed the same counter).
  for (std::size_t i = 0; i < OVERFLOW_FRAMES; ++i) {
    ASSERT_TRUE(iface.postInternalTelemetry(SRC_UID, static_cast<std::uint16_t>(0x0350),
                                            {PAYLOAD.data(), PAYLOAD.size()}));
  }
  iface.drainTelemetryOutboxes();
  EXPECT_EQ(iface.txDropCount(), OVERFLOW_FRAMES)
      << "every frame past capacity must be counted at the TX boundary";

  EXPECT_EQ(iface.shutdown(), Status::SUCCESS);
}

/* ----------------------------- What A Client Receives ----------------------------- */

namespace {

/// What chosen calls of send() in this process do, for the cases that need a client's socket
/// to fall short at a chosen frame. The kernel decides that by its own buffers; this decides
/// it by the call's number, counted from 1 at arm().
struct SendFault {
  enum class Kind : std::uint8_t {
    NONE,   ///< Every send goes to the kernel as it is.
    REFUSE, ///< The socket takes nothing: the call would block.
    PART,   ///< The socket takes the first half.
    FAIL    ///< The send fails.
  };

  static void arm(Kind what, long firstCall, long lastCall) noexcept {
    kind = what;
    first = firstCall;
    last = lastCall;
    calls = 0;
  }

  static inline std::atomic<Kind> kind{Kind::NONE};
  static inline std::atomic<long> first{0};
  static inline std::atomic<long> last{0};
  static inline std::atomic<long> calls{0};
};

/// An interface with one SLIP server on loopback and a source that posts telemetry: the
/// transmit path as the executive runs it, for the cases that watch what a client receives.
struct TelemetryToClients {
  static constexpr std::uint32_t SRC_UID = 0x00CB00;
  static constexpr std::size_t TICK_FRAMES = 32;

  explicit TelemetryToClients(std::uint16_t port) {
    payload.fill(0x55);
    std::snprintf(tun.host.data(), tun.host.size(), "127.0.0.1");
    tun.port = port;
    tun.framing = FramingType::SLIP;
  }

  /// Configures the interface and connects `count` clients to it.
  [[nodiscard]] bool start(std::size_t count) {
    if (iface.configure(tun) != Status::SUCCESS || iface.allocateQueues(SRC_UID) == nullptr) {
      return false;
    }
    iface.freezeQueues();
    for (std::size_t i = 0; i < count; ++i) {
      clients.push_back(std::make_unique<TcpSocketClient>("127.0.0.1", std::to_string(tun.port)));
      std::string err;
      if (clients.back()->init(1000, err) != TCP_CLIENT_SUCCESS) {
        return false;
      }
    }
    for (int i = 0; i < 20; ++i) {
      iface.pollSockets(5); // Let the server accept.
    }
    return true;
  }

  /// Posts `frames` and moves them from the outboxes to the transmit pipe, without a flush.
  void post(std::size_t frames) {
    for (std::size_t i = 0; i < frames; ++i) {
      if (iface.postInternalTelemetry(SRC_UID, static_cast<std::uint16_t>(0x0350),
                                      {payload.data(), payload.size()})) {
        ++offered;
      }
    }
    iface.drainTelemetryOutboxes();
  }

  /// One telemetry tick: post, drain the outboxes, flush to the sockets.
  void tick() {
    post(TICK_FRAMES);
    iface.pollSockets(0);
  }

  /// Appends to `stream` all a client receives until nothing arrives for 200 ms.
  /// @return True if the client read to the end of its stream: the server closed it.
  bool receive(std::size_t client, std::vector<std::uint8_t>& stream, std::size_t mostBytes) {
    std::vector<std::uint8_t> sink(std::size_t{1} << 16);
    const std::size_t START = stream.size();
    while (stream.size() - START < mostBytes) {
      std::string err;
      const ssize_t READ = clients[client]->read(
          apex::compat::mutable_bytes_span{sink.data(), sink.size()}, 200, err);
      if (READ <= 0) {
        return READ == 0 && err.empty(); // Nothing and no timeout: the end of the stream.
      }
      stream.insert(stream.end(), sink.begin(), sink.begin() + READ);
    }
    return false;
  }

  ApexInterface iface;
  ApexInterfaceTunables tun{};
  std::array<std::uint8_t, 512> payload{};
  std::vector<std::unique_ptr<TcpSocketClient>> clients;
  std::uint64_t offered{0};
};

/// What a client received, walked delimiter to delimiter. A whole frame is the bytes between
/// two delimiters; every frame of these cases carries the same payload, so the same count of
/// bytes once the escapes are undone. Fewer between two delimiters is a part of a frame with
/// more of the stream behind it, which a receiver reads as one frame.
struct ReceivedStream {
  explicit ReceivedStream(const std::vector<std::uint8_t>& stream) {
    std::size_t wholeBytes = 0;
    for (const std::uint8_t BYTE : stream) {
      if (BYTE != apex::protocols::slip::END) {
        unfinishedBytes += (BYTE == apex::protocols::slip::ESC) ? 0U : 1U;
        continue;
      }
      if (unfinishedBytes != 0U) {
        wholeBytes = (wholeBytes == 0U) ? unfinishedBytes : wholeBytes; // The first is whole.
        (unfinishedBytes == wholeBytes) ? ++wholeFrames : ++partsFollowed;
      }
      unfinishedBytes = 0;
    }
  }

  std::size_t wholeFrames{0};     ///< Frames that arrived whole.
  std::size_t partsFollowed{0};   ///< Parts of a frame with a delimiter behind them.
  std::size_t unfinishedBytes{0}; ///< Bytes after the last delimiter: a part the stream ends in.
};

} // namespace

/// Every send() of this process, the servers' among them: the kernel's, unless SendFault has
/// armed this call.
extern "C" ssize_t send(int fd, const void* buf, size_t len, int flags) {
  const long CALL = SendFault::calls.fetch_add(1) + 1;
  if (CALL >= SendFault::first.load() && CALL <= SendFault::last.load()) {
    switch (SendFault::kind.load()) {
    case SendFault::Kind::REFUSE:
      errno = EAGAIN;
      return -1;
    case SendFault::Kind::FAIL:
      errno = EPIPE;
      return -1;
    case SendFault::Kind::PART:
      len /= 2;
      break;
    case SendFault::Kind::NONE:
      break;
    }
  }
  return static_cast<ssize_t>(::syscall(SYS_sendto, fd, buf, len, flags, nullptr, 0));
}

/** @test A frame a client's socket takes none of is counted and lost to that client whole: the
 * client stays, and what it receives before and after is whole frames. */
TEST(ApexInterfaceTest, FrameAClientsSocketRefusesIsCountedAndTheClientStays) {
  TelemetryToClients net(6206);
  ASSERT_TRUE(net.start(1));

  // One client, so one send for each frame: the tick's frames 5, 6 and 7 are refused.
  SendFault::arm(SendFault::Kind::REFUSE, 5, 7);
  net.tick();
  SendFault::arm(SendFault::Kind::NONE, 0, 0);
  net.tick();
  ASSERT_EQ(net.offered, 2 * TelemetryToClients::TICK_FRAMES);
  EXPECT_EQ(net.iface.txDropCount(), 3U);
  EXPECT_EQ(net.iface.txPartialFrameCloses(), 0U);

  std::vector<std::uint8_t> stream;
  EXPECT_FALSE(net.receive(0, stream, SIZE_MAX)) << "the client was closed";
  const ReceivedStream GOT(stream);
  EXPECT_EQ(GOT.wholeFrames, net.offered - 3U);
  EXPECT_EQ(GOT.partsFollowed, 0U);
  EXPECT_EQ(GOT.unfinishedBytes, 0U);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/** @test A client whose socket takes part of a frame is closed there: its stream ends in that
 * part with no frame behind it, it counts as one drop, and the other client receives every
 * frame. */
TEST(ApexInterfaceTest, ClientWhoseSocketTookPartOfAFrameIsClosedAtThatFrame) {
  TelemetryToClients net(6207);
  ASSERT_TRUE(net.start(2));

  // Two clients, so two sends for each frame: the ninth is the tick's frame 5 to one of them.
  SendFault::arm(SendFault::Kind::PART, 9, 9);
  net.tick();
  SendFault::arm(SendFault::Kind::NONE, 0, 0);
  net.tick();
  ASSERT_EQ(net.offered, 2 * TelemetryToClients::TICK_FRAMES);
  EXPECT_EQ(net.iface.txDropCount(), 1U);
  EXPECT_EQ(net.iface.txPartialFrameCloses(), 1U);

  std::size_t closedClients = 0;
  for (std::size_t client = 0; client < 2; ++client) {
    std::vector<std::uint8_t> stream;
    const bool ENDED = net.receive(client, stream, SIZE_MAX);
    const ReceivedStream GOT(stream);
    EXPECT_EQ(GOT.partsFollowed, 0U) << "client " << client;
    if (ENDED) {
      ++closedClients;
      EXPECT_EQ(GOT.wholeFrames, 4U);
      EXPECT_GT(GOT.unfinishedBytes, 0U);
    } else {
      EXPECT_EQ(GOT.wholeFrames, net.offered);
      EXPECT_EQ(GOT.unfinishedBytes, 0U);
    }
  }
  EXPECT_EQ(closedClients, 1U);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/** @test A send that fails is counted and its client is left to the server's event loop, which
 * closes a connection that is broken: the flush closes nothing for it. */
TEST(ApexInterfaceTest, FrameWhoseSendFailsIsCountedAndTheFlushClosesNothing) {
  TelemetryToClients net(6210);
  ASSERT_TRUE(net.start(1));

  SendFault::arm(SendFault::Kind::FAIL, 5, 5);
  net.tick();
  SendFault::arm(SendFault::Kind::NONE, 0, 0);
  net.tick();
  EXPECT_EQ(net.iface.txDropCount(), 1U);
  EXPECT_EQ(net.iface.txPartialFrameCloses(), 0U);

  std::vector<std::uint8_t> stream;
  EXPECT_FALSE(net.receive(0, stream, SIZE_MAX)) << "the client was closed";
  const ReceivedStream GOT(stream);
  EXPECT_EQ(GOT.wholeFrames, net.offered - 1U);
  EXPECT_EQ(GOT.partsFollowed, 0U);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/** @test The same with the kernel deciding. A client falls behind until its socket takes less
 * than a frame, then reads, and the telemetry goes on: nowhere in what the client received
 * does a frame follow a part of one. A socket that took part of a frame closed the client; one
 * that only ever refused whole frames left it connected. */
TEST(ApexInterfaceTest, NoFrameFollowsAPartOfOneInAClientsStream) {
  TelemetryToClients net(6211);
  ASSERT_TRUE(net.start(1));

  constexpr std::uint64_t MOST_FRAMES = 400'000; // 200 MB: far past what loopback buffers hold.
  while (net.iface.txDropCount() == 0U && net.offered < MOST_FRAMES) {
    net.tick();
  }
  ASSERT_GT(net.iface.txDropCount(), 0U);
  EXPECT_EQ(net.iface.stats().tlmQueueOverflows.load(), 0U);

  // The client makes room, and 64 more ticks are sent into it.
  std::vector<std::uint8_t> stream;
  bool ended = net.receive(0, stream, std::size_t{4} << 20);
  for (int i = 0; i < 64; ++i) {
    net.tick();
  }
  ended = net.receive(0, stream, SIZE_MAX) || ended;

  const ReceivedStream GOT(stream);
  EXPECT_GT(GOT.wholeFrames, 0U);
  EXPECT_EQ(GOT.partsFollowed, 0U) << "of " << GOT.wholeFrames << " whole frames";
  if (net.iface.txPartialFrameCloses() == 0U) {
    EXPECT_FALSE(ended);
    EXPECT_EQ(GOT.unfinishedBytes, 0U);
  } else {
    EXPECT_EQ(net.iface.txPartialFrameCloses(), 1U);
    EXPECT_TRUE(ended) << "the client was closed and did not read to the end of its stream";
  }
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/** @test A frame waiting to be sent when one client sends something reaches every client: the
 * event of one client's bytes arriving is no reason to send the waiting frames to it alone. */
TEST(ApexInterfaceTest, AFrameWaitingWhenOneClientSendsReachesEveryClient) {
  TelemetryToClients net(6208);
  ASSERT_TRUE(net.start(2));

  // Eight frames wait in the transmit pipe, and the first client's bytes wait at the server.
  constexpr std::size_t WAITING = 8;
  net.post(WAITING);
  ASSERT_EQ(net.offered, WAITING);
  const std::array<std::uint8_t, 1> EMPTY_FRAME{apex::protocols::slip::END};
  ASSERT_EQ(
      net.clients[0]->write(apex::compat::bytes_span(EMPTY_FRAME.data(), EMPTY_FRAME.size()), 100),
      1);
  std::this_thread::sleep_for(50ms);
  net.iface.pollSockets(50);

  for (std::size_t client = 0; client < 2; ++client) {
    std::vector<std::uint8_t> stream;
    EXPECT_FALSE(net.receive(client, stream, SIZE_MAX));
    EXPECT_EQ(ReceivedStream(stream).wholeFrames, WAITING) << "client " << client;
  }
  EXPECT_EQ(net.iface.txDropCount(), 0U);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/** @test A poll of one server sends what waits for its clients, as a poll of all of them does. */
TEST(ApexInterfaceTest, PollOfOneServerSendsWhatWaits) {
  TelemetryToClients net(6209);
  ASSERT_TRUE(net.start(1));

  constexpr std::size_t WAITING = 8;
  net.post(WAITING);
  ASSERT_EQ(net.offered, WAITING);
  net.iface.pollSocket(0, 0);

  std::vector<std::uint8_t> stream;
  EXPECT_FALSE(net.receive(0, stream, SIZE_MAX));
  EXPECT_EQ(ReceivedStream(stream).wholeFrames, WAITING);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/* ----------------------------- Receive, One Stream A Client ----------------------------- */

namespace {

/// A response a client received: which command it answers and with what.
struct Answer {
  bool ack{false};
  std::uint16_t cmdOpcode{0};
  std::uint16_t cmdSequence{0};
  std::vector<std::uint8_t> extra; ///< What follows the ACK payload: a PING's echo.

  friend bool operator==(const Answer& a, const Answer& b) {
    return a.ack == b.ack && a.cmdOpcode == b.cmdOpcode && a.cmdSequence == b.cmdSequence &&
           a.extra == b.extra;
  }
  friend std::ostream& operator<<(std::ostream& os, const Answer& a) {
    return os << (a.ack ? "ACK" : "NAK") << " opcode " << a.cmdOpcode << " seq " << a.cmdSequence
              << " extra " << a.extra.size();
  }
};

/// An interface with one server and clients that send it commands a part at a time. Nothing
/// runs between two steps of a test but what the test calls.
struct CommandsFromClients {
  static constexpr std::uint16_t PING = static_cast<std::uint16_t>(aproto::SystemOpcode::PING);
  static constexpr std::uint16_t NOOP = static_cast<std::uint16_t>(aproto::SystemOpcode::NOOP);

  CommandsFromClients(std::uint16_t port, FramingType framing) {
    std::snprintf(tun.host.data(), tun.host.size(), "127.0.0.1");
    tun.port = port;
    tun.framing = framing;
  }

  /// Polls the sockets and runs what the commands read from them ask for.
  void step(int passes = 10) {
    for (int i = 0; i < passes; ++i) {
      iface.pollSockets(5);
      iface.drainTelemetryOutboxes();
      iface.drainCommandsToComponents();
    }
  }

  /// A new client, accepted by the server.
  [[nodiscard]] TcpSocketClient* connect() {
    clients.push_back(std::make_unique<TcpSocketClient>("127.0.0.1", std::to_string(tun.port)));
    std::string err;
    if (clients.back()->init(1000, err) != TCP_CLIENT_SUCCESS) {
      return nullptr;
    }
    step();
    return clients.back().get();
  }

  /// A command to the interface as a sender puts it on the wire: one frame. SLIP opens and
  /// closes it with a delimiter, COBS closes it with one.
  [[nodiscard]] std::vector<std::uint8_t> framed(std::uint16_t opcode, std::uint16_t sequence,
                                                 const std::vector<std::uint8_t>& payload) const {
    const auto PACKET =
        buildAprotoPacket(iface.fullUid(), opcode, sequence, {payload.data(), payload.size()});
    const apex::compat::bytes_span BYTES{PACKET.data(), PACKET.size()};
    if (tun.framing == FramingType::COBS) {
      auto out = cobsEncode(BYTES);
      out.push_back(0x00);
      return out;
    }
    return slipEncode(BYTES);
  }

  /// How many bytes of a framed PING are its header and the first four bytes of its
  /// payload: the part a client sends first in these cases.
  [[nodiscard]] std::size_t firstPart() const {
    return aproto::APROTO_HEADER_SIZE + 4 +
           1; // One more for SLIP's opening delimiter or COBS's first code.
  }

  /// Sends `count` bytes of a frame from `from`, then lets the interface read them.
  [[nodiscard]] bool send(TcpSocketClient* client, const std::vector<std::uint8_t>& frame,
                          std::size_t from, std::size_t count) {
    std::string err;
    const bool SENT = client->write(apex::compat::bytes_span{frame.data() + from, count}, 1000,
                                    err) == static_cast<ssize_t>(count);
    step();
    return SENT;
  }

  /// Every response the client receives until nothing arrives for 150 ms.
  [[nodiscard]] std::vector<Answer> answers(TcpSocketClient* client) {
    std::vector<std::uint8_t> stream;
    std::array<std::uint8_t, 4096> sink{};
    for (;;) {
      step(2);
      std::string err;
      const ssize_t READ = client->read(sink, 150, err);
      if (READ <= 0) {
        break;
      }
      stream.insert(stream.end(), sink.begin(), sink.begin() + READ);
    }

    // Delimiter to delimiter, each frame decoded by itself.
    const bool COBS = tun.framing == FramingType::COBS;
    const std::uint8_t DELIMITER = COBS ? std::uint8_t{0x00} : apex::protocols::slip::END;
    std::vector<Answer> out;
    std::vector<std::uint8_t> frame;
    for (const std::uint8_t BYTE : stream) {
      frame.push_back(BYTE);
      if (BYTE != DELIMITER) {
        continue;
      }
      std::array<std::uint8_t, 4096> packet{};
      std::size_t size = 0;
      if (COBS) {
        apex::protocols::cobs::DecodeState st{};
        size = apex::protocols::cobs::decodeChunk(st, {}, {frame.data(), frame.size()},
                                                  packet.data(), packet.size())
                   .bytesProduced;
      } else {
        apex::protocols::slip::DecodeState st{};
        st.resetToBoundary(); // The delimiter before this frame is behind it.
        size = apex::protocols::slip::decodeChunk(st, {}, {frame.data(), frame.size()},
                                                  packet.data(), packet.size())
                   .bytesProduced;
      }
      frame.clear();
      aproto::PacketView view{};
      if (size == 0 ||
          aproto::createPacketView({packet.data(), size}, view) != aproto::Status::SUCCESS) {
        continue;
      }
      aproto::AckPayload ack{};
      if (!view.isResponse() || view.payload.size() < sizeof(ack)) {
        continue;
      }
      std::memcpy(&ack, view.payload.data(), sizeof(ack));
      out.push_back(
          {view.header.opcode == static_cast<std::uint16_t>(aproto::SystemOpcode::ACK),
           ack.cmdOpcode, ack.cmdSequence,
           std::vector<std::uint8_t>(view.payload.begin() + sizeof(ack), view.payload.end())});
    }
    return out;
  }

  ApexInterface iface;
  ApexInterfaceTunables tun{};
  std::vector<std::unique_ptr<TcpSocketClient>> clients;
};

/// How the first client's connection ends with a part of a command read from it.
enum class Leaves : std::uint8_t {
  CLIENT_CLOSES,       ///< The client closes its socket.
  SERVER_CLOSES_AT_TX, ///< The interface closes it: its socket took part of a frame sent to it.
};

/// A sends the first part of a PING and its connection ends; B then connects and sends a
/// NOOP. B's command is answered, and nothing of A's is: its part went with its connection.
void aPartFromOneClientIsNotReadIntoTheNextClients(std::uint16_t port, FramingType framing,
                                                   Leaves leaves) {
  CommandsFromClients net(port, framing);
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);

  // A's part is the header and four bytes of a payload the header says is longer.
  const std::vector<std::uint8_t> ECHO(18, 0x11);
  const auto A_FRAME = net.framed(CommandsFromClients::PING, 1, ECHO);
  const std::size_t PART = net.firstPart();
  TcpSocketClient* const A = net.connect();
  ASSERT_NE(A, nullptr);

  if (leaves == Leaves::CLIENT_CLOSES) {
    ASSERT_TRUE(net.send(A, A_FRAME, 0, PART));
  } else {
    // A whole NOOP goes in front of the part. Its response is the first thing the interface
    // sends, and A's socket takes half of it.
    auto both = net.framed(CommandsFromClients::NOOP, 7, {});
    both.insert(both.end(), A_FRAME.begin(), A_FRAME.begin() + PART);
    std::string err;
    ASSERT_EQ(A->write(apex::compat::bytes_span{both.data(), both.size()}, 1000, err),
              static_cast<ssize_t>(both.size()))
        << err;
    SendFault::arm(SendFault::Kind::PART, 1, 1);
    net.step();
    SendFault::arm(SendFault::Kind::NONE, 0, 0);
    ASSERT_EQ(net.iface.txPartialFrameCloses(), 1U);
  }
  net.clients.clear();
  net.step();

  TcpSocketClient* const B = net.connect();
  ASSERT_NE(B, nullptr);
  const auto B_FRAME = net.framed(CommandsFromClients::NOOP, 2, {});
  ASSERT_TRUE(net.send(B, B_FRAME, 0, B_FRAME.size()));

  EXPECT_EQ(net.answers(B), (std::vector<Answer>{{true, CommandsFromClients::NOOP, 2, {}}}));
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/// A sends the first part of a PING, B sends a whole NOOP, A sends the rest. Both commands
/// are answered, and the PING's echo is the payload A sent.
void twoClientsFramesDoNotMix(std::uint16_t port, FramingType framing) {
  CommandsFromClients net(port, framing);
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);

  std::vector<std::uint8_t> echo(18);
  for (std::size_t i = 0; i < echo.size(); ++i) {
    echo[i] = static_cast<std::uint8_t>(0x21 + i);
  }
  const auto A_FRAME = net.framed(CommandsFromClients::PING, 1, echo);
  const auto B_FRAME = net.framed(CommandsFromClients::NOOP, 2, {});
  const std::size_t FIRST_PART = net.firstPart();

  TcpSocketClient* const A = net.connect();
  TcpSocketClient* const B = net.connect();
  ASSERT_NE(A, nullptr);
  ASSERT_NE(B, nullptr);
  ASSERT_TRUE(net.send(A, A_FRAME, 0, FIRST_PART));
  ASSERT_TRUE(net.send(B, B_FRAME, 0, B_FRAME.size()));
  ASSERT_TRUE(net.send(A, A_FRAME, FIRST_PART, A_FRAME.size() - FIRST_PART));

  // Every response goes to every client, in the order the commands completed.
  EXPECT_EQ(net.answers(A), (std::vector<Answer>{{true, CommandsFromClients::NOOP, 2, {}},
                                                 {true, CommandsFromClients::PING, 1, echo}}));
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

} // namespace

/** @test SLIP: a part of a command read from a client that closes is not read into the
 * command of the client that connects next. */
TEST(ApexInterfaceTest, SlipPartFromAClientThatClosedIsNotReadIntoTheNextClients) {
  aPartFromOneClientIsNotReadIntoTheNextClients(6240, FramingType::SLIP, Leaves::CLIENT_CLOSES);
}

/** @test COBS: the same. */
TEST(ApexInterfaceTest, CobsPartFromAClientThatClosedIsNotReadIntoTheNextClients) {
  aPartFromOneClientIsNotReadIntoTheNextClients(6241, FramingType::COBS, Leaves::CLIENT_CLOSES);
}

/** @test SLIP: the same when the interface closes the client, at a frame its socket took
 * part of. */
TEST(ApexInterfaceTest, SlipPartFromAClientTheInterfaceClosedIsNotReadIntoTheNextClients) {
  aPartFromOneClientIsNotReadIntoTheNextClients(6242, FramingType::SLIP,
                                                Leaves::SERVER_CLOSES_AT_TX);
}

/** @test COBS: the same. */
TEST(ApexInterfaceTest, CobsPartFromAClientTheInterfaceClosedIsNotReadIntoTheNextClients) {
  aPartFromOneClientIsNotReadIntoTheNextClients(6243, FramingType::COBS,
                                                Leaves::SERVER_CLOSES_AT_TX);
}

/** @test SLIP: a command one client sends in two parts and a command another client sends
 * between them are both answered. */
TEST(ApexInterfaceTest, SlipCommandsOfTwoClientsDoNotMix) {
  twoClientsFramesDoNotMix(6244, FramingType::SLIP);
}

/** @test COBS: the same. */
TEST(ApexInterfaceTest, CobsCommandsOfTwoClientsDoNotMix) {
  twoClientsFramesDoNotMix(6245, FramingType::COBS);
}

/** @test The interface reads from RX_STREAMS_MAX clients at a time. One more that sends is
 * closed and counted; the commands of the others are answered each with its own payload, and
 * the stream a closed client had is the next sender's. */
TEST(ApexInterfaceTest, AClientThatSendsWithEveryReceiveStreamTakenIsClosed) {
  CommandsFromClients net(6246, FramingType::SLIP);
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);
  const std::size_t PART = net.firstPart();

  // Each of the clients a stream can be kept for leaves the first part of a PING.
  std::vector<TcpSocketClient*> senders;
  std::vector<std::vector<std::uint8_t>> frames;
  std::vector<Answer> expected;
  for (std::size_t i = 0; i < ApexInterface::RX_STREAMS_MAX; ++i) {
    const std::vector<std::uint8_t> ECHO(18, static_cast<std::uint8_t>(0x30 + i));
    const auto SEQUENCE = static_cast<std::uint16_t>(i + 1);
    frames.push_back(net.framed(CommandsFromClients::PING, SEQUENCE, ECHO));
    expected.push_back({true, CommandsFromClients::PING, SEQUENCE, ECHO});
    senders.push_back(net.connect());
    ASSERT_NE(senders.back(), nullptr);
    ASSERT_TRUE(net.send(senders.back(), frames.back(), 0, PART));
  }
  EXPECT_EQ(net.iface.rxClientsRefused(), 0U);

  // One more sends: it is closed, and reads to the end of its stream.
  TcpSocketClient* const ONE_MORE = net.connect();
  ASSERT_NE(ONE_MORE, nullptr);
  const auto REFUSED = net.framed(CommandsFromClients::NOOP, 100, {});
  ASSERT_TRUE(net.send(ONE_MORE, REFUSED, 0, REFUSED.size()));
  EXPECT_EQ(net.iface.rxClientsRefused(), 1U);
  std::array<std::uint8_t, 64> sink{};
  std::string err;
  EXPECT_EQ(ONE_MORE->read(sink, 500, err), 0);
  EXPECT_TRUE(err.empty()) << err;

  // The others finish their commands.
  for (std::size_t i = 0; i < senders.size(); ++i) {
    ASSERT_TRUE(net.send(senders[i], frames[i], PART, frames[i].size() - PART));
  }
  EXPECT_EQ(net.answers(senders.back()), expected);

  // The first of them goes, and a new client sends in its place.
  net.clients.front().reset();
  net.step();
  TcpSocketClient* const NEXT = net.connect();
  ASSERT_NE(NEXT, nullptr);
  const auto NOOP_FRAME = net.framed(CommandsFromClients::NOOP, 101, {});
  ASSERT_TRUE(net.send(NEXT, NOOP_FRAME, 0, NOOP_FRAME.size()));
  EXPECT_EQ(net.answers(NEXT), (std::vector<Answer>{{true, CommandsFromClients::NOOP, 101, {}}}));
  EXPECT_EQ(net.iface.rxClientsRefused(), 1U);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/// One life of an interface: a client leaves the first part of a PING and is still connected
/// when the interface shuts down. Configured again on the next port, the interface answers
/// the next client's NOOP, and answers nothing else: the part went with the shutdown.
void aPartOfACommandEndsWithTheShutdown(CommandsFromClients& net, std::uint16_t sequence) {
  const auto PART_OF =
      net.framed(CommandsFromClients::PING, sequence, std::vector<std::uint8_t>(18, 0x11));
  TcpSocketClient* const LEAVES_A_PART = net.connect();
  ASSERT_NE(LEAVES_A_PART, nullptr);
  ASSERT_TRUE(net.send(LEAVES_A_PART, PART_OF, 0, net.firstPart()));
  ASSERT_EQ(net.iface.shutdown(), Status::SUCCESS);
  net.clients.clear();

  ++net.tun.port;
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);
  TcpSocketClient* const NEXT = net.connect();
  ASSERT_NE(NEXT, nullptr);
  const auto NEXT_SEQUENCE = static_cast<std::uint16_t>(sequence + 1);
  const auto WHOLE = net.framed(CommandsFromClients::NOOP, NEXT_SEQUENCE, {});
  ASSERT_TRUE(net.send(NEXT, WHOLE, 0, WHOLE.size()));
  EXPECT_EQ(net.answers(NEXT),
            (std::vector<Answer>{{true, CommandsFromClients::NOOP, NEXT_SEQUENCE, {}}}));
}

/** @test What a client had sent of a command does not outlive a shutdown. One interface
 * object is shut down with a part read and configured again, under SLIP, then under COBS,
 * with a second shutdown and a configuration that fails in between: each time the next
 * client's command gets its own answer and no other. */
TEST(ApexInterfaceTest, APartOfACommandDoesNotOutliveAShutdown) {
  CommandsFromClients net(6247, FramingType::SLIP);
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);
  aPartOfACommandEndsWithTheShutdown(net, 1);
  if (::testing::Test::HasFatalFailure()) {
    return;
  }

  // The client that was just answered leaves a part too; the interface is shut down twice,
  // and its next configuration fails on a port that is taken.
  const auto PART_OF =
      net.framed(CommandsFromClients::PING, 3, std::vector<std::uint8_t>(18, 0x22));
  ASSERT_TRUE(net.send(net.clients.back().get(), PART_OF, 0, net.firstPart()));
  ASSERT_EQ(net.iface.shutdown(), Status::SUCCESS);
  ASSERT_EQ(net.iface.shutdown(), Status::SUCCESS);
  net.clients.clear();
  {
    ++net.tun.port;
    apex::protocols::tcp::TcpSocketServer taken("127.0.0.1", std::to_string(net.tun.port));
    std::string err;
    ASSERT_EQ(taken.init(err), apex::protocols::tcp::TCP_SERVER_SUCCESS) << err;
    ASSERT_EQ(net.iface.configure(net.tun), Status::ERROR_CREATE_SERVER);
  }

  net.tun.framing = FramingType::COBS;
  ++net.tun.port;
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);
  TcpSocketClient* const AFTER_THE_FAILURE = net.connect();
  ASSERT_NE(AFTER_THE_FAILURE, nullptr);
  const auto WHOLE = net.framed(CommandsFromClients::NOOP, 4, {});
  ASSERT_TRUE(net.send(AFTER_THE_FAILURE, WHOLE, 0, WHOLE.size()));
  EXPECT_EQ(net.answers(AFTER_THE_FAILURE),
            (std::vector<Answer>{{true, CommandsFromClients::NOOP, 4, {}}}));
  net.clients.clear();
  net.step();

  aPartOfACommandEndsWithTheShutdown(net, 5);
  EXPECT_EQ(net.iface.rxClientsRefused(), 0U);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/// Every receive stream is taken, each by a client that has sent a part, when the interface
/// shuts down. Configured again, it reads from as many clients again: each sends a part,
/// then the rest, and each is answered with its own payload. None is refused.
void everyReceiveStreamIsFreeAfterAShutdown(std::uint16_t port, FramingType framing) {
  CommandsFromClients net(port, framing);
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);
  const std::size_t PART = net.firstPart();
  const auto LEFT = net.framed(CommandsFromClients::PING, 50, std::vector<std::uint8_t>(18, 0x11));
  for (std::size_t i = 0; i < ApexInterface::RX_STREAMS_MAX; ++i) {
    TcpSocketClient* const CLIENT = net.connect();
    ASSERT_NE(CLIENT, nullptr);
    ASSERT_TRUE(net.send(CLIENT, LEFT, 0, PART));
  }
  ASSERT_EQ(net.iface.rxClientsRefused(), 0U);
  ASSERT_EQ(net.iface.shutdown(), Status::SUCCESS);
  net.clients.clear();

  ++net.tun.port;
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);
  std::vector<TcpSocketClient*> senders;
  std::vector<std::vector<std::uint8_t>> frames;
  std::vector<Answer> expected;
  for (std::size_t i = 0; i < ApexInterface::RX_STREAMS_MAX; ++i) {
    const std::vector<std::uint8_t> ECHO(18, static_cast<std::uint8_t>(0x40 + i));
    const auto SEQUENCE = static_cast<std::uint16_t>(i + 1);
    frames.push_back(net.framed(CommandsFromClients::PING, SEQUENCE, ECHO));
    expected.push_back({true, CommandsFromClients::PING, SEQUENCE, ECHO});
    senders.push_back(net.connect());
    ASSERT_NE(senders.back(), nullptr);
    ASSERT_TRUE(net.send(senders.back(), frames.back(), 0, PART));
  }
  for (std::size_t i = 0; i < senders.size(); ++i) {
    ASSERT_TRUE(net.send(senders[i], frames[i], PART, frames[i].size() - PART));
  }
  EXPECT_EQ(net.answers(senders.back()), expected);
  EXPECT_EQ(net.iface.rxClientsRefused(), 0U);
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/** @test A shutdown frees every receive stream, under SLIP. */
TEST(ApexInterfaceTest, SlipEveryReceiveStreamIsFreeAfterAShutdown) {
  everyReceiveStreamIsFreeAfterAShutdown(6254, FramingType::SLIP);
}

/** @test A shutdown frees every receive stream, under COBS. */
TEST(ApexInterfaceTest, CobsEveryReceiveStreamIsFreeAfterAShutdown) {
  everyReceiveStreamIsFreeAfterAShutdown(6256, FramingType::COBS);
}

/// A and B have each sent the first part of a PING when A's connection ends. B sends the
/// rest of its own and is answered with its own payload: A's close took A's part alone.
void aClientsCloseLeavesAnothersPartAlone(std::uint16_t port, FramingType framing) {
  CommandsFromClients net(port, framing);
  ASSERT_EQ(net.iface.configure(net.tun), Status::SUCCESS);
  TcpSocketClient* const A = net.connect();
  TcpSocketClient* const B = net.connect();
  ASSERT_NE(A, nullptr);
  ASSERT_NE(B, nullptr);
  const std::vector<std::uint8_t> ECHO_B(18, 0x22);
  const auto A_FRAME =
      net.framed(CommandsFromClients::PING, 1, std::vector<std::uint8_t>(18, 0x11));
  const auto B_FRAME = net.framed(CommandsFromClients::PING, 2, ECHO_B);
  const std::size_t PART = net.firstPart();
  ASSERT_TRUE(net.send(A, A_FRAME, 0, PART));
  ASSERT_TRUE(net.send(B, B_FRAME, 0, PART));

  net.clients.front().reset();
  net.step();
  ASSERT_TRUE(net.send(B, B_FRAME, PART, B_FRAME.size() - PART));
  EXPECT_EQ(net.answers(B), (std::vector<Answer>{{true, CommandsFromClients::PING, 2, ECHO_B}}));
  EXPECT_EQ(net.iface.shutdown(), Status::SUCCESS);
}

/** @test One client's close does not take another client's unfinished command, under SLIP. */
TEST(ApexInterfaceTest, SlipAClientsCloseLeavesAnothersPartAlone) {
  aClientsCloseLeavesAnothersPartAlone(6258, FramingType::SLIP);
}

/** @test One client's close does not take another client's unfinished command, under COBS. */
TEST(ApexInterfaceTest, CobsAClientsCloseLeavesAnothersPartAlone) {
  aClientsCloseLeavesAnothersPartAlone(6259, FramingType::COBS);
}

/** @test A multicast gives up the reference of every recipient it could not reach. One of two
 * inboxes is kept full (its component is never resolved, so no drain empties it), and the
 * multicast to both and to an unknown component is repeated more times than the pool has
 * buffers: each one must reach the open recipient. A reference left on the buffer after a
 * refused push would keep it out of the pool for good, and the pool would run out. */
TEST(ApexInterfaceTest, MulticastWithAFullInboxLosesNoBuffer) {
  ApexInterface iface;
  constexpr std::uint32_t SRC_UID = 0x00CB00;
  constexpr std::uint32_t OPEN_UID = 0x00CC00;
  constexpr std::uint32_t FULL_UID = 0x00CD00;
  constexpr std::uint32_t UNKNOWN_UID = 0x00CE00;
  QueuedEchoComponent open;
  SingleResolver resolver(OPEN_UID, &open);
  iface.setComponentResolver(&resolver);
  ASSERT_NE(iface.allocateQueues(OPEN_UID), nullptr);
  ASSERT_NE(iface.allocateQueues(FULL_UID), nullptr);
  iface.freezeQueues();

  const std::array<std::uint8_t, 16> PAYLOAD{};
  std::size_t held = 0;
  while (iface.postInternalCommand(SRC_UID, FULL_UID, 0x0100, {PAYLOAD.data(), PAYLOAD.size()})) {
    ++held;
    ASSERT_LT(held, system_core::interface::DEFAULT_BUFFER_POOL_SIZE)
        << "the inbox took as many commands as the pool has buffers";
  }
  ASSERT_GT(held, 0U);

  std::array<std::uint32_t, 3> recipients{FULL_UID, UNKNOWN_UID, OPEN_UID};
  constexpr int ROUNDS = 3 * static_cast<int>(system_core::interface::DEFAULT_BUFFER_POOL_SIZE);
  for (int round = 0; round < ROUNDS; ++round) {
    ASSERT_EQ(iface.postMulticastCommand(SRC_UID, {recipients.data(), recipients.size()}, 0x0101,
                                         {PAYLOAD.data(), PAYLOAD.size()}),
              1U)
        << "round " << round;
    ASSERT_EQ(iface.drainCommandsToComponents(), 1U) << "round " << round;
  }
  EXPECT_EQ(open.calls.load(), ROUNDS);
}

/** @test A completion's buffer goes back to the pool once its frame is produced. More external
 * commands than the pool has buffers are received, executed and completed one at a time, and
 * each must take the queued path. A buffer kept by the completion drain would empty the pool:
 * the commands after that are executed at receipt and leave nothing for the command drain. */
TEST(ApexInterfaceTest, CompletionsPastThePoolSizeLoseNoBuffer) {
  TwoThreadInterface iface;
  constexpr std::uint32_t TARGET_UID = 0x00CF00;
  QueuedEchoComponent echo;
  SingleResolver resolver(TARGET_UID, &echo);
  iface.setComponentResolver(&resolver);
  ASSERT_NE(iface.allocateQueues(TARGET_UID), nullptr);
  iface.freezeQueues();

  const std::array<std::uint8_t, 4> PAYLOAD{0x01, 0x02, 0x03, 0x04};
  const auto PACKET = buildAprotoPacket(TARGET_UID, 0x0642, 7, {PAYLOAD.data(), PAYLOAD.size()});
  const auto COMMAND = slipEncode({PACKET.data(), PACKET.size()});

  constexpr int ROUNDS = 3 * static_cast<int>(system_core::interface::DEFAULT_BUFFER_POOL_SIZE);
  for (int round = 0; round < ROUNDS; ++round) {
    ASSERT_TRUE(iface.processBytesRx(0, 0, {COMMAND.data(), COMMAND.size()}));
    ASSERT_EQ(iface.drainCommandsToComponents(), 1U) << "round " << round;
    iface.drainCompletionFrames();
  }
  EXPECT_EQ(echo.calls.load(), ROUNDS);
  EXPECT_EQ(iface.stats().cmdQueueOverflows.load(), 0U);
  EXPECT_EQ(iface.stats().completionDrops.load(), 0U);
  EXPECT_EQ(iface.stats().responsesQueued.load(), 2U * ROUNDS)
      << "one QUEUED and one COMPLETION reply a command";
}

/* ----------------------------- One TX owner ----------------------------- */

namespace {

/// A SLIP-framed NOOP addressed to the interface, ACK requested.
std::vector<std::uint8_t> slipNoop() {
  const auto PACKET =
      buildAprotoPacket(0x000400, static_cast<std::uint16_t>(aproto::SystemOpcode::NOOP), 42, {});
  return slipEncode({PACKET.data(), PACKET.size()});
}

/// Post telemetry, trying again while the post is refused: the outbox is bounded, and a post
/// the drain has not caught up with is retried as a component's next tick would. False when
/// the post is still refused after ten seconds, so a case fails and does not wait for ever.
bool postRetrying(ApexInterface& iface, std::uint32_t uid,
                  apex::compat::rospan<std::uint8_t> payload) {
  const auto GIVE_UP = std::chrono::steady_clock::now() + 10s;
  while (!iface.postInternalTelemetry(uid, 0x0340, payload)) {
    if (std::chrono::steady_clock::now() > GIVE_UP) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

} // namespace

/**
 * @test Telemetry posted from one thread while another drains it and
 *       frames replies: one owner of the encoder scratch and the TX pipe.
 *
 * The executive posts telemetry from the task side (components fill
 * their outboxes) and frames everything -- telemetry, completions,
 * replies -- on the external I/O thread. This test runs those two roles
 * on two threads at once; under ThreadSanitizer it is the proof that
 * the roles share nothing but the lock-free outboxes.
 */
TEST(ApexInterfaceTxOwner, PostingAndFramingOnTwoThreadsShareOnlyTheOutboxes) {
  TwoThreadInterface iface;
  constexpr std::uint32_t UID = 0x00DE00;
  ASSERT_NE(iface.allocateQueues(UID), nullptr);
  iface.freezeQueues();

  std::array<std::uint8_t, 256> telemetry{};
  telemetry.fill(0xA5);
  const std::vector<std::uint8_t> NOOP = slipNoop();

  // Both roles reached once before anything concurrent is interpreted.
  ASSERT_TRUE(iface.postInternalTelemetry(UID, 0x0340, {telemetry.data(), telemetry.size()}));
  iface.drainTelemetryOutboxes();
  ASSERT_TRUE(iface.processBytesRx(0, 0, {NOOP.data(), NOOP.size()}));
  ASSERT_EQ(iface.stats().telemetryFrames.load(), 1u);
  ASSERT_EQ(iface.stats().responsesQueued.load(), 1u);

  constexpr unsigned N = 2000;
  std::atomic<bool> start{false};
  std::atomic<bool> refused{false};
  std::atomic<unsigned> posted{0};
  std::thread taskSide([&]() {
    while (!start.load(std::memory_order_acquire)) {
    }
    for (unsigned i = 0; i < N; ++i) {
      if (!postRetrying(iface, UID, {telemetry.data(), telemetry.size()})) {
        refused.store(true, std::memory_order_release);
        return;
      }
      posted.fetch_add(1u, std::memory_order_relaxed);
    }
  });
  std::thread ioSide([&]() {
    while (!start.load(std::memory_order_acquire)) {
    }
    for (unsigned i = 0; i < N; ++i) {
      iface.drainTelemetryOutboxes();
      ASSERT_TRUE(iface.processBytesRx(0, 0, {NOOP.data(), NOOP.size()}));
    }
    // Whatever the task side posted after the last drain.
    while (posted.load(std::memory_order_acquire) < N && !refused.load(std::memory_order_acquire)) {
      iface.drainTelemetryOutboxes();
      std::this_thread::yield();
    }
    iface.drainTelemetryOutboxes();
  });
  start.store(true, std::memory_order_release);
  taskSide.join();
  ioSide.join();

  ASSERT_FALSE(refused.load()) << "a post stayed refused with the drain running";
  EXPECT_EQ(iface.stats().telemetryFrames.load(), 1u + N);
  EXPECT_EQ(iface.stats().responsesQueued.load(), 1u + N);
}

namespace {

/// An interface, three posters for one component and one drainer, held so that the case ends
/// in bounded time whatever the outbox does.
struct SeveralPosters : apex::concurrency::test::CrewState {
  static constexpr std::uint32_t UID = 0x00DF00;
  static constexpr unsigned POSTERS = 3;
  static constexpr unsigned POSTS_EACH = 3000;

  TwoThreadInterface iface;
  std::atomic<bool> start{false};
  std::atomic<unsigned> posted{0};

  void waitForStart() const {
    while (!start.load(std::memory_order_acquire) && !abandoned.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
  }

  void post() {
    std::array<std::uint8_t, 64> telemetry{};
    telemetry.fill(0x5A);
    waitForStart();
    for (unsigned i = 0; i < POSTS_EACH; ++i) {
      // The outbox is bounded: a post the drain has not caught up with is retried.
      while (!iface.postInternalTelemetry(UID, 0x0341, {telemetry.data(), telemetry.size()})) {
        if (abandoned.load(std::memory_order_acquire)) {
          return;
        }
        std::this_thread::yield();
      }
      posted.fetch_add(1U, std::memory_order_acq_rel);
    }
  }

  void drain() {
    waitForStart();
    while (posted.load(std::memory_order_acquire) < POSTERS * POSTS_EACH &&
           !abandoned.load(std::memory_order_acquire)) {
      iface.drainTelemetryOutboxes();
      std::this_thread::yield();
    }
    iface.drainTelemetryOutboxes();
  }
};

} // namespace

/**
 * @test More than one task may post telemetry for one component at once: the
 *       telemetry manager posts with a subscribed component's UID from its own
 *       task while that component posts for itself from another. Three posters
 *       and one drainer run together; every accepted post is framed exactly
 *       once. Under ThreadSanitizer it is the proof that posters for one
 *       component share nothing unsynchronized.
 */
TEST(ApexInterfaceTxOwner, SeveralPostersForOneComponentAreEachFramedOnce) {
  apex::concurrency::test::Crew<SeveralPosters> crew;
  ASSERT_NE(crew->iface.allocateQueues(SeveralPosters::UID), nullptr);
  crew->iface.freezeQueues();
  for (unsigned poster = 0; poster < SeveralPosters::POSTERS; ++poster) {
    crew.start([](SeveralPosters& shared) { shared.post(); });
  }
  crew.start([](SeveralPosters& shared) { shared.drain(); });
  crew->start.store(true, std::memory_order_release);

  ASSERT_TRUE(crew.finish(std::chrono::seconds(60))) << "a poster or the drainer did not finish";
  EXPECT_EQ(crew->posted.load(), SeveralPosters::POSTERS * SeveralPosters::POSTS_EACH);
  EXPECT_EQ(crew->iface.stats().telemetryFrames.load(),
            SeveralPosters::POSTERS * SeveralPosters::POSTS_EACH);
}

/**
 * @test GET_STATS and the legacy raw snapshot, answered on the task
 *       thread while the I/O thread frames telemetry, read torn-free,
 *       monotonic counters.
 *
 * The counters are written by the thread that runs the path they count
 * and read by whichever thread answers the command; under
 * ThreadSanitizer this is the proof that those readers share nothing
 * with the writers but the atomics, on both reply forms.
 */
TEST(ApexInterfaceTxOwner, StatsReadOnTheTaskThreadWhileTheIoThreadFramesTelemetry) {
  TwoThreadInterface iface;
  constexpr std::uint32_t UID = 0x00DE00;
  ASSERT_NE(iface.allocateQueues(UID), nullptr);
  iface.freezeQueues();
  std::array<std::uint8_t, 256> telemetry{};
  telemetry.fill(0x5A);

  constexpr unsigned N = 2000;
  std::atomic<bool> start{false};
  std::atomic<bool> done{false};
  std::thread ioSide([&]() {
    while (!start.load(std::memory_order_acquire)) {
    }
    for (unsigned i = 0; i < N && postRetrying(iface, UID, {telemetry.data(), telemetry.size()});
         ++i) {
      iface.drainTelemetryOutboxes();
    }
    done.store(true, std::memory_order_release);
  });

  // The task thread's view: the packed health telemetry and the legacy
  // raw snapshot, read while the frames are being counted.
  std::uint32_t lastFrames = 0;
  unsigned reads = 0;
  start.store(true, std::memory_order_release);
  while (!done.load(std::memory_order_acquire)) {
    std::vector<std::uint8_t> response;
    ASSERT_EQ(iface.handleCommand(
                  static_cast<std::uint16_t>(system_core::interface::InterfaceTlmOpcode::GET_STATS),
                  {}, response),
              0u);
    system_core::interface::InterfaceHealthTlm tlm{};
    ASSERT_EQ(response.size(), sizeof(tlm));
    std::memcpy(&tlm, response.data(), sizeof(tlm));
    EXPECT_GE(tlm.telemetryFrames, lastFrames) << "a counter read went backwards";
    lastFrames = tlm.telemetryFrames;

    ASSERT_EQ(iface.handleCommand(0x0082u, {}, response), 0u);
    ApexInterface::StatsSnapshot raw{};
    ASSERT_EQ(response.size(), sizeof(raw));
    std::memcpy(&raw, response.data(), sizeof(raw));
    EXPECT_GE(raw.telemetryFrames, lastFrames) << "the raw snapshot went backwards";
    lastFrames = raw.telemetryFrames;
    ++reads;
  }
  ioSide.join();

  EXPECT_EQ(iface.stats().telemetryFrames.load(), N);
  EXPECT_GT(reads, 0u);
}
