/**
 * @file ApexInterface_pTest.cpp
 * @brief Performance tests for the ApexInterface inter-component bus.
 *
 * Measures:
 *  - BufferPool acquire / release, payload copy, refcount paths, threads sharing one pool
 *  - SPSC and MPMC queue push/pop; QueueManager lookup
 *  - Internal bus command / telemetry post, multicast, broadcast
 *  - APROTO codec header encode / decode, round-trip, payload sweep
 *  - SLIP framing encode / decode of APROTO packets
 *  - End-to-end RX / TX pipelines and internal-bus round-trip
 *
 * Usage:
 *   ./ApexInterface_PTEST --csv results.csv
 *   ./ApexInterface_PTEST --quick
 *   ./ApexInterface_PTEST --profile gperf --cycles 100000
 */

#include "src/bench/inc/Perf.hpp"
#include "src/system/core/components/interface/apex/inc/ApexInterface.hpp"
#include "src/system/core/components/interface/apex/inc/BufferPool.hpp"
#include "src/system/core/components/interface/apex/inc/ComponentQueues.hpp"
#include "src/system/core/components/interface/apex/inc/MessageBuffer.hpp"
#include "src/system/core/infrastructure/protocols/aproto/inc/AprotoCodec.hpp"
#include "src/system/core/infrastructure/protocols/aproto/inc/AprotoTypes.hpp"
#include "src/system/core/infrastructure/protocols/framing/slip/inc/SLIPFraming.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/IComponentResolver.hpp"
#include "src/system/core/infrastructure/system_component/posix/inc/SystemComponentBase.hpp"
#include "src/utilities/compatibility/inc/compat_span.hpp"
#include "src/utilities/concurrency/inc/LockFreeQueue.hpp"
#include "src/utilities/concurrency/inc/SPSCQueue.hpp"
#include "src/utilities/concurrency/ptst/support/Contended.hpp"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <thread>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ub = vernier::bench;
namespace aproto = system_core::protocols::aproto;

using system_core::interface::ApexInterface;
using system_core::interface::BufferPool;
using system_core::interface::ComponentQueues;
using system_core::interface::MessageBuffer;
using system_core::interface::QueueManager;

using apex::concurrency::perf::ContendedResult;
using apex::concurrency::perf::measureContended;

/* ----------------------------- Helpers ----------------------------- */

namespace {

/// The component the codec and pipeline cases address their packets to.
constexpr std::uint32_t PACKET_UID = 0x006500;

/// Build a valid APROTO packet with payload into buf. Returns bytes written.
inline std::size_t buildTestPacket(std::uint8_t* buf, std::size_t bufSize,
                                   const std::uint8_t* payload, std::size_t payloadLen) {
  aproto::AprotoHeader hdr =
      aproto::buildHeader(PACKET_UID, 0x0001, 0, static_cast<std::uint16_t>(payloadLen));
  std::size_t written = 0;
  EXPECT_EQ(aproto::encodePacket(hdr, {payload, payloadLen}, {buf, bufSize}, written),
            aproto::Status::SUCCESS);
  return written;
}

/// Build SLIP-framed APROTO packet. Returns frame length.
inline std::size_t buildFramedPacket(std::uint8_t* frameBuf, std::size_t frameBufSize,
                                     const std::uint8_t* payload, std::size_t payloadLen) {
  std::array<std::uint8_t, 4096> packet{};
  const std::size_t PACKET_LEN = buildTestPacket(packet.data(), packet.size(), payload, payloadLen);
  auto r = apex::protocols::slip::encode({packet.data(), PACKET_LEN}, frameBuf, frameBufSize);
  EXPECT_EQ(r.status, apex::protocols::slip::Status::OK);
  return static_cast<std::size_t>(r.bytesProduced);
}

/// Fails the case unless the bytes parse as an APROTO packet to PACKET_UID carrying `payload`.
/// A case calls it after its runs, on what its last timed call wrote.
inline void expectPacket(const std::uint8_t* packet, std::size_t packetLen,
                         const std::uint8_t* payload, std::size_t payloadLen) {
  aproto::PacketView view{};
  ASSERT_EQ(aproto::createPacketView({packet, packetLen}, view), aproto::Status::SUCCESS);
  EXPECT_EQ(view.header.fullUid, PACKET_UID);
  ASSERT_EQ(view.payload.size(), payloadLen);
  if (payloadLen > 0) {
    EXPECT_EQ(std::memcmp(view.payload.data(), payload, payloadLen), 0);
  }
}

/// Fails the case unless the bytes are one SLIP frame that decodes to `packet`.
inline void expectFrame(const std::uint8_t* frame, std::size_t frameLen, const std::uint8_t* packet,
                        std::size_t packetLen) {
  std::array<std::uint8_t, 4096> decoded{};
  apex::protocols::slip::DecodeState st;
  apex::protocols::slip::DecodeConfig cfg;
  const auto R = apex::protocols::slip::decodeChunk(st, cfg, {frame, frameLen}, decoded.data(),
                                                    decoded.size());
  EXPECT_EQ(R.status, apex::protocols::slip::Status::OK);
  EXPECT_TRUE(R.frameCompleted);
  ASSERT_EQ(static_cast<std::size_t>(R.bytesProduced), packetLen);
  EXPECT_EQ(std::memcmp(decoded.data(), packet, packetLen), 0);
}

} // namespace

/* ----------------------------- BufferPool Benchmarks ----------------------------- */

/** @brief Measure BufferPool acquire/release cycle (no payload copy). */
PERF_TEST(BufferPoolPerf, AcquireReleaseCycle) {
  UB_PERF_GUARD(perf);

  BufferPool pool(128, 4096);

  std::size_t lost = 0;
  auto fn = [&]() {
    MessageBuffer* buf = pool.acquire(64);
    lost += pool.release(buf) ? 0U : 1U;
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "BufferPool_AcquireRelease");

  EXPECT_EQ(lost, 0U) << "an acquire gave no buffer";
  EXPECT_EQ(pool.available(), pool.size());
}

/** @brief Measure acquire + memcpy + release (simulates real payload fill). */
PERF_TEST(BufferPoolPerf, AcquireCopyRelease) {
  UB_PERF_GUARD(perf);

  BufferPool pool(128, 4096);
  std::array<std::uint8_t, 256> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }

  std::size_t lost = 0;
  auto fn = [&]() {
    MessageBuffer* buf = pool.acquire(payload.size());
    if (buf == nullptr) {
      ++lost;
      return;
    }
    std::memcpy(buf->data, payload.data(), payload.size());
    buf->length = payload.size();
    buf->fullUid = 0x006500;
    buf->opcode = 0x0001;
    buf->sequence = 42;
    pool.release(buf);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "BufferPool_AcquireCopyRelease_256B");

  EXPECT_EQ(lost, 0U) << "an acquire gave no buffer";
  EXPECT_EQ(pool.available(), pool.size()) << "a release did not return its buffer";
}

