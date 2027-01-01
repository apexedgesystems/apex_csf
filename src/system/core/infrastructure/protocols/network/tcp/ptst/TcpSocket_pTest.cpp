/**
 * @file TcpSocket_pTest.cpp
 * @brief Performance tests for TCP socket server/client echo operations.
 *
 * Measures:
 *  - Echo round-trip latency at 64 B, 1 KB, and 16 KB
 *  - Write-only throughput (fire-and-forget)
 *  - Multi-client scalability
 *  - Payload size scaling
 *
 * Usage:
 *   ./TcpSocket_PTEST --csv results.csv
 *   ./TcpSocket_PTEST --quick
 *   ./TcpSocket_PTEST --profile perf
 */

#include "src/bench/inc/Perf.hpp"
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketClient.hpp"
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketServer.hpp"
#include "src/utilities/compatibility/inc/compat_span.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace ub = vernier::bench;
using namespace std::chrono_literals;

using apex::protocols::tcp::TCP_CLIENT_SUCCESS;
using apex::protocols::tcp::TCP_SERVER_SUCCESS;
using apex::protocols::tcp::TcpSocketClient;
using apex::protocols::tcp::TcpSocketServer;

/* ----------------------------- Test Fixtures ----------------------------- */

namespace {

/**
 * @brief RAII echo server for performance tests.
 *
 * Runs an event loop thread that echoes received data back to clients. The server tells a
 * client readable once for each arrival, so the callback reads until a read comes back short
 * of its buffer: a payload larger than the buffer is echoed whole. An echo the client's socket
 * does not take whole is counted, and a case checks the count after its runs.
 */
class EchoServerFixture {
public:
  EchoServerFixture(const std::string& ip, const std::string& port) : server_(ip, port) {}

  bool start(std::string& error) {
    uint8_t status = server_.init(error);
    if (status != TCP_SERVER_SUCCESS)
      return false;

    server_.setOnClientReadable(apex::concurrency::Delegate<void, int>{echoCallback, this});

    running_.store(true, std::memory_order_relaxed);
    ioThread_ = std::thread([this]() {
      while (running_.load(std::memory_order_relaxed)) {
        server_.processEvents(50);
      }
    });

    std::this_thread::sleep_for(20ms);
    return true;
  }

  void stop() {
    running_.store(false, std::memory_order_relaxed);
    server_.stop();
    if (ioThread_.joinable())
      ioThread_.join();
  }

  ~EchoServerFixture() { stop(); }

  TcpSocketServer& server() { return server_; }

  /// Echoes of which the client's socket took less than was read.
  std::size_t echoesCutShort() const noexcept { return cutShort_.load(std::memory_order_relaxed); }

private:
  static void echoCallback(void* ctx, int clientfd) noexcept {
    auto* self = static_cast<EchoServerFixture*>(ctx);
    std::array<uint8_t, 4096> buf{};
    for (;;) {
      const ssize_t NREAD = self->server_.read(clientfd, buf, 0);
      if (NREAD <= 0) {
        return;
      }
      apex::compat::bytes_span out(buf.data(), static_cast<size_t>(NREAD));
      if (self->server_.write(clientfd, out) != NREAD) {
        self->cutShort_.fetch_add(1, std::memory_order_relaxed);
      }
      // A read that did not fill the buffer emptied the socket; what comes later is told anew.
      if (static_cast<size_t>(NREAD) < buf.size()) {
        return;
      }
    }
  }

  TcpSocketServer server_;
  std::thread ioThread_;
  std::atomic_bool running_{false};
  std::atomic<std::size_t> cutShort_{0};
};

/// What a case's echoes came to: how many did not come back whole, and the last reason.
struct EchoCount {
  std::size_t failed{0};
  std::string lastError;
};

/// One echo: the whole payload out and as many bytes back, into `echoBuf`. Counts the echo and
/// returns false when the write or a read fails or times out. After a failure the stream no
/// longer lines up with the payloads and every later echo would wait out its timeout, so a
/// case stops echoing at the first one: its figure is then of nothing, and the case fails.
template <typename Buffer>
bool echoOnce(TcpSocketClient& client, const std::vector<uint8_t>& payload, Buffer& echoBuf,
              EchoCount& count) {
  if (count.failed != 0) {
    return false;
  }
  if (client.write(apex::compat::bytes_span(payload.data(), payload.size()), 1000,
                   count.lastError) != static_cast<ssize_t>(payload.size())) {
    ++count.failed;
    return false;
  }
  size_t total = 0;
  while (total < payload.size()) {
    const ssize_t NR = client.read(
        apex::compat::mutable_bytes_span(echoBuf.data() + total, echoBuf.size() - total), 1000,
        count.lastError);
    if (NR <= 0) {
      ++count.failed;
      return false;
    }
    total += static_cast<size_t>(NR);
  }
  return true;
}

/// After a case's runs: every echo came back whole and the server cut none short.
void expectEveryEchoWhole(const EchoCount& count, const EchoServerFixture& server) {
  EXPECT_EQ(count.failed, 0U) << count.lastError;
  EXPECT_EQ(server.echoesCutShort(), 0U);
}

std::vector<uint8_t> generatePayload(size_t size) {
  std::vector<uint8_t> payload(size);
  std::iota(payload.begin(), payload.end(), static_cast<uint8_t>(1));
  return payload;
}

} // namespace