/** @brief Measure a batch that takes every buffer of the pool and returns them all. */
PERF_TEST(BufferPoolPerf, BatchAcquireRelease) {
  UB_PERF_GUARD(perf);

  constexpr std::size_t BATCH_SIZE = 32;
  BufferPool pool(BATCH_SIZE, 512);
  std::array<MessageBuffer*, BATCH_SIZE> acquired{};

  std::size_t lost = 0;
  auto fn = [&]() {
    // Acquire all buffers.
    for (std::size_t i = 0; i < BATCH_SIZE; ++i) {
      acquired[i] = pool.acquire(64);
    }
    // Release all buffers.
    std::size_t batch = 0;
    for (std::size_t i = 0; i < BATCH_SIZE; ++i) {
      batch += pool.release(acquired[i]) ? 0U : 1U;
    }
    lost += batch;
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "BufferPool_Batch32_AcquireRelease");

  EXPECT_EQ(lost, 0U) << "an acquire gave no buffer";
  EXPECT_EQ(pool.available(), pool.size());
}

/** @brief Measure refcount decrement path (multicast release). */
PERF_TEST(BufferPoolPerf, RefcountRelease) {
  UB_PERF_GUARD(perf);

  BufferPool pool(128, 512);

  std::size_t lost = 0;
  auto fn = [&]() {
    MessageBuffer* buf = pool.acquire(64);
    if (buf == nullptr) {
      ++lost;
      return;
    }
    // Simulate multicast: set refcount to 4, then release 4 times.
    buf->setRefCount(4);
    pool.release(buf); // refcount 4->3
    pool.release(buf); // refcount 3->2
    pool.release(buf); // refcount 2->1
    pool.release(buf); // last reference: no decrement, returns to pool
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "BufferPool_RefcountRelease_4x");

  EXPECT_EQ(lost, 0U) << "an acquire gave no buffer";
  EXPECT_EQ(pool.available(), pool.size()) << "the four releases did not return the buffer";
}

/**
 * @brief Measure acquire/release with `--threads N` threads working one pool, four when the
 *        flag is not given.
 *
 * The threads start before the measurement, so the figure is one thread's time for an acquire
 * and a release while the others do the same. Each thread holds one buffer at the most, so
 * with 64 threads or fewer the pool's first map word always has one free and an acquire finds
 * it unless buffers have been lost; the case fails when one did not, or when the pool does not
 * end full. With more threads a single pass over the map may come back empty with buffers free
 * (BufferPool.hpp), and the case refuses to run.
 */
PERF_TEST(BufferPoolPerf, ContendedAcquireRelease) {
  UB_PERF_GUARD(perf);

  BufferPool pool(128, 512);
  ASSERT_LE(perf.threads(), 64) << "more threads than one map word holds buffers";

  const ContendedResult RESULT = measureContended(
      perf,
      [&] {
        MessageBuffer* buf = pool.acquire(64);
        return pool.release(buf);
      },
      "contended");

  const double NS = (RESULT.perf.callsPerSecond > 0.0) ? 1e9 / RESULT.perf.callsPerSecond : 0.0;
  std::printf("\nBufferPool contended (%d threads): %.1f ns per acquire+release of one thread, "
              "%llu of %llu calls got a buffer, %zu of %zu buffers in the pool afterwards\n",
              perf.threads(), NS, static_cast<unsigned long long>(RESULT.succeeded),
              static_cast<unsigned long long>(RESULT.attempted), pool.available(), pool.size());
  EXPECT_EQ(pool.available(), pool.size());
  EXPECT_EQ(RESULT.succeeded, RESULT.attempted) << "an acquire found the pool empty";
}

/* ----------------------------- Queue Benchmarks ----------------------------- */

/** @brief Measure SPSCQueue push/pop throughput with MessageBuffer pointers. */
PERF_TEST(QueuePerf, SPSCPushPop) {
  UB_PERF_GUARD(perf);

  apex::concurrency::SPSCQueue<MessageBuffer*> queue(128);
  BufferPool pool(128, 512);

  std::size_t lost = 0;
  auto fn = [&]() {
    MessageBuffer* buf = pool.acquire(32);
    const bool PUSHED = queue.tryPush(buf);
    MessageBuffer* out = nullptr;
    const bool POPPED = queue.tryPop(out);
    lost += static_cast<std::size_t>(!(PUSHED & POPPED & pool.release(out)));
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "SPSCQueue_PushPop_Pointer");

  EXPECT_EQ(lost, 0U) << "a buffer did not make the trip through the queue";
  EXPECT_EQ(pool.available(), pool.size());
}

/** @brief Measure LockFreeQueue (MPMC) push/pop with MessageBuffer pointers. */
PERF_TEST(QueuePerf, MPMCPushPop) {
  UB_PERF_GUARD(perf);

  apex::concurrency::LockFreeQueue<MessageBuffer*> queue(128);
  BufferPool pool(128, 512);

  std::size_t lost = 0;
  auto fn = [&]() {
    MessageBuffer* buf = pool.acquire(32);
    const bool PUSHED = queue.tryPush(buf);
    MessageBuffer* out = nullptr;
    const bool POPPED = queue.tryPop(out);
    lost += static_cast<std::size_t>(!(PUSHED & POPPED & pool.release(out)));
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "MPMCQueue_PushPop_Pointer");

  EXPECT_EQ(lost, 0U) << "a buffer did not make the trip through the queue";
  EXPECT_EQ(pool.available(), pool.size());
}

/** @brief Measure QueueManager lookup by fullUid (hash map access). */
PERF_TEST(QueuePerf, QueueManagerLookup) {
  UB_PERF_GUARD(perf);

  QueueManager mgr;
  // Register 12 components (realistic executive setup).
  for (std::uint32_t uid = 0; uid < 12; ++uid) {
    (void)mgr.allocate(uid);
  }
  mgr.freeze();
  // The timed lookups are these twelve, over and over; each finds its queues.
  for (std::uint32_t uid = 0; uid < 12; ++uid) {
    ASSERT_NE(mgr.get(uid), nullptr);
  }

  std::uint32_t idx = 0;
  auto fn = [&]() {
    const std::uint32_t UID = idx % 12;
    volatile auto* q = mgr.get(UID);
    (void)q;
    ++idx;
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "QueueManager_Lookup_12Components");
}

/* ----------------------------- Internal Bus Benchmarks ----------------------------- */

namespace {

/// Component double that accepts every command: the consumer the bus cases deliver to.
class BusSink final : public system_core::system_component::SystemComponentBase {
public:
  [[nodiscard]] std::uint16_t componentId() const noexcept override { return 200; }
  [[nodiscard]] const char* componentName() const noexcept override { return "BusSink"; }

  [[nodiscard]] std::uint8_t
  handleCommand(std::uint16_t /*opcode*/, apex::compat::rospan<std::uint8_t> /*payload*/,
                std::vector<std::uint8_t>& /*response*/) noexcept override {
    ++handled;
    return 0;
  }