/* ----------------------------- Echo Latency ----------------------------- */

/**
 * @brief TCP echo round-trip latency with small (64 B) payload.
 */
PERF_TEST(TcpSocketPerf, EchoLatencySmall) {
  UB_PERF_GUARD(perf);

  constexpr size_t PAYLOAD_SIZE = 64;
  const std::string IP = "127.0.0.1";
  const std::string PORT = "19100";

  EchoServerFixture server(IP, PORT);
  std::string srvErr;
  ASSERT_TRUE(server.start(srvErr)) << srvErr;

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

  auto payload = generatePayload(PAYLOAD_SIZE);
  std::array<uint8_t, 128> echoBuf{};

  EchoCount echoes;
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles() && echoOnce(client, payload, echoBuf, echoes); ++i) {
    }
  });

  auto result =
      perf.throughputLoop([&] { (void)echoOnce(client, payload, echoBuf, echoes); }, "echo_64B");
  expectEveryEchoWhole(echoes, server);

  std::printf("\n[EchoLatencySmall] %zu bytes\n", PAYLOAD_SIZE);
  std::printf("  Round-trip: %.3f us (median), %.3f us (p10), %.3f us (p90)\n", result.stats.median,
              result.stats.p10, result.stats.p90);
  std::printf("  Throughput: %.0f echo/sec\n", result.callsPerSecond);
  std::printf("  Jitter (CV%%): %.1f%%\n", result.stats.cv * 100);
}

/**
 * @brief TCP echo round-trip latency with medium (1 KB) payload.
 */
PERF_TEST(TcpSocketPerf, EchoLatencyMedium) {
  UB_PERF_GUARD(perf);

  constexpr size_t PAYLOAD_SIZE = 1024;
  const std::string IP = "127.0.0.1";
  const std::string PORT = "19101";

  EchoServerFixture server(IP, PORT);
  std::string srvErr;
  ASSERT_TRUE(server.start(srvErr)) << srvErr;

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

  auto payload = generatePayload(PAYLOAD_SIZE);
  std::vector<uint8_t> echoBuf(PAYLOAD_SIZE * 2);

  EchoCount echoes;
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles() && echoOnce(client, payload, echoBuf, echoes); ++i) {
    }
  });

  ub::MemoryProfile memProfile{
      .bytesRead = PAYLOAD_SIZE,
      .bytesWritten = PAYLOAD_SIZE,
      .bytesAllocated = 0,
  };

  auto result = perf.throughputLoop([&] { (void)echoOnce(client, payload, echoBuf, echoes); },
                                    "echo_1KB", memProfile);
  expectEveryEchoWhole(echoes, server);

  std::printf("\n[EchoLatencyMedium] %zu bytes\n", PAYLOAD_SIZE);
  std::printf("  Round-trip: %.3f us (median), %.3f us (p10), %.3f us (p90)\n", result.stats.median,
              result.stats.p10, result.stats.p90);
  std::printf("  Throughput: %.0f echo/sec, %.2f MB/s\n", result.callsPerSecond,
              (result.callsPerSecond * PAYLOAD_SIZE * 2) / 1e6);
  std::printf("  Jitter (CV%%): %.1f%%\n", result.stats.cv * 100);
}

/**
 * @brief TCP echo round-trip latency with large (16 KB) payload.
 */
PERF_TEST(TcpSocketPerf, EchoLatencyLarge) {
  UB_PERF_GUARD(perf);

  constexpr size_t PAYLOAD_SIZE = static_cast<size_t>(16 * 1024);
  const std::string IP = "127.0.0.1";
  const std::string PORT = "19102";

  EchoServerFixture server(IP, PORT);
  std::string srvErr;
  ASSERT_TRUE(server.start(srvErr)) << srvErr;

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

  auto payload = generatePayload(PAYLOAD_SIZE);
  std::vector<uint8_t> echoBuf(PAYLOAD_SIZE * 2);

  EchoCount echoes;
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles() && echoOnce(client, payload, echoBuf, echoes); ++i) {
    }
  });

  ub::MemoryProfile memProfile{
      .bytesRead = PAYLOAD_SIZE,
      .bytesWritten = PAYLOAD_SIZE,
      .bytesAllocated = 0,
  };

  auto result = perf.throughputLoop([&] { (void)echoOnce(client, payload, echoBuf, echoes); },
                                    "echo_16KB", memProfile);
  expectEveryEchoWhole(echoes, server);

  std::printf("\n[EchoLatencyLarge] %zu bytes\n", PAYLOAD_SIZE);
  std::printf("  Round-trip: %.3f us (median), %.3f us (p10), %.3f us (p90)\n", result.stats.median,
              result.stats.p10, result.stats.p90);
  std::printf("  Throughput: %.0f echo/sec, %.2f MB/s\n", result.callsPerSecond,
              (result.callsPerSecond * PAYLOAD_SIZE * 2) / 1e6);
  std::printf("  Jitter (CV%%): %.1f%%\n", result.stats.cv * 100);
}

/* ----------------------------- Throughput ----------------------------- */

/**
 * @brief RT-safe drain callback context for throughput test.
 */
struct TcpDrainContext {
  TcpSocketServer* server;
};

void tcpDrainCallback(void* ctx, int clientfd) noexcept {
  auto* drainctx = static_cast<TcpDrainContext*>(ctx);
  std::array<uint8_t, 8192> buf{};
  while (drainctx->server->read(clientfd, buf, 0) > 0) {
  }
}

/**
 * @brief Maximum write throughput (fire-and-forget pattern).
 */
PERF_TEST(TcpSocketPerf, WriteThroughput) {
  UB_PERF_GUARD(perf);

  constexpr size_t PAYLOAD_SIZE = 1024;
  const std::string IP = "127.0.0.1";
  const std::string PORT = "19103";

  TcpSocketServer server(IP, PORT);
  std::string srvErr;
  ASSERT_EQ(server.init(srvErr), TCP_SERVER_SUCCESS) << srvErr;

  TcpDrainContext drainCtx{&server};
  server.setOnClientReadable(apex::concurrency::Delegate<void, int>{tcpDrainCallback, &drainCtx});

  std::atomic_bool running{true};
  std::thread ioThread([&]() {
    while (running.load(std::memory_order_relaxed)) {
      server.processEvents(50);
    }
  });
  std::this_thread::sleep_for(20ms);

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

  auto payload = generatePayload(PAYLOAD_SIZE);

  // A write that fails or times out is counted, and the writes stop at the first: each
  // further one would wait out its timeout.
  std::size_t failedWrites = 0;
  std::string writeErr;
  auto writeOnce = [&] {
    if (failedWrites == 0 && client.write(apex::compat::bytes_span(payload.data(), payload.size()),
                                          1000, writeErr) != static_cast<ssize_t>(PAYLOAD_SIZE)) {
      ++failedWrites;
    }
    return failedWrites == 0;
  };

  perf.warmup([&] {
    for (int i = 0; i < perf.cycles() && writeOnce(); ++i) {
    }
  });

  ub::MemoryProfile memProfile{
      .bytesRead = 0,
      .bytesWritten = PAYLOAD_SIZE,
      .bytesAllocated = 0,
  };

  auto result = perf.throughputLoop([&] { (void)writeOnce(); }, "write_1KB", memProfile);
  EXPECT_EQ(failedWrites, 0U) << writeErr;

  std::printf("\n[WriteThroughput] %zu bytes per write\n", PAYLOAD_SIZE);
  std::printf("  Latency: %.3f us (median)\n", result.stats.median);
  std::printf("  Throughput: %.0f writes/sec, %.2f MB/s\n", result.callsPerSecond,
              (result.callsPerSecond * PAYLOAD_SIZE) / 1e6);

  running = false;
  server.stop();
  ioThread.join();
}

/* ----------------------------- Multi-Client ----------------------------- */

/**
 * @brief Server performance under concurrent client load.
 */