  std::uint64_t handled{0}; ///< Commands delivered; read by the case after its runs.

protected:
  [[nodiscard]] std::uint8_t doInit() noexcept override { return 0; }
};

/// Resolver double that gives every UID the same sink.
class SinkResolver final : public system_core::system_component::IComponentResolver {
public:
  explicit SinkResolver(BusSink* sink) noexcept : sink_(sink) {}
  [[nodiscard]] system_core::system_component::SystemComponentBase*
  getComponent(std::uint32_t /*fullUid*/) noexcept override {
    return sink_;
  }
  [[nodiscard]] const system_core::system_component::SystemComponentBase*
  getComponent(std::uint32_t /*fullUid*/) const noexcept override {
    return sink_;
  }

private:
  BusSink* sink_;
};

} // namespace

// Each bus case posts and then runs the interface's own drain, which delivers the message and
// returns its buffer to the pool. The post and the drain are timed together: a post alone cannot
// repeat, because the pool holds 128 buffers and only the drain gives one back. Every case counts
// what its posts reported and fails when a post was refused or a message was not delivered.

/** @brief One internal command of 64 bytes: post, deliver to the component, release. */
PERF_TEST(InternalBusPerf, PostAndDeliverCommand) {
  UB_PERF_GUARD(perf);

  ApexInterface iface;
  BusSink sink;
  SinkResolver resolver(&sink);
  iface.setComponentResolver(&resolver);
  constexpr std::uint32_t DST_UID = 0x006500;
  (void)iface.allocateQueues(DST_UID);

  std::array<std::uint8_t, 64> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }

  std::uint64_t posted = 0;
  std::uint64_t refused = 0;
  auto fn = [&]() {
    if (iface.postInternalCommand(0x000100, DST_UID, 0x0001, {payload.data(), payload.size()})) {
      ++posted;
    } else {
      ++refused;
    }
    (void)iface.drainCommandsToComponents();
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "InternalBus_PostAndDeliverCommand_64B");

  EXPECT_EQ(refused, 0U);
  EXPECT_EQ(sink.handled, posted);
}

/** @brief One telemetry message of 128 bytes: post, encode at the boundary, release. */
PERF_TEST(InternalBusPerf, PostAndDrainTelemetry) {
  UB_PERF_GUARD(perf);

  ApexInterface iface;
  constexpr std::uint32_t SRC_UID = 0x006500;
  (void)iface.allocateQueues(SRC_UID);

  std::array<std::uint8_t, 128> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }

  std::uint64_t refused = 0;
  auto fn = [&]() {
    if (!iface.postInternalTelemetry(SRC_UID, 0x0001, {payload.data(), payload.size()})) {
      ++refused;
    }
    iface.drainTelemetryOutboxes();
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "InternalBus_PostAndDrainTelemetry_128B");

  EXPECT_EQ(refused, 0U);
  // The drain counts a frame only when its encode succeeded.
  EXPECT_EQ(iface.stats().telemetryFrames.load(), iface.stats().internalTelemetrySent.load())
      << "a posted message was not framed";
}

/** @brief One 32-byte command shared by four recipients: post, deliver four times, release. */
PERF_TEST(InternalBusPerf, MulticastCommand4) {
  UB_PERF_GUARD(perf);

  ApexInterface iface;
  BusSink sink;
  SinkResolver resolver(&sink);
  iface.setComponentResolver(&resolver);
  std::array<std::uint32_t, 4> targets = {0x006500, 0x006600, 0x006700, 0x006800};
  for (auto uid : targets) {
    (void)iface.allocateQueues(uid);
  }

  std::array<std::uint8_t, 32> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }

  std::uint64_t queued = 0;
  std::uint64_t calls = 0;
  auto fn = [&]() {
    queued += iface.postMulticastCommand(0x000100, {targets.data(), targets.size()}, 0x0001,
                                         {payload.data(), payload.size()});
    ++calls;
    (void)iface.drainCommandsToComponents();
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "InternalBus_Multicast_4Targets_32B");

  EXPECT_EQ(queued, calls * targets.size());
  EXPECT_EQ(sink.handled, queued);
}

/** @brief One 16-byte command broadcast to eight recipients: post, deliver eight times, release. */
PERF_TEST(InternalBusPerf, BroadcastCommand8) {
  UB_PERF_GUARD(perf);

  ApexInterface iface;
  BusSink sink;
  SinkResolver resolver(&sink);
  iface.setComponentResolver(&resolver);
  std::array<std::uint32_t, 9> uids = {0x000100, 0x006500, 0x006600, 0x006601, 0x006700,
                                       0x006800, 0x006900, 0x006A00, 0x006B00};
  for (auto uid : uids) {
    (void)iface.allocateQueues(uid);
  }

  std::array<std::uint8_t, 16> payload{};

  std::uint64_t queued = 0;
  std::uint64_t calls = 0;
  auto fn = [&]() {
    // Broadcast from uids[0]: it reaches the other eight.
    queued += iface.postBroadcastCommand(uids[0], 0x0001, {payload.data(), payload.size()});
    ++calls;
    (void)iface.drainCommandsToComponents();
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "InternalBus_Broadcast_8Targets_16B");

  EXPECT_EQ(queued, calls * (uids.size() - 1U));
  EXPECT_EQ(sink.handled, queued);
}

/* ----------------------------- APROTO Codec Benchmarks ----------------------------- */

/** @brief Benchmark APROTO header-only encoding. */
PERF_TEST(AprotoCodecPerf, EncodeHeaderOnly) {
  UB_PERF_GUARD(perf);

  std::array<std::uint8_t, 64> buf{};
  aproto::AprotoHeader hdr = aproto::buildHeader(PACKET_UID, 0x0001, 0, 0);

  std::size_t failed = 0;
  std::size_t written = 0;
  auto fn = [&]() {
    failed += static_cast<std::size_t>(aproto::encodePacket(hdr, {}, {buf.data(), buf.size()},
                                                            written) != aproto::Status::SUCCESS);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "APROTO_EncodeHeaderOnly");

  EXPECT_EQ(failed, 0U) << "an encode was refused";
  expectPacket(buf.data(), written, nullptr, 0);
}

/** @brief Benchmark APROTO header-only decoding. */
PERF_TEST(AprotoCodecPerf, DecodeHeaderOnly) {
  UB_PERF_GUARD(perf);

  std::array<std::uint8_t, 64> buf{};
  std::size_t written = 0;
  ASSERT_EQ(aproto::encodePacket(aproto::buildHeader(PACKET_UID, 0x0001, 42, 0), {},
                                 {buf.data(), buf.size()}, written),
            aproto::Status::SUCCESS);
  apex::compat::rospan<std::uint8_t> inSpan{buf.data(), written};

  std::size_t failed = 0;
  aproto::PacketView view{};
  auto fn = [&]() {
    view = aproto::PacketView{};
    failed +=
        static_cast<std::size_t>(aproto::createPacketView(inSpan, view) != aproto::Status::SUCCESS);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "APROTO_DecodeHeaderOnly");

  EXPECT_EQ(failed, 0U) << "a decode was refused";
  EXPECT_EQ(view.header.fullUid, PACKET_UID);
  EXPECT_EQ(view.header.sequence, 42U);
  EXPECT_TRUE(view.payload.empty());
}

/** @brief Benchmark APROTO encode + decode round-trip with 64B payload. */
PERF_TEST(AprotoCodecPerf, RoundTrip64B) {
  UB_PERF_GUARD(perf);

  std::array<std::uint8_t, 128> buf{};
  std::array<std::uint8_t, 64> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }

  std::size_t failed = 0;
  aproto::PacketView view{};
  auto fn = [&]() {
    aproto::AprotoHeader hdr = aproto::buildHeader(PACKET_UID, 0x0001, 0, 64);
    std::size_t written = 0;
    failed += static_cast<std::size_t>(aproto::encodePacket(hdr, {payload.data(), payload.size()},
                                                            {buf.data(), buf.size()},
                                                            written) != aproto::Status::SUCCESS);
    view = aproto::PacketView{};
    failed += static_cast<std::size_t>(aproto::createPacketView({buf.data(), written}, view) !=
                                       aproto::Status::SUCCESS);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "APROTO_RoundTrip_64B");

  EXPECT_EQ(failed, 0U) << "an encode or a decode was refused";
  EXPECT_EQ(view.header.fullUid, PACKET_UID);
  ASSERT_EQ(view.payload.size(), payload.size());
  EXPECT_EQ(std::memcmp(view.payload.data(), payload.data(), payload.size()), 0);
}

/** @brief Benchmark APROTO encode with 1KB payload (data copy dominated). */
PERF_TEST(AprotoCodecPerf, Encode1KB) {
  UB_PERF_GUARD(perf);

  std::array<std::uint8_t, 2048> buf{};
  std::array<std::uint8_t, 1024> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }

  aproto::AprotoHeader hdr = aproto::buildHeader(PACKET_UID, 0x0001, 0, 1024);

  std::size_t failed = 0;
  std::size_t written = 0;
  auto fn = [&]() {
    failed += static_cast<std::size_t>(aproto::encodePacket(hdr, {payload.data(), payload.size()},
                                                            {buf.data(), buf.size()},
                                                            written) != aproto::Status::SUCCESS);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "APROTO_Encode_1KB");

  EXPECT_EQ(failed, 0U) << "an encode was refused";
  expectPacket(buf.data(), written, payload.data(), payload.size());
}

/* ----------------------------- SLIP Framing Benchmarks ----------------------------- */

/** @brief Benchmark SLIP encoding of 22-byte APROTO packet (header + 8B payload). */
PERF_TEST(SlipFramingPerf, EncodeSmallPacket) {
  UB_PERF_GUARD(perf);

  std::array<std::uint8_t, 64> packet{};
  std::array<std::uint8_t, 8> payload{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  const std::size_t PACKET_LEN =
      buildTestPacket(packet.data(), packet.size(), payload.data(), payload.size());
  std::array<std::uint8_t, 256> frameBuf{};

  std::size_t failed = 0;
  std::size_t framed = 0;
  auto fn = [&]() {
    const auto R = apex::protocols::slip::encode({packet.data(), PACKET_LEN}, frameBuf.data(),
                                                 frameBuf.size());
    failed += static_cast<std::size_t>(R.status != apex::protocols::slip::Status::OK);
    framed = static_cast<std::size_t>(R.bytesProduced);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "SLIP_Encode_22B_Packet");

  EXPECT_EQ(failed, 0U) << "a frame was not encoded";
  expectFrame(frameBuf.data(), framed, packet.data(), PACKET_LEN);
}

/** @brief Benchmark SLIP decode of framed APROTO packet. */
PERF_TEST(SlipFramingPerf, DecodeSmallPacket) {
  UB_PERF_GUARD(perf);

  std::array<std::uint8_t, 8> payload{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  std::array<std::uint8_t, 256> frameBuf{};
  const std::size_t FRAME_LEN =
      buildFramedPacket(frameBuf.data(), frameBuf.size(), payload.data(), payload.size());
  std::array<std::uint8_t, 128> decodeBuf{};

  std::size_t failed = 0;
  std::size_t decoded = 0;
  auto fn = [&]() {
    apex::protocols::slip::DecodeState st;
    apex::protocols::slip::DecodeConfig cfg;
    const auto R = apex::protocols::slip::decodeChunk(st, cfg, {frameBuf.data(), FRAME_LEN},
                                                      decodeBuf.data(), decodeBuf.size());
    failed += static_cast<std::size_t>(!R.frameCompleted);
    decoded = static_cast<std::size_t>(R.bytesProduced);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "SLIP_Decode_22B_Packet");

  EXPECT_EQ(failed, 0U) << "a frame was not decoded to its end";
  expectPacket(decodeBuf.data(), decoded, payload.data(), payload.size());
}

/* ----------------------------- End-to-End Benchmarks ----------------------------- */

/** @brief Full RX pipeline: SLIP decode -> APROTO parse -> buffer acquire + copy. */
PERF_TEST(InterfacePerf, RxPipeline) {
  UB_PERF_GUARD(perf);

  BufferPool pool(128, 4096);

  // Pre-build a SLIP-framed APROTO command packet.
  std::array<std::uint8_t, 64> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }
  std::array<std::uint8_t, 512> frameBuf{};
  const std::size_t FRAME_LEN =
      buildFramedPacket(frameBuf.data(), frameBuf.size(), payload.data(), payload.size());

  std::array<std::uint8_t, 256> decodeBuf{};

  std::size_t failed = 0;
  std::size_t copied = 0;
  auto fn = [&]() {
    // 1. SLIP decode
    apex::protocols::slip::DecodeState st;
    apex::protocols::slip::DecodeConfig cfg;
    auto slipR = apex::protocols::slip::decodeChunk(st, cfg, {frameBuf.data(), FRAME_LEN},
                                                    decodeBuf.data(), decodeBuf.size());

    // 2. APROTO parse
    aproto::PacketView view{};
    const std::size_t DECODED_LEN = static_cast<std::size_t>(slipR.bytesProduced);
    failed += static_cast<std::size_t>(
        !slipR.frameCompleted ||
        aproto::createPacketView({decodeBuf.data(), DECODED_LEN}, view) != aproto::Status::SUCCESS);

    // 3. Buffer acquire + payload copy (what routeToComponent does)
    MessageBuffer* buf = pool.acquire(view.payload.size());
    if (buf != nullptr) {
      if (!view.payload.empty()) {
        std::memcpy(buf->data, view.payload.data(), view.payload.size());
      }
      buf->length = view.payload.size();
      buf->fullUid = view.header.fullUid;
      buf->opcode = view.header.opcode;
      buf->sequence = view.header.sequence;
      copied = buf->length;
      pool.release(buf);
    } else {
      ++failed;
    }
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "Interface_RxPipeline_64B");

  EXPECT_EQ(failed, 0U) << "a frame was not decoded, parsed and copied into a buffer";
  EXPECT_EQ(copied, payload.size());
  EXPECT_EQ(pool.available(), pool.size());
  // What the last run decoded is the packet that was framed.
  apex::protocols::slip::DecodeState st;
  apex::protocols::slip::DecodeConfig cfg;
  const auto LAST = apex::protocols::slip::decodeChunk(st, cfg, {frameBuf.data(), FRAME_LEN},
                                                       decodeBuf.data(), decodeBuf.size());
  expectPacket(decodeBuf.data(), static_cast<std::size_t>(LAST.bytesProduced), payload.data(),
               payload.size());
}

/** @brief Full TX pipeline: buffer read -> APROTO encode -> SLIP frame. */
PERF_TEST(InterfacePerf, TxPipeline) {
  UB_PERF_GUARD(perf);

  BufferPool pool(128, 4096);

  // Pre-fill a telemetry buffer.
  MessageBuffer* tlmBuf = pool.acquire(128);
  ASSERT_NE(tlmBuf, nullptr);
  for (std::size_t i = 0; i < 128; ++i) {
    tlmBuf->data[i] = static_cast<std::uint8_t>(i);
  }
  tlmBuf->length = 128;
  tlmBuf->fullUid = 0x006500;
  tlmBuf->opcode = 0x0001;
  tlmBuf->sequence = 42;

  std::array<std::uint8_t, 4096> responseBuf{};
  std::array<std::uint8_t, 4096> frameBuf{};

  std::size_t failed = 0;
  std::size_t packetLen = 0;
  std::size_t framed = 0;
  auto fn = [&]() {
    // 1. APROTO encode (what drainTelemetryOutboxes does)
    const aproto::AprotoHeader HDR =
        aproto::buildHeader(tlmBuf->fullUid, tlmBuf->opcode, tlmBuf->sequence,
                            static_cast<std::uint16_t>(tlmBuf->length), true, false, false);
    std::size_t bytesWritten = 0;
    failed +=
        static_cast<std::size_t>(aproto::encodePacket(HDR, {tlmBuf->data, tlmBuf->length},
                                                      {responseBuf.data(), responseBuf.size()},
                                                      bytesWritten) != aproto::Status::SUCCESS);

    // 2. SLIP frame
    const auto R = apex::protocols::slip::encode({responseBuf.data(), bytesWritten},
                                                 frameBuf.data(), frameBuf.size());
    failed += static_cast<std::size_t>(R.status != apex::protocols::slip::Status::OK);
    packetLen = bytesWritten;
    framed = static_cast<std::size_t>(R.bytesProduced);
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "Interface_TxPipeline_128B");

  EXPECT_EQ(failed, 0U) << "a message was not encoded and framed";
  expectPacket(responseBuf.data(), packetLen, tlmBuf->data, tlmBuf->length);
  expectFrame(frameBuf.data(), framed, responseBuf.data(), packetLen);
  pool.release(tlmBuf);
  EXPECT_EQ(pool.available(), pool.size());
}

/** @brief Full internal bus round-trip: post command -> queue -> drain -> dispatch. */
PERF_TEST(InterfacePerf, InternalBusRoundTrip) {
  UB_PERF_GUARD(perf);

  // Simulate the full path using raw pool + queue (without socket overhead).
  BufferPool pool(128, 4096);
  apex::concurrency::LockFreeQueue<MessageBuffer*> cmdInbox(64);

  std::array<std::uint8_t, 64> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }

  std::size_t lost = 0;
  auto fn = [&]() {
    // 1. Post: acquire + copy + push (what postInternalCommand does)
    MessageBuffer* buf = pool.acquire(payload.size());
    if (buf == nullptr) {
      ++lost;
      return;
    }
    std::memcpy(buf->data, payload.data(), payload.size());
    buf->length = payload.size();
    buf->fullUid = 0x006500;
    buf->opcode = 0x0001;
    buf->sequence = 0;
    buf->internalOrigin = true;
    lost += static_cast<std::size_t>(!cmdInbox.tryPush(buf));

    // 2. Drain: pop + read metadata + release (what drainCommandsToComponents does)
    MessageBuffer* out = nullptr;
    if (cmdInbox.tryPop(out)) {
      // Simulate handleCommand: read opcode + payload
      volatile auto op = out->opcode;
      volatile auto len = out->length;
      (void)op;
      (void)len;
      pool.release(out);
    } else {
      ++lost;
    }
  };

  perf.warmup(fn);
  perf.throughputLoop(fn, "InternalBus_FullRoundTrip_64B");

  EXPECT_EQ(lost, 0U) << "a command did not make the trip through the inbox";
  EXPECT_EQ(pool.available(), pool.size());
  EXPECT_EQ(cmdInbox.sizeApprox(), 0U);
}