PERF_TEST(TcpSocketPerf, MultiClientEcho) {
  UB_PERF_GUARD(perf);

  constexpr size_t PAYLOAD_SIZE = 256;
  constexpr size_t NUM_CLIENTS = 4;
  const std::string IP = "127.0.0.1";
  const std::string PORT = "19104";

  EchoServerFixture server(IP, PORT);
  std::string srvErr;
  ASSERT_TRUE(server.start(srvErr)) << srvErr;

  std::vector<std::unique_ptr<TcpSocketClient>> clients;
  for (size_t i = 0; i < NUM_CLIENTS; ++i) {
    auto client = std::make_unique<TcpSocketClient>(IP, PORT);
    std::string cliErr;
    ASSERT_EQ(client->init(1000, cliErr), TCP_CLIENT_SUCCESS) << "Client " << i << ": " << cliErr;
    clients.push_back(std::move(client));
  }

  auto payload = generatePayload(PAYLOAD_SIZE);
  std::vector<uint8_t> echoBuf(PAYLOAD_SIZE * 2);

  EchoCount echoes;
  perf.warmup([&] {
    for (int i = 0; i < perf.cycles() && echoes.failed == 0; ++i) {
      for (auto& client : clients) {
        (void)echoOnce(*client, payload, echoBuf, echoes);
      }
    }
  });

  size_t clientIdx = 0;
  auto result = perf.throughputLoop(
      [&] {
        auto& client = clients[clientIdx];
        clientIdx = (clientIdx + 1) % NUM_CLIENTS;
        (void)echoOnce(*client, payload, echoBuf, echoes);
      },
      "multi_client");
  expectEveryEchoWhole(echoes, server);

  std::printf("\n[MultiClientEcho] %zu clients, %zu bytes\n", NUM_CLIENTS, PAYLOAD_SIZE);
  std::printf("  Round-trip: %.3f us (median), %.3f us (p10), %.3f us (p90)\n", result.stats.median,
              result.stats.p10, result.stats.p90);
  std::printf("  Aggregate throughput: %.0f echo/sec\n", result.callsPerSecond);
  std::printf("  Jitter (CV%%): %.1f%%\n", result.stats.cv * 100);
}

/* ----------------------------- Payload Scaling ----------------------------- */

/**
 * @brief Latency comparison across payload sizes.
 */
PERF_TEST(TcpSocketPerf, PayloadScaling) {
  UB_PERF_GUARD(perf);

  const std::string IP = "127.0.0.1";
  const std::string PORT = "19105";

  EchoServerFixture server(IP, PORT);
  std::string srvErr;
  ASSERT_TRUE(server.start(srvErr)) << srvErr;

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

  struct TestCase {
    const char* name;
    size_t size;
  };

  std::vector<TestCase> tests = {{"32B", 32},   {"64B", 64},     {"128B", 128},  {"256B", 256},
                                 {"512B", 512}, {"1KB", 1024},   {"2KB", 2048},  {"4KB", 4096},
                                 {"8KB", 8192}, {"16KB", 16384}, {"32KB", 32768}};

  std::printf("\n%-8s %-12s %-15s %-12s\n", "Size", "Latency(us)", "Throughput", "MB/s");
  std::printf("%s\n", std::string(50, '-').c_str());

  for (const auto& test : tests) {
    auto payload = generatePayload(test.size);
    std::vector<uint8_t> echoBuf(test.size * 2);

    EchoCount echoes;
    for (int i = 0; i < 100 && echoOnce(client, payload, echoBuf, echoes); ++i) {
    }

    ub::PerfConfig cfg = ub::detail::getPerfConfig();
    cfg.msgBytes = static_cast<int>(test.size);
    std::string testName = "TcpSocketPerf.PayloadScaling/" + std::string(test.name);
    ub::PerfCase subPerf{testName, cfg};

    auto result = subPerf.throughputLoop([&] { (void)echoOnce(client, payload, echoBuf, echoes); },
                                         test.name);
    EXPECT_EQ(echoes.failed, 0U) << test.name << ": " << echoes.lastError;
    EXPECT_EQ(server.echoesCutShort(), 0U) << test.name;

    double mbPerSec = (result.callsPerSecond * test.size * 2) / 1e6;
    std::printf("%-8s %-12.1f %-15.0f %-12.1f\n", test.name, result.stats.median,
                result.callsPerSecond, mbPerSec);
  }
}

PERF_MAIN()