/* ----------------------------- TX Wire Boundary ----------------------------- */

namespace {

/// A core of its own for the client thread of a loopback fixture.
///
/// A client left on the sending thread's core is run by the scheduler in one of two ways:
/// it preempts the sender at every wake, which is cheaper than a wake on another core, or it
/// waits while the sender goes on writing, until the socket is full and a nonblocking write is
/// refused. Which of the two a run gets is the scheduler's choice, so a row read at two levels
/// from run to run and a chain case now and then lost frames. The rows are measured with the
/// two threads on different cores, which is one arrangement a deployment can have.
///
/// The constructing thread gives up the highest core it may run on and the client binds itself
/// to that core; the destructor gives the core back and fails the running test if it cannot.
/// A thread allowed one CPU has none to give up: the placement is SHARED, and a case skips
/// instead of publishing a row that reads like one measured apart, since the harness names a
/// row by its case alone. An affinity call that is refused is no placement at all.
class ClientCore {
public:
  /// Where the two threads of a fixture run.
  enum class Placement : std::uint8_t {
    APART,  ///< The client has a core the sender may not run on.
    SHARED, ///< One CPU is allowed, so the client and the sender share it.
    FAILED  ///< An affinity call was refused: nothing is known of where they run.
  };

  using ReadCpus = int (*)(pid_t, std::size_t, cpu_set_t*);
  using WriteCpus = int (*)(pid_t, std::size_t, const cpu_set_t*);

  /// The two calls are parameters so that a check can refuse either.
  explicit ClientCore(ReadCpus readCpus = ::sched_getaffinity,
                      WriteCpus writeCpus = ::sched_setaffinity) noexcept
      : readCpus_(readCpus), writeCpus_(writeCpus) {
    CPU_ZERO(&callerSet_);
    if (readCpus_(0, sizeof(callerSet_), &callerSet_) != 0 || CPU_COUNT(&callerSet_) < 1) {
      refused_ = "reading the CPUs the sender may run on";
      return;
    }
    if (CPU_COUNT(&callerSet_) == 1) {
      placement_ = Placement::SHARED;
      return;
    }
    int highest = -1;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
      if (CPU_ISSET(cpu, &callerSet_)) {
        highest = cpu;
      }
    }
    cpu_set_t rest = callerSet_;
    CPU_CLR(highest, &rest);
    if (writeCpus_(0, sizeof(rest), &rest) != 0) {
      refused_ = "taking the sender off the client's core";
      return;
    }
    core_ = highest;
    placement_ = Placement::APART;
  }

  ~ClientCore() {
    if (placement_ != Placement::APART) {
      return;
    }
    cpu_set_t now;
    CPU_ZERO(&now);
    if (writeCpus_(0, sizeof(callerSet_), &callerSet_) != 0 ||
        readCpus_(0, sizeof(now), &now) != 0 || !CPU_EQUAL(&now, &callerSet_)) {
      ADD_FAILURE() << "the sender did not get its CPUs back";
    }
  }

  ClientCore(const ClientCore&) = delete;
  ClientCore& operator=(const ClientCore&) = delete;

  /// Called by the client thread before it reads.
  void bindCallingThread() noexcept {
    if (placement_ != Placement::APART) {
      return;
    }
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(core_, &one);
    cpu_set_t now;
    CPU_ZERO(&now);
    clientBound_.store(writeCpus_(0, sizeof(one), &one) == 0 &&
                           readCpus_(0, sizeof(now), &now) == 0 && CPU_EQUAL(&now, &one),
                       std::memory_order_release);
  }

  [[nodiscard]] Placement placement() const noexcept { return placement_; }

  /// Why a case skips on a SHARED placement.
  static constexpr const char* SHARED_SKIP =
      "one CPU allowed: the client and the sender would share it, which is not the arrangement "
      "this row is measured in";

  /// Before the runs: no affinity call was refused, so the placement is APART or SHARED.
  [[nodiscard]] ::testing::AssertionResult placed() const {
    if (placement_ == Placement::FAILED) {
      return ::testing::AssertionFailure() << refused_ << " was refused";
    }
    return ::testing::AssertionSuccess();
  }

  /// After the runs, called by the constructing thread: the client is bound to the core set
  /// aside and nowhere else, and this thread may not run there. A SHARED placement holds as it
  /// is.
  [[nodiscard]] ::testing::AssertionResult held() const {
    if (placement_ != Placement::APART) {
      return placed();
    }
    if (!clientBound_.load(std::memory_order_acquire)) {
      return ::testing::AssertionFailure() << "the client is not bound to CPU " << core_;
    }
    cpu_set_t now;
    CPU_ZERO(&now);
    if (readCpus_(0, sizeof(now), &now) != 0 || CPU_ISSET(core_, &now)) {
      return ::testing::AssertionFailure() << "the sender may run on the client's CPU " << core_;
    }
    return ::testing::AssertionSuccess();
  }

private:
  ReadCpus readCpus_;
  WriteCpus writeCpus_;
  cpu_set_t callerSet_{};
  int core_{-1};
  Placement placement_{Placement::FAILED};
  const char* refused_{""};
  std::atomic<bool> clientBound_{false};
};

/// Loopback TCP pair with a discard reader: the syscall boundary the
/// in-memory pipeline tests deliberately exclude. TCP_NODELAY on the
/// writer so Nagle does not synthesize batching the code did not do.
struct LoopbackTx {
  ClientCore clientCore;
  int writeFd{-1};
  int readFd{-1};
  std::thread reader;
  std::atomic<bool> stop{false};

  bool init() noexcept {
    const int LISTEN_FD = ::socket(AF_INET, SOCK_STREAM, 0);
    if (LISTEN_FD < 0) {
      return false;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(LISTEN_FD, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(LISTEN_FD, 1) != 0) {
      ::close(LISTEN_FD);
      return false;
    }
    socklen_t len = sizeof(addr);
    ::getsockname(LISTEN_FD, reinterpret_cast<sockaddr*>(&addr), &len);
    writeFd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (writeFd < 0 || ::connect(writeFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      ::close(LISTEN_FD);
      return false;
    }
    readFd = ::accept(LISTEN_FD, nullptr, nullptr);
    ::close(LISTEN_FD);
    if (readFd < 0) {
      return false;
    }
    const int ONE = 1;
    ::setsockopt(writeFd, IPPROTO_TCP, TCP_NODELAY, &ONE, sizeof(ONE));
    reader = std::thread([this]() {
      clientCore.bindCallingThread();
      std::array<std::uint8_t, 1 << 16> sink{};
      while (!stop.load(std::memory_order_acquire)) {
        const ssize_t N = ::recv(readFd, sink.data(), sink.size(), 0);
        if (N <= 0) {
          break;
        }
      }
    });
    return true;
  }

  ~LoopbackTx() {
    // shutdown() unblocks the reader's recv(); join BEFORE close so no
    // thread touches an fd another thread is closing.
    stop.store(true, std::memory_order_release);
    if (writeFd >= 0) {
      ::shutdown(writeFd, SHUT_RDWR);
    }
    if (readFd >= 0) {
      ::shutdown(readFd, SHUT_RDWR);
    }
    if (reader.joinable()) {
      reader.join();
    }
    if (writeFd >= 0) {
      ::close(writeFd);
    }
    if (readFd >= 0) {
      ::close(readFd);
    }
  }
};

/// One SLIP-framed 128 B telemetry packet, encoded once.
std::vector<std::uint8_t> makeWireFrame() {
  std::array<std::uint8_t, 128> payload{};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }
  const aproto::AprotoHeader HDR =
      aproto::buildHeader(0x006500, 0x0001, 42, payload.size(), true, false, false);
  std::array<std::uint8_t, 512> pkt{};
  std::size_t pktLen = 0;
  EXPECT_EQ(
      aproto::encodePacket(HDR, {payload.data(), payload.size()}, {pkt.data(), pkt.size()}, pktLen),
      aproto::Status::SUCCESS);
  std::array<std::uint8_t, 1024> framed{};
  const auto SLIP_RESULT =
      apex::protocols::slip::encode({pkt.data(), pktLen}, framed.data(), framed.size());
  EXPECT_EQ(SLIP_RESULT.status, apex::protocols::slip::Status::OK);
  return {framed.begin(), framed.begin() + static_cast<std::ptrdiff_t>(SLIP_RESULT.bytesProduced)};
}

} // namespace

/** @brief The shipped shape: one write() syscall per frame. */
PERF_TEST(InterfacePerf, TxWirePerFrameWrite) {
  UB_PERF_GUARD(perf);
  LoopbackTx wire;
  ASSERT_TRUE(wire.clientCore.placed());
  if (wire.clientCore.placement() == ClientCore::Placement::SHARED) {
    GTEST_SKIP() << ClientCore::SHARED_SKIP;
  }
  ASSERT_TRUE(wire.init());
  const std::vector<std::uint8_t> FRAME = makeWireFrame();

  ASSERT_FALSE(FRAME.empty());
  const auto WHOLE = static_cast<ssize_t>(FRAME.size());

  std::size_t shortWrites = 0;
  auto fn = [&]() {
    shortWrites += static_cast<std::size_t>(
        ::send(wire.writeFd, FRAME.data(), FRAME.size(), MSG_NOSIGNAL) != WHOLE);
  };
  perf.throughputLoop(fn, "Interface_TxWire_PerFrameWrite_128B");

  EXPECT_EQ(shortWrites, 0U) << "a write did not take the whole frame";
  EXPECT_TRUE(wire.clientCore.held());
}

/** @brief The batched alternative: 64 frames coalesced into one write(). */
PERF_TEST(InterfacePerf, TxWireBatchedWrite64) {
  UB_PERF_GUARD(perf);
  LoopbackTx wire;
  ASSERT_TRUE(wire.clientCore.placed());
  if (wire.clientCore.placement() == ClientCore::Placement::SHARED) {
    GTEST_SKIP() << ClientCore::SHARED_SKIP;
  }
  ASSERT_TRUE(wire.init());
  const std::vector<std::uint8_t> FRAME = makeWireFrame();
  std::vector<std::uint8_t> batch;
  for (int i = 0; i < 64; ++i) {
    batch.insert(batch.end(), FRAME.begin(), FRAME.end());
  }

  // Per-op time divides by 64 for the per-frame comparison; the
  // summary line reports batch calls, ops_per_lambda converts.
  ASSERT_FALSE(batch.empty());
  const auto WHOLE = static_cast<ssize_t>(batch.size());

  std::size_t shortWrites = 0;
  auto fn = [&]() {
    shortWrites += static_cast<std::size_t>(
        ::send(wire.writeFd, batch.data(), batch.size(), MSG_NOSIGNAL) != WHOLE);
  };
  perf.throughputLoop(fn, "Interface_TxWire_BatchedWrite_64x128B");

  EXPECT_EQ(shortWrites, 0U) << "a write did not take the whole batch";
  EXPECT_TRUE(wire.clientCore.held());
}

/* ----------------------------- Client Core Placement ----------------------------- */

namespace {

/// Affinity calls a check hands to a ClientCore: the real ones, with one write refused.
struct RefusingCpus {
  static inline int writes = 0;       ///< Writes made since arm().
  static inline int refusedWrite = 0; ///< Which write is refused, counted from 1; 0 for none.

  static void arm(int refused) noexcept {
    writes = 0;
    refusedWrite = refused;
  }
  static int read(pid_t, std::size_t, cpu_set_t*) { return -1; }
  static int write(pid_t pid, std::size_t size, const cpu_set_t* set) {
    return (++writes == refusedWrite) ? -1 : ::sched_setaffinity(pid, size, set);
  }
};

/// The CPUs the calling thread may run on.
cpu_set_t allowedCpus() {
  cpu_set_t set;
  CPU_ZERO(&set);
  EXPECT_EQ(::sched_getaffinity(0, sizeof(set), &set), 0);
  return set;
}

/// Runs a check on a thread of its own, so the CPUs it leaves the thread with end with it.
template <typename Check> void onAThreadOfItsOwn(Check check) { std::thread(check).join(); }

/// A ClientCore whose sender loses its CPUs at the third write: the constructor's, the
/// client's, then the destructor's.
void destroyAClientCoreThatCannotGiveBack() {
  RefusingCpus::arm(3);
  ClientCore core(::sched_getaffinity, RefusingCpus::write);
  std::thread([&core] { core.bindCallingThread(); }).join();
}

} // namespace

/** @test A refused affinity call is no placement: a case asks placed() before it measures and
 * held() after, and both fail. */
TEST(InterfacePerfSetup, ClientCoreReportsARefusedAffinityCall) {
  onAThreadOfItsOwn([] {
    const cpu_set_t BEFORE = allowedCpus();
    {
      ClientCore core(RefusingCpus::read, ::sched_setaffinity);
      EXPECT_EQ(core.placement(), ClientCore::Placement::FAILED);
      EXPECT_FALSE(core.placed());
      EXPECT_FALSE(core.held());
    }
    if (CPU_COUNT(&BEFORE) < 2) {
      return; // One CPU: no write is made, so none can be refused.
    }
    {
      RefusingCpus::arm(1);
      ClientCore core(::sched_getaffinity, RefusingCpus::write);
      EXPECT_EQ(core.placement(), ClientCore::Placement::FAILED);
      EXPECT_FALSE(core.placed());
      EXPECT_FALSE(core.held());
    }
    {
      RefusingCpus::arm(2);
      ClientCore core(::sched_getaffinity, RefusingCpus::write);
      EXPECT_TRUE(core.placed());
      std::thread([&core] { core.bindCallingThread(); }).join();
      EXPECT_FALSE(core.held()); // The client's own write was the refused one.
    }
    const cpu_set_t AFTER = allowedCpus();
    EXPECT_TRUE(CPU_EQUAL(&BEFORE, &AFTER));

    EXPECT_NONFATAL_FAILURE(destroyAClientCoreThatCannotGiveBack(), "did not get its CPUs back");
  });
}

/** @test With one CPU allowed the two threads share it, which is a placement and no error. */
TEST(InterfacePerfSetup, ClientCoreOnOneCpuIsShared) {
  onAThreadOfItsOwn([] {
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(::sched_getcpu(), &one);
    ASSERT_EQ(::sched_setaffinity(0, sizeof(one), &one), 0);

    ClientCore core;
    EXPECT_EQ(core.placement(), ClientCore::Placement::SHARED);
    EXPECT_TRUE(core.placed());
    std::thread([&core] { core.bindCallingThread(); }).join();
    EXPECT_TRUE(core.held());
    const cpu_set_t AFTER = allowedCpus();
    EXPECT_TRUE(CPU_EQUAL(&one, &AFTER));
  });
}

/** @test With two CPUs or more the client is bound to one the sender may not run on, a client
 * that never bound itself is not held, and the sender gets its CPUs back. */
TEST(InterfacePerfSetup, ClientCoreSetsACoreApartAndGivesItBack) {
  onAThreadOfItsOwn([] {
    const cpu_set_t BEFORE = allowedCpus();
    if (CPU_COUNT(&BEFORE) < 2) {
      return; // Covered by the one-CPU case.
    }
    {
      ClientCore core;
      EXPECT_EQ(core.placement(), ClientCore::Placement::APART);
      EXPECT_FALSE(core.held()); // No client has bound itself yet.

      const cpu_set_t SENDER = allowedCpus();
      EXPECT_EQ(CPU_COUNT(&SENDER), CPU_COUNT(&BEFORE) - 1);

      int clientCpus = 0;
      bool clientOffTheSender = false;
      std::thread([&] {
        core.bindCallingThread();
        const cpu_set_t CLIENT = allowedCpus();
        clientCpus = CPU_COUNT(&CLIENT);
        clientOffTheSender = !CPU_ISSET(::sched_getcpu(), &SENDER);
      }).join();
      EXPECT_EQ(clientCpus, 1);
      EXPECT_TRUE(clientOffTheSender);
      EXPECT_TRUE(core.held());

      // A sender let back onto the client's CPU during the runs is not held apart.
      ASSERT_EQ(::sched_setaffinity(0, sizeof(BEFORE), &BEFORE), 0);
      EXPECT_FALSE(core.held());
    }
    const cpu_set_t AFTER = allowedCpus();
    EXPECT_TRUE(CPU_EQUAL(&BEFORE, &AFTER));
  });
}

/* ----------------------------- Real TX Chain ----------------------------- */

namespace {

/// The genuine transmit machinery under harness control: a configured
/// ApexInterface on loopback TCP with a counting reader. One "burst"
/// models one telemetry tick: N postInternalTelemetry calls through
/// the real outbox, the task-thread drain into the TX pipe, and the
/// external-I/O flush to the socket.
///
/// The reader is the client. It counts the bytes it takes off the socket
/// and the frame delimiters among them, on its own thread, so what reached
/// the wire is known without asking the interface.
struct TxChain {
  /// Delimiters the interface writes around each packet: one before, one after. SLIP escapes
  /// the delimiter's value inside a packet, so every one on the wire is a frame's edge.
  static constexpr std::uint64_t ENDS_PER_FRAME = 2;

  ClientCore clientCore;
  system_core::interface::ApexInterface iface;
  int clientFd{-1};
  std::thread reader;
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> wireBytes{0}; ///< Bytes the client has received.
  std::atomic<std::uint64_t> wireEnds{0};  ///< Frame delimiters among them.
  std::uint64_t offered{0};                ///< Messages posted, counted here.
  std::uint32_t uid{0x00D000};

  bool init(std::uint16_t port) noexcept {
    system_core::interface::ApexInterfaceTunables tun{};
    std::snprintf(tun.host.data(), tun.host.size(), "127.0.0.1");
    tun.port = port;
    tun.framing = system_core::interface::FramingType::SLIP;
    if (iface.configure(tun) != system_core::interface::Status::SUCCESS) {
      return false;
    }
    if (iface.allocateQueues(uid) == nullptr) {
      return false;
    }
    iface.freezeQueues();

    clientFd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (clientFd < 0 ||
        ::connect(clientFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      return false;
    }
    // Let the server accept.
    for (int i = 0; i < 20; ++i) {
      iface.pollSockets(5);
    }
    reader = std::thread([this]() {
      clientCore.bindCallingThread();
      std::array<std::uint8_t, 1 << 16> sink{};
      while (!stop.load(std::memory_order_acquire)) {
        const ssize_t N = ::recv(clientFd, sink.data(), sink.size(), 0);
        if (N <= 0) {
          break;
        }
        wireEnds.fetch_add(static_cast<std::uint64_t>(std::count(sink.begin(), sink.begin() + N,
                                                                 apex::protocols::slip::END)),
                           std::memory_order_relaxed);
        wireBytes.fetch_add(static_cast<std::uint64_t>(N), std::memory_order_relaxed);
      }
    });
    return true;
  }

  /// Posts `frames` messages and counts them as offered.
  void post(std::size_t frames, const std::uint8_t* payload, std::size_t len) noexcept {
    for (std::size_t i = 0; i < frames; ++i) {
      (void)iface.postInternalTelemetry(uid, static_cast<std::uint16_t>(0x0340 + i),
                                        {payload, len});
    }
    offered += frames;
  }

  /// One telemetry tick: post `frames`, drain outboxes, flush wire.
  void burst(std::size_t frames, const std::uint8_t* payload, std::size_t len) noexcept {
    post(frames, payload, len);
    iface.drainTelemetryOutboxes();
    iface.pollSockets(0);
  }

  /// After the runs: every message offered reached the client as a whole frame. A write the
  /// socket took none or part of loses a delimiter, and a frame missing bytes inside is short
  /// of its payload. The client gets a bounded time to take what the last flush sent.
  void expectEveryPostOnTheWire(std::size_t payloadLen) {
    const std::uint64_t ENDS = offered * ENDS_PER_FRAME;
    const auto DEADLINE = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (wireEnds.load(std::memory_order_relaxed) < ENDS &&
           std::chrono::steady_clock::now() < DEADLINE) {
      iface.pollSockets(1);
    }
    EXPECT_NE(offered, 0U);
    EXPECT_TRUE(clientCore.held());
    EXPECT_EQ(wireEnds.load(), ENDS)
        << "Incomplete frame delivery. Discard this timing. Frames dropped: " << iface.txDropCount()
        << "; clients closed at a part-written frame: " << iface.txPartialFrameCloses();
    EXPECT_GE(wireBytes.load(), offered * (payloadLen + ENDS_PER_FRAME))
        << "the client received fewer bytes than the payloads posted";
  }

  /// The interface's own counts after the runs: no post was refused for a full outbox or an
  /// empty pool, and the drain framed every message that was posted.
  void expectEveryPostFramed() const {
    const auto& stats = iface.stats();
    EXPECT_EQ(stats.internalTelemetrySent.load(), offered) << "a post was not taken";
    EXPECT_EQ(stats.tlmQueueOverflows.load(), 0U) << "a post found the outbox or the pool full";
    EXPECT_EQ(stats.telemetryFrames.load(), stats.internalTelemetrySent.load())
        << "a posted message was not framed";
  }

  ~TxChain() {
    // shutdown() unblocks the reader's recv(); join BEFORE close so no
    // thread touches an fd another thread is closing.
    stop.store(true, std::memory_order_release);
    if (clientFd >= 0) {
      ::shutdown(clientFd, SHUT_RDWR);
    }
    if (reader.joinable()) {
      reader.join();
    }
    if (clientFd >= 0) {
      ::close(clientFd);
    }
  }
};

} // namespace

/** @brief Sustained frames/s through the real pool/pipe/flush/write chain. */
PERF_TEST(InterfacePerf, TxChainDrainThroughput32) {
  UB_PERF_GUARD(perf);
  TxChain chain;
  ASSERT_TRUE(chain.clientCore.placed());
  if (chain.clientCore.placement() == ClientCore::Placement::SHARED) {
    GTEST_SKIP() << ClientCore::SHARED_SKIP;
  }
  ASSERT_TRUE(chain.init(6310));
  std::array<std::uint8_t, 128> payload{};

  auto fn = [&]() { chain.burst(32, payload.data(), payload.size()); };
  perf.throughputLoop(fn, "Interface_TxChain_Burst32x128B");
  EXPECT_EQ(chain.iface.txDropCount(), 0U) << "drops while draining every burst";
  chain.expectEveryPostFramed();
  chain.expectEveryPostOnTheWire(payload.size());
}

/** @brief Burst absorption: ticks the pipe must hold when the flush is late.
 *  Eight full 32-frame ticks between flushes models ~8 ms of external-I/O
 *  wake jitter at 1 kHz; the pipe must absorb them without dropping. */
PERF_TEST(InterfacePerf, TxChainBurstAbsorption8Ticks) {
  UB_PERF_GUARD(perf);
  TxChain chain;
  ASSERT_TRUE(chain.clientCore.placed());
  if (chain.clientCore.placement() == ClientCore::Placement::SHARED) {
    GTEST_SKIP() << ClientCore::SHARED_SKIP;
  }
  ASSERT_TRUE(chain.init(6311));
  std::array<std::uint8_t, 128> payload{};

  auto fn = [&]() {
    for (int tick = 0; tick < 8; ++tick) {
      chain.post(32, payload.data(), payload.size());
      chain.iface.drainTelemetryOutboxes(); // outbox -> pipe each tick, no flush
    }
    chain.iface.pollSockets(0); // one late flush for all eight ticks
  };
  perf.throughputLoop(fn, "Interface_TxChain_Absorb8x32");
  EXPECT_EQ(chain.iface.txDropCount(), 0U)
      << "pipe must absorb 8 ticks x 32 frames between flushes";
  chain.expectEveryPostFramed();
  chain.expectEveryPostOnTheWire(payload.size());
}

namespace {

/// Sets this binary's thread default before PERF_MAIN()'s main() parses the flags, so
/// `--threads` overrides it: the contended case with one thread has nobody to contend with.
const bool THREAD_DEFAULT_SET = []() noexcept {
  ub::detail::perfConfigSingleton().threads = 4;
  return true;
}();

} // namespace

PERF_MAIN()
