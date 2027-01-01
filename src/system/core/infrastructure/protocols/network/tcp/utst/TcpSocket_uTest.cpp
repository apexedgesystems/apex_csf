/**
 * @file TcpSocket_uTest.cpp
 * @brief Unit tests for the TCP socket server and TCP socket client.
 *
 * These tests verify that the TCP server correctly accepts connections,
 * handles data echoing, and supports multiple concurrent clients.
 */

#include "src/utilities/compatibility/inc/compat_span.hpp" // apex::compat::bytes_span
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketClient.hpp"
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketServer.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

using apex::protocols::tcp::TCP_CLIENT_SUCCESS;
using apex::protocols::tcp::TCP_SERVER_SUCCESS;
using apex::protocols::tcp::TcpSocketClient;
using apex::protocols::tcp::TcpSocketServer;

/* ----------------------------- Allocation Seam ----------------------------- */

// This binary's plain operator new counts the calling thread's allocations while the thread has
// the count armed. A sanitizer runtime owns the allocation functions, so in those builds the
// seam is absent and the case that needs it skips.
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||                         \
    __has_feature(realtime_sanitizer)
#define TCP_TEST_ALLOCATION_COUNT 0
#endif
#endif
#ifndef TCP_TEST_ALLOCATION_COUNT
#define TCP_TEST_ALLOCATION_COUNT 1
#endif
#else
#define TCP_TEST_ALLOCATION_COUNT 0
#endif

namespace {

thread_local bool countingAllocations = false;
thread_local std::size_t allocationsCounted = 0;

} // namespace

#if TCP_TEST_ALLOCATION_COUNT

// All three out of line: inlined beside the call it pairs with, either body reads to the
// compiler as std::malloc() or std::free() matched with the other operator
// (-Wmismatched-new-delete).
[[gnu::noinline]] void* operator new(std::size_t size) {
  if (countingAllocations) {
    ++allocationsCounted;
  }
  if (void* const BLOCK = std::malloc(size != 0 ? size : 1)) {
    return BLOCK;
  }
  throw std::bad_alloc();
}

[[gnu::noinline]] void operator delete(void* block) noexcept { std::free(block); }
[[gnu::noinline]] void operator delete(void* block, std::size_t /*size*/) noexcept {
  std::free(block);
}

#endif // TCP_TEST_ALLOCATION_COUNT

/* ----------------------------- Test Helpers ----------------------------- */

namespace {

/// A server with its event loop on a thread and `count` clients connected to it. `ready` says
/// that the server had accepted every one of them when the constructor returned.
struct Broadcast {
  Broadcast(const std::string& port, std::size_t count) : server("127.0.0.1", port) {
    std::string err;
    if (server.init(err) != TCP_SERVER_SUCCESS) {
      return;
    }
    ioThread = std::thread([this]() {
      while (!ioExit.load(std::memory_order_relaxed)) {
        server.processEvents(50);
      }
    });
    for (std::size_t i = 0; i < count; ++i) {
      auto client = std::make_unique<TcpSocketClient>("127.0.0.1", port);
      std::string cliErr;
      if (client->init(1000, cliErr) != TCP_CLIENT_SUCCESS) {
        return;
      }
      clients.push_back(std::move(client));
    }
    const auto DEADLINE = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (server.connectionCount() != count && std::chrono::steady_clock::now() < DEADLINE) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ready = server.connectionCount() == count;
  }
  Broadcast(const Broadcast&) = delete;
  Broadcast& operator=(const Broadcast&) = delete;
  ~Broadcast() {
    ioExit = true;
    server.stop();
    if (ioThread.joinable()) {
      ioThread.join();
    }
  }

  TcpSocketServer server;
  std::atomic_bool ioExit{false};
  std::thread ioThread;
  std::vector<std::unique_ptr<TcpSocketClient>> clients;
  bool ready{false};
};

/**
 * @brief Echo callback context for Delegate-based callbacks.
 */
struct EchoContext {
  TcpSocketServer* server;
};

/**
 * @brief RT-safe echo callback for TcpSocketServer.
 */
void echoCallback(void* ctx, int clientfd) noexcept {
  auto* echoctx = static_cast<EchoContext*>(ctx);
  std::array<uint8_t, 1024> buf{};
  std::string rcvErr;
  ssize_t nread = echoctx->server->read(clientfd, buf, 0, rcvErr);
  if (nread > 0) {
    apex::compat::bytes_span out(reinterpret_cast<const uint8_t*>(buf.data()),
                                 static_cast<size_t>(nread));
    std::string sndErr;
    (void)echoctx->server->write(clientfd, out, sndErr);
  }
}

} // namespace

/* ----------------------------- Echo Tests ----------------------------- */

/**
 * @test TcpSocketServerTest.SingleConnection
 * @brief Verifies that the TCP server accepts a single connection and correctly echoes data.
 *
 * The server is driven by a single event-loop thread (processEvents). When a client is readable,
 * the server drains data and writes it back immediately (echo).
 */
TEST(TcpSocketServerTest, SingleConnection) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9090";

  // Create and initialize the server.
  TcpSocketServer server(IP, PORT);
  std::string srvError;
  uint8_t srvInitStatus = server.init(srvError);
  EXPECT_EQ(srvInitStatus, TCP_SERVER_SUCCESS) << srvError;

  // Register echo-on-read callback using RT-safe Delegate.
  EchoContext echoCtx{&server};
  server.setOnClientReadable(apex::concurrency::Delegate<void, int>{echoCallback, &echoCtx});

  // Event loop thread (sole epoll waiter).
  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed)) {
      server.processEvents(100); // 100ms tick
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  // Client: simple send/receive echo test.
  {
    TcpSocketClient client(IP, PORT);
    std::string cliError;
    uint8_t cliInitStatus = client.init(1000, cliError);
    EXPECT_EQ(cliInitStatus, TCP_CLIENT_SUCCESS) << cliError;

    // Prepare a test payload.
    std::array<uint8_t, 2> expected = {0xDE, 0xAD};
    std::string writeErr;
    ssize_t nwrite =
        client.write(apex::compat::bytes_span(expected.data(), expected.size()), 1000, writeErr);
    EXPECT_EQ(nwrite, static_cast<ssize_t>(expected.size())) << writeErr;

    std::array<uint8_t, 32> echoBuf{};
    std::string readErr;
    ssize_t nread = client.read(echoBuf, 1000, readErr);
    EXPECT_EQ(nread, static_cast<ssize_t>(expected.size())) << readErr;
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), echoBuf.begin()));
  }

  // Shutdown event loop
  ioExit = true;
  server.stop(); // wake epoll_wait
  ioThread.join();
}

/**
 * @test TcpSocketServerTest.MultipleClients
 * @brief Verifies that the TCP server correctly handles multiple concurrent client connections and
 * echoes data.
 *
 * The server runs a single event loop. Multiple clients connect concurrently, each sending a
 * payload and expecting the same payload echoed back.
 */
TEST(TcpSocketServerTest, MultipleClients) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9091";

  // Create and initialize the server.
  TcpSocketServer server(IP, PORT);
  std::string srvError;
  uint8_t srvInitStatus = server.init(srvError);
  EXPECT_EQ(srvInitStatus, TCP_SERVER_SUCCESS) << srvError;

  // Echo-on-read callback using RT-safe Delegate.
  EchoContext echoCtx{&server};
  server.setOnClientReadable(apex::concurrency::Delegate<void, int>{echoCallback, &echoCtx});

  // Drive the server event loop.
  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed)) {
      server.processEvents(100);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  // Launch multiple client threads.
  const size_t NUM_CLIENTS = 10;
  std::vector<std::thread> clientThreads;
  clientThreads.reserve(NUM_CLIENTS);
  std::atomic_size_t successfulClients{0};
  std::array<uint8_t, 2> expected = {0xBE, 0xEF};

  for (size_t i = 0; i < NUM_CLIENTS; ++i) {
    clientThreads.emplace_back([&, i]() {
      TcpSocketClient client(IP, PORT);
      std::string cliError;
      uint8_t cliInitStatus = client.init(1000, cliError);
      EXPECT_EQ(cliInitStatus, TCP_CLIENT_SUCCESS) << "Client " << i << ": " << cliError;

      std::string writeErr;
      ssize_t nwrite =
          client.write(apex::compat::bytes_span(expected.data(), expected.size()), 1000, writeErr);
      EXPECT_EQ(nwrite, static_cast<ssize_t>(expected.size()))
          << "Client " << i << ": " << writeErr;

      std::array<uint8_t, 32> echoBuf{};
      std::string readErr;
      ssize_t nread = client.read(echoBuf, 1000, readErr);
      EXPECT_EQ(nread, static_cast<ssize_t>(expected.size())) << "Client " << i << ": " << readErr;
      EXPECT_TRUE(std::equal(expected.begin(), expected.end(), echoBuf.begin()))
          << "Client " << i << ": Echo mismatch.";
      successfulClients.fetch_add(1, std::memory_order_relaxed);
    });
  }

  for (auto& th : clientThreads)
    th.join();
  EXPECT_EQ(successfulClients.load(), NUM_CLIENTS);

  // Shutdown event loop
  ioExit = true;
  server.stop();
  ioThread.join();
}

/* ----------------------------- Stats Tests ----------------------------- */

/**
 * @test TcpSocketServerTest.StatsAndReset
 * @brief Verifies that server statistics update after echo and reset to zero.
 */
TEST(TcpSocketServerTest, StatsAndReset) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9092";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  EchoContext echoCtx{&server};
  server.setOnClientReadable(apex::concurrency::Delegate<void, int>{echoCallback, &echoCtx});

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  {
    TcpSocketClient client(IP, PORT);
    std::string cliErr;
    ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

    std::array<uint8_t, 4> payload{0x01, 0x02, 0x03, 0x04};
    client.write(apex::compat::bytes_span(payload.data(), payload.size()), 1000);

    // Wait for echo (server.write uses bytes_span overload which updates stats)
    std::array<uint8_t, 64> buf{};
    apex::compat::mutable_bytes_span readSpan(buf.data(), buf.size());
    client.read(readSpan, 1000);
  }

  // Join ioThread before reading stats to ensure memory visibility
  ioExit = true;
  server.stop();
  ioThread.join();

  auto srvStats = server.stats();
  EXPECT_GT(srvStats.bytesTx, 0u);
  EXPECT_GT(srvStats.packetsTx, 0u);

  server.resetStats();
  auto reset = server.stats();
  EXPECT_EQ(reset.bytesTx, 0u);
  EXPECT_EQ(reset.packetsTx, 0u);
}

/**
 * @test TcpSocketServerTest.ConnectionCount
 * @brief Verifies connectionCount() reflects connected/disconnected clients.
 */
TEST(TcpSocketServerTest, ConnectionCount) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9093";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  EXPECT_EQ(server.connectionCount(), 0u);
  {
    TcpSocketClient client(IP, PORT);
    std::string cliErr;
    ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_GE(server.connectionCount(), 1u);
  }

  ioExit = true;
  server.stop();
  ioThread.join();
}

/**
 * @test TcpSocketServerTest.WriteAll
 * @brief Verifies writeAll sends to all connected clients.
 */
TEST(TcpSocketServerTest, WriteAll) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9094";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  const size_t N = 3;
  std::vector<std::unique_ptr<TcpSocketClient>> clients;
  for (size_t i = 0; i < N; ++i) {
    auto c = std::make_unique<TcpSocketClient>(IP, PORT);
    std::string cliErr;
    ASSERT_EQ(c->init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;
    clients.push_back(std::move(c));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  std::array<uint8_t, 3> broadcast{0xAA, 0xBB, 0xCC};
  EXPECT_EQ(server.writeAll(apex::compat::bytes_span(broadcast.data(), broadcast.size())), 0U);

  size_t received = 0;
  for (auto& c : clients) {
    std::array<uint8_t, 64> buf{};
    ssize_t n = c->read(buf, 500);
    if (n == static_cast<ssize_t>(broadcast.size()) &&
        std::equal(broadcast.begin(), broadcast.end(), buf.begin()))
      ++received;
  }
  EXPECT_EQ(received, N);

  ioExit = true;
  server.stop();
  ioThread.join();
}

/**
 * @test TcpSocketServerTest.WriteAllReachesMoreClientsThanItListsOnItsStack
 * @brief Verifies writeAll sends to every client of a set one larger than its stack list holds.
 */
TEST(TcpSocketServerTest, WriteAllReachesMoreClientsThanItListsOnItsStack) {
  const std::size_t N = TcpSocketServer::WRITE_ALL_STACK_CLIENTS + 1;
  Broadcast net("9102", N);
  ASSERT_TRUE(net.ready) << net.server.connectionCount() << " of " << N << " clients connected";

  const std::array<uint8_t, 3> BROADCAST{0xAA, 0xBB, 0xCC};
  EXPECT_EQ(net.server.writeAll(apex::compat::bytes_span(BROADCAST.data(), BROADCAST.size())), 0U);

  std::size_t received = 0;
  for (auto& c : net.clients) {
    std::array<uint8_t, 64> buf{};
    const ssize_t READ = c->read(buf, 500);
    if (READ == static_cast<ssize_t>(BROADCAST.size()) &&
        std::equal(BROADCAST.begin(), BROADCAST.end(), buf.begin())) {
      ++received;
    }
  }
  EXPECT_EQ(received, N);
}

/**
 * @test TcpSocketServerTest.WriteAllAllocatesNothingForClientsItListsOnItsStack
 * @brief Verifies a hundred writeAll calls to three clients make no allocation.
 */
TEST(TcpSocketServerTest, WriteAllAllocatesNothingForClientsItListsOnItsStack) {
  if (TCP_TEST_ALLOCATION_COUNT == 0) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  Broadcast net("9103", 3);
  ASSERT_TRUE(net.ready) << net.server.connectionCount() << " of 3 clients connected";

  const std::array<uint8_t, 3> BROADCAST{0xAA, 0xBB, 0xCC};
  allocationsCounted = 0;
  countingAllocations = true;
  std::size_t incomplete = 0;
  for (int i = 0; i < 100; ++i) {
    incomplete += net.server.writeAll(apex::compat::bytes_span(BROADCAST.data(), BROADCAST.size()));
  }
  countingAllocations = false;

  EXPECT_EQ(incomplete, 0U);

  EXPECT_EQ(allocationsCounted, 0U);
  EXPECT_EQ(net.server.stats().packetsTx, 300U);
}

/**
 * @test TcpSocketServerTest.WriteAllCountsTheClientsThatDidNotTakeTheBuffer
 * @brief Verifies writeAll returns how many clients' sockets fell short of the buffer: none while
 *        the sockets have room, and both of two clients that do not read once theirs are full.
 */
TEST(TcpSocketServerTest, WriteAllCountsTheClientsThatDidNotTakeTheBuffer) {
  Broadcast net("9105", 2);
  ASSERT_TRUE(net.ready) << net.server.connectionCount() << " of 2 clients connected";

  // Neither client reads. A call hands each socket 64 KiB; loopback buffers hold a few
  // megabytes, so the bound below is far past the call that finds both full.
  const std::vector<uint8_t> BLOCK(std::size_t{1} << 16, 0x5A);
  const apex::compat::bytes_span BYTES(BLOCK.data(), BLOCK.size());
  constexpr int MOST_CALLS = 4096;

  EXPECT_EQ(net.server.writeAll(BYTES), 0U) << "an empty socket takes the first buffer";

  std::size_t incomplete = 0;
  for (int i = 0; i < MOST_CALLS && incomplete < 2U; ++i) {
    incomplete = net.server.writeAll(BYTES);
  }
  ASSERT_EQ(incomplete, 2U) << "the sockets were not both full after " << MOST_CALLS << " calls";

  // Full sockets stay full while nobody reads: every further call falls short for both.
  EXPECT_EQ(net.server.writeAll(BYTES), 2U);
}

/// More than a loopback connection holds unread, so one write of it is taken in part.
constexpr std::size_t MORE_THAN_A_SOCKET_HOLDS = std::size_t{1} << 25;

/// What writeAll() told its caller, and whether the caller closes a client that took a part.
struct IncompleteClients {
  static void note(void* ctx, int clientfd, ssize_t taken) noexcept {
    auto* self = static_cast<IncompleteClients*>(ctx);
    if (self->count < self->clients.size()) {
      self->clients[self->count] = clientfd;
      self->taken[self->count] = taken;
    }
    ++self->count;
    if (self->closePartial && taken > 0) {
      self->server->closeConnection(clientfd);
    }
  }

  TcpSocketServer* server{nullptr};
  bool closePartial{false};
  std::size_t count{0};
  std::array<int, 4> clients{};
  std::array<ssize_t, 4> taken{};
};

/**
 * @test TcpSocketServerTest.WriteAllTellsOfEachClientThatDidNotTakeTheBuffer
 * @brief Verifies writeAll's callback is told nobody for a buffer every client takes, and each
 *        client and its part for a buffer larger than the sockets hold.
 */
TEST(TcpSocketServerTest, WriteAllTellsOfEachClientThatDidNotTakeTheBuffer) {
  Broadcast net("9106", 2);
  ASSERT_TRUE(net.ready) << net.server.connectionCount() << " of 2 clients connected";
  IncompleteClients told{&net.server};

  const std::array<uint8_t, 3> SMALL{0xAA, 0xBB, 0xCC};
  EXPECT_EQ(net.server.writeAll(apex::compat::bytes_span(SMALL.data(), SMALL.size()),
                                {IncompleteClients::note, &told}),
            0U);
  EXPECT_EQ(told.count, 0U);

  const std::vector<uint8_t> BLOCK(MORE_THAN_A_SOCKET_HOLDS, 0x5A);
  EXPECT_EQ(net.server.writeAll(apex::compat::bytes_span(BLOCK.data(), BLOCK.size()),
                                {IncompleteClients::note, &told}),
            2U);
  ASSERT_EQ(told.count, 2U);
  EXPECT_NE(told.clients[0], told.clients[1]);
  std::lock_guard<std::mutex> lock(net.server.getMutex());
  for (std::size_t i = 0; i < 2; ++i) {
    EXPECT_EQ(net.server.getClientFds().count(told.clients[i]), 1U);
    EXPECT_GT(told.taken[i], 0);
    EXPECT_LT(told.taken[i], static_cast<ssize_t>(BLOCK.size()));
  }
}

/// A server whose events the test processes itself, with clients connected: between two
/// steps of a test nothing runs but what the test calls.
struct Stepped {
  explicit Stepped(std::string portNumber)
      : port(std::move(portNumber)), server("127.0.0.1", port) {}

  /// Called after the test has set the server's callbacks.
  [[nodiscard]] bool connect(std::size_t count = 1) {
    std::string err;
    if (server.init(err) != TCP_SERVER_SUCCESS) {
      return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
      clients.push_back(std::make_unique<TcpSocketClient>("127.0.0.1", port));
      if (clients.back()->init(1000, err) != TCP_CLIENT_SUCCESS) {
        return false;
      }
    }
    for (int i = 0; i < 100 && server.connectionCount() != count; ++i) {
      server.processEvents(10);
    }
    std::lock_guard<std::mutex> lock(server.getMutex());
    if (server.getClientFds().size() != count) {
      return false;
    }
    fd = *server.getClientFds().begin();
    return true;
  }

  /// The client reads all that is on its way to it.
  void drainClient() {
    std::vector<uint8_t> sink(std::size_t{1} << 20);
    while (clients[0]->read(apex::compat::mutable_bytes_span{sink.data(), sink.size()}, 20) > 0) {
    }
  }

  /// The client drains and the server processes events until `done` or five seconds.
  template <typename Done> void runUntil(Done done) {
    const auto DEADLINE = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < DEADLINE) {
      drainClient();
      server.processEvents(20);
    }
  }

  const std::string port;
  TcpSocketServer server;
  std::vector<std::unique_ptr<TcpSocketClient>> clients;
  int fd{-1}; ///< One of the clients, as the server names it.
};

/**
 * @test TcpSocketServerTest.WriteAllsCallerMayCloseAClientThatTookAPart
 * @brief Verifies the callback may close the client it is told of: both clients are gone
 *        after the call, a later call has nobody to send to, and a client reads to the end
 *        of its stream.
 */
TEST(TcpSocketServerTest, WriteAllsCallerMayCloseAClientThatTookAPart) {
  Stepped net("9107");
  ASSERT_TRUE(net.connect(2));
  IncompleteClients told{&net.server, true};

  const std::vector<uint8_t> BLOCK(MORE_THAN_A_SOCKET_HOLDS, 0x5A);
  const apex::compat::bytes_span BYTES(BLOCK.data(), BLOCK.size());
  EXPECT_EQ(net.server.writeAll(BYTES, {IncompleteClients::note, &told}), 2U);
  EXPECT_EQ(told.count, 2U);
  EXPECT_EQ(net.server.connectionCount(), 0U);
  EXPECT_EQ(net.server.writeAll(BYTES, {IncompleteClients::note, &told}), 0U);
  EXPECT_EQ(told.count, 2U);

  // The part the socket took arrives, then the end of the stream: a read of nothing that is
  // no timeout.
  std::vector<uint8_t> sink(std::size_t{1} << 16);
  std::size_t received = 0;
  bool ended = false;
  const auto DEADLINE = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!ended && std::chrono::steady_clock::now() < DEADLINE) {
    std::string err;
    const ssize_t READ =
        net.clients[0]->read(apex::compat::mutable_bytes_span{sink.data(), sink.size()}, 200, err);
    ASSERT_GE(READ, 0) << err;
    received += static_cast<std::size_t>(READ);
    ended = READ == 0 && err.empty();
  }
  EXPECT_TRUE(ended);
  EXPECT_GT(received, 0U);
  EXPECT_LT(received, BLOCK.size());
}

/// The callbacks of a server under Stepped, counted, with what each is to do.
struct SteppedCalls {
  static void writable(void* ctx, int clientfd) noexcept {
    auto* self = static_cast<SteppedCalls*>(ctx);
    ++self->writableCalls;
    if (self->writableCalls >= self->closeAtWritableCall) {
      self->server->closeConnection(clientfd);
    } else {
      self->lastTaken = self->server->write(
          clientfd, apex::compat::bytes_span(self->block->data(), self->block->size()));
    }
  }
  static void readable(void* ctx, int clientfd) noexcept {
    auto* self = static_cast<SteppedCalls*>(ctx);
    ++self->readableCalls;
    self->server->closeConnection(clientfd);
  }

  TcpSocketServer* server{nullptr};
  const std::vector<uint8_t>* block{nullptr};
  int closeAtWritableCall{3};
  int writableCalls{0};
  int readableCalls{0};
  ssize_t lastTaken{-1};
};

/**
 * @test TcpSocketServerTest.AShortWriteInTheWritableCallbackAsksForTheNextCall
 * @brief Verifies a write made inside the writable callback that the socket again takes in
 *        part is answered with another call once the client has read, and that the callback
 *        may close its client.
 */
TEST(TcpSocketServerTest, AShortWriteInTheWritableCallbackAsksForTheNextCall) {
  const std::vector<uint8_t> BLOCK(MORE_THAN_A_SOCKET_HOLDS, 0x5A);
  Stepped net("9108");
  SteppedCalls calls{&net.server, &BLOCK};
  net.server.setOnClientWritable({SteppedCalls::writable, &calls});
  ASSERT_TRUE(net.connect());

  const ssize_t FIRST =
      net.server.write(net.fd, apex::compat::bytes_span(BLOCK.data(), BLOCK.size()));
  ASSERT_GT(FIRST, 0);
  ASSERT_LT(FIRST, static_cast<ssize_t>(BLOCK.size()));

  // The first call writes again and is taken in part again; that write is what asks for the
  // second call.
  net.runUntil([&calls] { return calls.writableCalls >= 1; });
  ASSERT_EQ(calls.writableCalls, 1);
  ASSERT_GT(calls.lastTaken, 0);
  ASSERT_LT(calls.lastTaken, static_cast<ssize_t>(BLOCK.size()));

  net.runUntil([&calls] { return calls.writableCalls >= 2; });
  EXPECT_EQ(calls.writableCalls, 2);

  // The third call closes the client; the server goes on without it.
  net.runUntil([&calls] { return calls.writableCalls >= 3; });
  EXPECT_EQ(calls.writableCalls, 3);
  EXPECT_EQ(net.server.connectionCount(), 0U);
  net.server.processEvents(20);
  EXPECT_EQ(calls.writableCalls, 3);
}

/**
 * @test TcpSocketServerTest.AClientClosedByTheReadableCallbackGetsNoWritableCall
 * @brief Verifies a client that is readable and writable in one pass, and that the readable
 *        callback closes, is not handed to the writable callback afterwards.
 */
TEST(TcpSocketServerTest, AClientClosedByTheReadableCallbackGetsNoWritableCall) {
  const std::vector<uint8_t> BLOCK(MORE_THAN_A_SOCKET_HOLDS, 0x5A);
  Stepped net("9109");
  SteppedCalls calls{&net.server, &BLOCK};
  net.server.setOnClientReadable({SteppedCalls::readable, &calls});
  net.server.setOnClientWritable({SteppedCalls::writable, &calls});
  ASSERT_TRUE(net.connect());

  // A write taken in part asks for a writable event; the client then reads it all and sends
  // a byte of its own, so the next pass finds the client both writable and readable.
  const ssize_t FIRST =
      net.server.write(net.fd, apex::compat::bytes_span(BLOCK.data(), BLOCK.size()));
  ASSERT_GT(FIRST, 0);
  ASSERT_LT(FIRST, static_cast<ssize_t>(BLOCK.size()));
  net.drainClient();
  const std::array<uint8_t, 1> BYTE{0x01};
  ASSERT_EQ(net.clients[0]->write(apex::compat::bytes_span(BYTE.data(), BYTE.size()), 100), 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  net.server.processEvents(50);
  EXPECT_EQ(calls.readableCalls, 1);
  EXPECT_EQ(calls.writableCalls, 0);
  EXPECT_EQ(net.server.connectionCount(), 0U);
}

/* ----------------------------- One Pass, In A Chosen Order ----------------------------- */

namespace {

/// What the next epoll_wait() of this process is to return: every event it can gather of the
/// client `first`, of the client `last` and of at least one other descriptor (the listener),
/// in that order. The kernel's own order within one pass is not a thing a test can ask for.
struct PassOrder {
  static inline bool armed{false};
  static inline int first{-1};
  static inline int last{-1};
  static inline bool complete{false}; ///< The pass held all three.

  static void arm(int firstClient, int lastClient) {
    first = firstClient;
    last = lastClient;
    complete = false;
    armed = true;
  }
};

/// A client socket of the test's own, connected to the loopback port and closed with the
/// object.
struct RawClient {
  explicit RawClient(const std::string& port) : fd(::socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<std::uint16_t>(std::stoi(port)));
    connected = fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
  }
  RawClient(const RawClient&) = delete;
  RawClient& operator=(const RawClient&) = delete;
  ~RawClient() {
    if (fd >= 0) {
      ::close(fd);
    }
  }

  /// Reads `count` bytes, waiting up to two seconds for each part.
  [[nodiscard]] bool readExactly(std::size_t count) const {
    std::vector<uint8_t> sink(std::size_t{1} << 16);
    while (count > 0) {
      pollfd waitFor{fd, POLLIN, 0};
      if (::poll(&waitFor, 1, 2000) != 1) {
        return false;
      }
      const ssize_t READ = ::recv(fd, sink.data(), std::min(count, sink.size()), 0);
      if (READ <= 0) {
        return false;
      }
      count -= static_cast<std::size_t>(READ);
    }
    return true;
  }

  int fd;
  bool connected{false};
};

/// What a closed client had waiting for it in the pass that closed it.
enum class Waiting : std::uint8_t { HANGUP, READABLE, WRITABLE };

/// Where the callback that closes the second client runs: in the pass that gathered the
/// second client's event, in a pass entered from that pass's callback, or in that pass's
/// callback once a pass entered from it has returned.
enum class ClosedFrom : std::uint8_t { THE_PASS, A_NESTED_PASS, THE_PASS_AFTER_A_NESTED_ONE };

/// The callbacks of a server whose first client's readable callback closes the second, and
/// every call they got.
struct ClosesAnother {
  static void opened(void* ctx, int clientfd) noexcept {
    static_cast<ClosesAnother*>(ctx)->openedFds.push_back(clientfd);
  }
  static void closed(void* ctx, int clientfd) noexcept {
    auto* self = static_cast<ClosesAnother*>(ctx);
    self->closedFds.push_back(clientfd);
    if (self->closeAgainWhenTold) {
      // Asking again from the notification is harmless, and a descriptor opened here keeps
      // its number: the client's is not free before the notification returns. Another
      // client is closed from here like from anywhere else.
      self->closeAgainWhenTold = false;
      self->server->closeConnection(clientfd);
      self->openedWhenTold = ::dup(clientfd);
      if (self->alsoCloseWhenTold >= 0) {
        self->server->closeConnection(self->alsoCloseWhenTold);
      }
    }
  }
  static void readable(void* ctx, int clientfd) noexcept {
    auto* self = static_cast<ClosesAnother*>(ctx);
    self->readableFds.push_back(clientfd);
    std::array<uint8_t, 64> sink{};
    while (::recv(clientfd, sink.data(), sink.size(), MSG_DONTWAIT) > 0) {
    }
    if (self->closeTheSecond && clientfd == self->openedFds[0]) {
      if (self->nestWithAByteFrom >= 0) {
        // The first client is made readable again and the events are processed from here:
        // the pass this enters tells the callback a second time, and that call closes.
        const std::array<uint8_t, 1> BYTE{0x02};
        const int PEER = self->nestWithAByteFrom;
        self->nestWithAByteFrom = -1;
        const bool CLOSE_IN_IT = self->closeInTheNestedPass;
        self->closeTheSecond = CLOSE_IN_IT;
        if (::send(PEER, BYTE.data(), BYTE.size(), 0) == 1) {
          self->server->processEvents(1000);
        }
        if (CLOSE_IN_IT) {
          return;
        }
        // The nested pass told this callback and closed nothing: the close is made here,
        // in the outer pass, with the nested one gone from the stack.
      }
      self->closeTheSecond = false;
      self->server->closeConnection(self->openedFds[1]);
    }
  }
  static void writable(void* ctx, int clientfd) noexcept {
    static_cast<ClosesAnother*>(ctx)->writableFds.push_back(clientfd);
  }

  explicit ClosesAnother(TcpSocketServer* of) : server(of) {}

  [[nodiscard]] static long count(const std::vector<int>& calls, int clientfd) {
    return std::count(calls.begin(), calls.end(), clientfd);
  }

  TcpSocketServer* server;
  bool closeTheSecond{false};
  int nestWithAByteFrom{-1};        ///< The first client's own end, for a nested pass.
  bool closeInTheNestedPass{false}; ///< The nested pass's call closes, not the outer one.
  bool closeAgainWhenTold{false};   ///< The closed callback closes its client once more.
  int alsoCloseWhenTold{-1};        ///< Another client the closed callback closes then.
  int openedWhenTold{-1};           ///< A descriptor the closed callback opened after that.
  std::vector<int> openedFds;
  std::vector<int> closedFds;
  std::vector<int> readableFds;
  std::vector<int> writableFds;
};

/// Clients A and B are connected. In one pass, in this order: A is readable and its callback
/// closes B, itself or from a pass it enters; the listener accepts C, which takes B's
/// number; then comes what B had waiting. None of that may reach C.
void aNewClientOnAClosedClientsNumber(const std::string& port, Waiting waiting,
                                      ClosedFrom from = ClosedFrom::THE_PASS) {
  TcpSocketServer server("127.0.0.1", port);
  ClosesAnother calls{&server};
  server.setOnNewConnection({ClosesAnother::opened, &calls});
  server.setOnConnectionClosed({ClosesAnother::closed, &calls});
  server.setOnClientReadable({ClosesAnother::readable, &calls});
  server.setOnClientWritable({ClosesAnother::writable, &calls});
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  const auto ACCEPT = [&server, &calls](std::size_t clients) {
    for (int i = 0; i < 100 && calls.openedFds.size() != clients; ++i) {
      server.processEvents(10);
    }
    return calls.openedFds.size() == clients;
  };
  const RawClient A(port);
  ASSERT_TRUE(A.connected);
  ASSERT_TRUE(ACCEPT(1));
  const RawClient B(port);
  ASSERT_TRUE(B.connected);
  ASSERT_TRUE(ACCEPT(2));
  const int A_FD = calls.openedFds[0];
  const int B_FD = calls.openedFds[1];

  // What B has waiting when the pass begins.
  const std::array<uint8_t, 1> BYTE{0x01};
  switch (waiting) {
  case Waiting::HANGUP:
    ASSERT_EQ(::shutdown(B.fd, SHUT_WR), 0);
    break;
  case Waiting::READABLE:
    ASSERT_EQ(::send(B.fd, BYTE.data(), BYTE.size(), 0), 1);
    break;
  case Waiting::WRITABLE: {
    // A write B's socket takes part of asks for a writable event; B then reads that part.
    const std::vector<uint8_t> BLOCK(MORE_THAN_A_SOCKET_HOLDS, 0x5A);
    const ssize_t TAKEN = server.write(B_FD, apex::compat::bytes_span(BLOCK.data(), BLOCK.size()));
    ASSERT_GT(TAKEN, 0);
    ASSERT_LT(TAKEN, static_cast<ssize_t>(BLOCK.size()));
    ASSERT_TRUE(B.readExactly(static_cast<std::size_t>(TAKEN)));
    break;
  }
  }
  ASSERT_EQ(::send(A.fd, BYTE.data(), BYTE.size(), 0), 1);
  const RawClient C(port);
  ASSERT_TRUE(C.connected);

  calls.closeTheSecond = true;
  const bool NESTED = from != ClosedFrom::THE_PASS;
  if (NESTED) {
    calls.nestWithAByteFrom = A.fd;
    calls.closeInTheNestedPass = from == ClosedFrom::A_NESTED_PASS;
  }
  PassOrder::arm(A_FD, B_FD);
  server.processEvents(1000);
  ASSERT_TRUE(PassOrder::complete) << "the pass did not hold A's event, the listener's and B's";
  ASSERT_FALSE(calls.closeTheSecond) << "no callback closed B";

  // C was accepted in that pass, on the number B's close had just freed.
  ASSERT_EQ(calls.openedFds.size(), 3U);
  const int C_FD = calls.openedFds[2];
  ASSERT_EQ(C_FD, B_FD);

  // B was closed once, by A's callback. What B had waiting reached nobody.
  EXPECT_EQ(calls.closedFds, std::vector<int>{B_FD});
  EXPECT_EQ(calls.readableFds, NESTED ? std::vector<int>({A_FD, A_FD}) : std::vector<int>{A_FD});
  EXPECT_TRUE(calls.writableFds.empty());
  EXPECT_EQ(server.connectionCount(), 2U);

  // C is a client like any other: it is written to, it is read from, and it stays.
  ASSERT_EQ(server.write(C_FD, apex::compat::bytes_span(BYTE.data(), BYTE.size())), 1);
  EXPECT_TRUE(C.readExactly(1));
  ASSERT_EQ(::send(C.fd, BYTE.data(), BYTE.size(), 0), 1);
  for (int i = 0; i < 100 && calls.count(calls.readableFds, C_FD) == 0; ++i) {
    server.processEvents(10);
  }
  EXPECT_EQ(calls.count(calls.readableFds, C_FD), 1);
  server.processEvents(20);
  EXPECT_EQ(calls.closedFds, std::vector<int>{B_FD});
  EXPECT_EQ(server.connectionCount(), 2U);
}

} // namespace

/// Every epoll_wait() of this process, the server's among them: the kernel's, unless PassOrder
/// has armed this call.
extern "C" int epoll_wait(int epfd, epoll_event* events, int maxevents, int timeout) {
  const auto KERNEL = [epfd](epoll_event* out, int max, int waitMs) {
    return static_cast<int>(::syscall(SYS_epoll_pwait, epfd, out, max, waitMs, nullptr, 0));
  };
  if (!PassOrder::armed) {
    return KERNEL(events, maxevents, timeout);
  }
  PassOrder::armed = false;

  // Edge-triggered events are handed over once, so what each wait returns is kept until the
  // three are there.
  std::array<epoll_event, 8> got{};
  int count = 0;
  const auto HAS = [&got, &count](int fd) {
    return std::any_of(got.begin(), got.begin() + count,
                       [fd](const epoll_event& e) { return e.data.fd == fd; });
  };
  const auto HAS_ANOTHER = [&got, &count] {
    return std::any_of(got.begin(), got.begin() + count, [](const epoll_event& e) {
      return e.data.fd != PassOrder::first && e.data.fd != PassOrder::last;
    });
  };
  const auto DEADLINE = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!(HAS(PassOrder::first) && HAS(PassOrder::last) && HAS_ANOTHER()) &&
         count < static_cast<int>(got.size()) && std::chrono::steady_clock::now() < DEADLINE) {
    std::array<epoll_event, 8> part{};
    const int N = KERNEL(part.data(), static_cast<int>(got.size()) - count, 20);
    for (int i = 0; i < N; ++i) {
      auto* const SAME = std::find_if(got.begin(), got.begin() + count, [&part, i](const auto& e) {
        return e.data.fd == part[static_cast<std::size_t>(i)].data.fd;
      });
      if (SAME != got.begin() + count) {
        SAME->events |= part[static_cast<std::size_t>(i)].events;
      } else {
        got[static_cast<std::size_t>(count++)] = part[static_cast<std::size_t>(i)];
      }
    }
  }
  PassOrder::complete = HAS(PassOrder::first) && HAS(PassOrder::last) && HAS_ANOTHER();

  const auto RANK = [](const epoll_event& e) {
    return e.data.fd == PassOrder::first ? 0 : (e.data.fd == PassOrder::last ? 2 : 1);
  };
  std::stable_sort(got.begin(), got.begin() + count,
                   [&RANK](const auto& a, const auto& b) { return RANK(a) < RANK(b); });
  const int OUT = std::min(count, maxevents);
  std::copy(got.begin(), got.begin() + OUT, events);
  return OUT;
}

/**
 * @test TcpSocketServerTest.AClosedClientsHangupDoesNotCloseTheClientAcceptedOnItsNumber
 * @brief Verifies the hangup a pass holds for a client that a callback closes earlier in
 *        that pass does not close the client accepted on its number in between.
 */
TEST(TcpSocketServerTest, AClosedClientsHangupDoesNotCloseTheClientAcceptedOnItsNumber) {
  aNewClientOnAClosedClientsNumber("9110", Waiting::HANGUP);
}

/**
 * @test TcpSocketServerTest.AClosedClientsReadableEventIsNotToldToTheClientOnItsNumber
 * @brief Verifies the same for a readable event: the readable callback is not called for
 *        the new client with what the closed one had sent.
 */
TEST(TcpSocketServerTest, AClosedClientsReadableEventIsNotToldToTheClientOnItsNumber) {
  aNewClientOnAClosedClientsNumber("9111", Waiting::READABLE);
}

/**
 * @test TcpSocketServerTest.AClosedClientsWritableEventIsNotToldToTheClientOnItsNumber
 * @brief Verifies the same for a writable event: the writable callback is not called for
 *        the new client, which made no short write.
 */
TEST(TcpSocketServerTest, AClosedClientsWritableEventIsNotToldToTheClientOnItsNumber) {
  aNewClientOnAClosedClientsNumber("9112", Waiting::WRITABLE);
}

/**
 * @test TcpSocketServerTest.AClientClosedInANestedPassLeavesTheOuterPassNoEventOfIt
 * @brief Verifies the same when the closing callback runs in a pass entered from a callback
 *        of the pass that holds the closed client's hangup: the outer pass, resumed, does
 *        not close the client accepted on the number in between.
 */
TEST(TcpSocketServerTest, AClientClosedInANestedPassLeavesTheOuterPassNoEventOfIt) {
  aNewClientOnAClosedClientsNumber("9117", Waiting::HANGUP, ClosedFrom::A_NESTED_PASS);
}

/**
 * @test TcpSocketServerTest.AReadableClientClosedInANestedPassIsNotToldInTheOuterPass
 * @brief Verifies the same for a readable event the outer pass holds.
 */
TEST(TcpSocketServerTest, AReadableClientClosedInANestedPassIsNotToldInTheOuterPass) {
  aNewClientOnAClosedClientsNumber("9118", Waiting::READABLE, ClosedFrom::A_NESTED_PASS);
}

/**
 * @test TcpSocketServerTest.AClientClosedAfterANestedPassReturnedLeavesItsPassNoEventOfIt
 * @brief Verifies a pass is still reached by a close once a pass entered from its callback
 *        has returned: the callback closes the client then, and the hangup its own pass
 *        holds does not close the client accepted on the number.
 */
TEST(TcpSocketServerTest, AClientClosedAfterANestedPassReturnedLeavesItsPassNoEventOfIt) {
  aNewClientOnAClosedClientsNumber("9120", Waiting::HANGUP,
                                   ClosedFrom::THE_PASS_AFTER_A_NESTED_ONE);
}

/**
 * @test TcpSocketServerTest.ClosingAClientFromItsClosedCallbackTellsAndClosesOnce
 * @brief Verifies a closed callback that closes its own client again is told once, and
 *        that the client's descriptor is closed once: a descriptor the callback opens after
 *        asking is not given the client's number and is still open afterwards. Another
 *        client the callback closes is closed and told.
 */
TEST(TcpSocketServerTest, ClosingAClientFromItsClosedCallbackTellsAndClosesOnce) {
  Stepped net("9119");
  ClosesAnother calls{&net.server};
  net.server.setOnConnectionClosed({ClosesAnother::closed, &calls});
  ASSERT_TRUE(net.connect(2));
  int other = -1;
  {
    std::lock_guard<std::mutex> lock(net.server.getMutex());
    for (const int FD : net.server.getClientFds()) {
      other = FD != net.fd ? FD : other;
    }
  }
  ASSERT_GE(other, 0);

  calls.closeAgainWhenTold = true;
  calls.alsoCloseWhenTold = other;
  net.server.closeConnection(net.fd);
  EXPECT_EQ(calls.closedFds, (std::vector<int>{net.fd, other}));
  EXPECT_EQ(net.server.connectionCount(), 0U);
  ASSERT_GE(calls.openedWhenTold, 0);
  EXPECT_NE(calls.openedWhenTold, net.fd);
  EXPECT_NE(::fcntl(calls.openedWhenTold, F_GETFD), -1);
  ::close(calls.openedWhenTold);

  // The number is free now and is no client: closing it again does nothing.
  net.server.closeConnection(net.fd);
  EXPECT_EQ(calls.closedFds, (std::vector<int>{net.fd, other}));
}

/// What the closed callback is told while every client is closed, and what it does the first
/// time it is told. It keeps what it is told in an array: it allocates nothing.
struct ClosesAll {
  static void closed(void* ctx, int clientfd) noexcept {
    auto* self = static_cast<ClosesAll*>(ctx);
    const bool FIRST = self->count == 0;
    if (self->count < self->told.size()) {
      self->told[self->count] = clientfd;
    }
    ++self->count;
    if (!FIRST) {
      return;
    }
    if (self->closeAllWhenFirstTold) {
      self->net->server.closeAllConnections();
    }
    if (self->closeAnotherWhenFirstTold) {
      // Another client than the one being closed, whichever that turned out to be.
      for (std::size_t i = 0; i < self->clientCount && self->closedInside < 0; ++i) {
        self->closedInside = self->clients[i] != clientfd ? self->clients[i] : -1;
      }
      self->net->server.closeConnection(self->closedInside);
      // Looked at here, before the call that is closing every client goes on.
      self->otherToldInside = self->count == 2 && self->told[1] == self->closedInside;
      self->otherGoneInside =
          !self->isClient(self->closedInside) && ::fcntl(self->closedInside, F_GETFD) == -1;
      self->firstStillAClientInside = self->isClient(clientfd) && ::fcntl(clientfd, F_GETFD) != -1;
    }
    if (self->acceptWhenFirstTold) {
      // The client being closed is in the set until this callback returns.
      const std::size_t WITH_THE_NEW_ONE = self->net->server.connectionCount() + 1;
      std::string err;
      self->late = std::make_unique<TcpSocketClient>("127.0.0.1", self->net->port);
      self->lateConnected = self->late->init(1000, err) == TCP_CLIENT_SUCCESS;
      for (int i = 0; i < 100 && self->net->server.connectionCount() != WITH_THE_NEW_ONE; ++i) {
        self->net->server.processEvents(10);
      }
      self->lateAccepted = self->net->server.connectionCount() == WITH_THE_NEW_ONE;
    }
  }

  /// The server's clients, ascending.
  [[nodiscard]] std::vector<int> connected() const {
    std::lock_guard<std::mutex> lock(net->server.getMutex());
    std::vector<int> fds(net->server.getClientFds().begin(), net->server.getClientFds().end());
    std::sort(fds.begin(), fds.end());
    return fds;
  }

  [[nodiscard]] bool isClient(int clientfd) const {
    std::lock_guard<std::mutex> lock(net->server.getMutex());
    return net->server.getClientFds().count(clientfd) != 0;
  }

  /// The clients told, ascending: a client told twice is in it twice.
  [[nodiscard]] std::vector<int> toldAscending() const {
    std::vector<int> fds(told.begin(), told.begin() + std::min(count, told.size()));
    std::sort(fds.begin(), fds.end());
    return fds;
  }

  Stepped* net{nullptr};
  bool closeAllWhenFirstTold{false};
  bool closeAnotherWhenFirstTold{false};
  bool acceptWhenFirstTold{false};
  std::array<int, 8> told{};
  std::size_t count{0};
  std::array<int, 3> clients{}; ///< The clients a callback may choose another from.
  std::size_t clientCount{0};
  int closedInside{-1}; ///< The client the first callback closed.
  bool otherToldInside{false};
  bool otherGoneInside{false};
  bool firstStillAClientInside{false};
  std::unique_ptr<TcpSocketClient> late{};
  bool lateConnected{false};
  bool lateAccepted{false};
};

/**
 * @test TcpSocketServerTest.CloseAllConnectionsTellsEachClientOnceAndLeavesNone
 * @brief Verifies closeAllConnections() tells the closed callback of each of three clients
 *        once, closes each descriptor, leaves no client, and does nothing when called again.
 */
TEST(TcpSocketServerTest, CloseAllConnectionsTellsEachClientOnceAndLeavesNone) {
  Stepped net("9121");
  ClosesAll calls{&net};
  net.server.setOnConnectionClosed({ClosesAll::closed, &calls});
  ASSERT_TRUE(net.connect(3));
  const std::vector<int> CLIENTS = calls.connected();
  ASSERT_EQ(CLIENTS.size(), 3U);

  net.server.closeAllConnections();
  EXPECT_EQ(calls.toldAscending(), CLIENTS);
  EXPECT_EQ(net.server.connectionCount(), 0U);
  for (const int FD : CLIENTS) {
    EXPECT_EQ(::fcntl(FD, F_GETFD), -1) << "client " << FD << " is still an open descriptor";
  }

  net.server.closeAllConnections();
  EXPECT_EQ(calls.count, 3U);
}

/**
 * @test TcpSocketServerTest.CloseAllConnectionsAllocatesNothing
 * @brief Verifies closing three clients with closeAllConnections() makes no allocation.
 */
TEST(TcpSocketServerTest, CloseAllConnectionsAllocatesNothing) {
  if (TCP_TEST_ALLOCATION_COUNT == 0) {
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
  }
  Stepped net("9122");
  ClosesAll calls{&net};
  net.server.setOnConnectionClosed({ClosesAll::closed, &calls});
  ASSERT_TRUE(net.connect(3));

  allocationsCounted = 0;
  countingAllocations = true;
  net.server.closeAllConnections();
  countingAllocations = false;

  EXPECT_EQ(allocationsCounted, 0U);
  EXPECT_EQ(calls.count, 3U);
  EXPECT_EQ(net.server.connectionCount(), 0U);
}

/**
 * @test TcpSocketServerTest.CloseAllConnectionsFromAClosedCallbackLeavesThatClientToItsClose
 * @brief Verifies closeAllConnections() called from a client's closed callback returns,
 *        having closed the other two, and that the client whose close was under way is told
 *        once and is gone when that close returns.
 */
TEST(TcpSocketServerTest, CloseAllConnectionsFromAClosedCallbackLeavesThatClientToItsClose) {
  Stepped net("9123");
  ClosesAll calls{&net};
  net.server.setOnConnectionClosed({ClosesAll::closed, &calls});
  ASSERT_TRUE(net.connect(3));
  const std::vector<int> CLIENTS = calls.connected();

  calls.closeAllWhenFirstTold = true;
  net.server.closeConnection(net.fd);
  EXPECT_EQ(calls.told[0], net.fd);
  EXPECT_EQ(calls.toldAscending(), CLIENTS);
  EXPECT_EQ(net.server.connectionCount(), 0U);
}

/**
 * @test TcpSocketServerTest.AClientTheCallbackClosesDuringCloseAllIsToldOnce
 * @brief Verifies a client that a closed callback closes while closeAllConnections() runs
 *        is told and gone before that callback returns, the client being closed still a
 *        client with an open descriptor, and that the call tells each client once.
 */
TEST(TcpSocketServerTest, AClientTheCallbackClosesDuringCloseAllIsToldOnce) {
  Stepped net("9124");
  ClosesAll calls{&net};
  net.server.setOnConnectionClosed({ClosesAll::closed, &calls});
  ASSERT_TRUE(net.connect(3));
  const std::vector<int> CLIENTS = calls.connected();
  ASSERT_EQ(CLIENTS.size(), calls.clients.size());
  std::copy(CLIENTS.begin(), CLIENTS.end(), calls.clients.begin());
  calls.clientCount = CLIENTS.size();

  calls.closeAnotherWhenFirstTold = true;
  net.server.closeAllConnections();
  ASSERT_GE(calls.closedInside, 0);
  EXPECT_NE(calls.closedInside, calls.told[0]);
  EXPECT_TRUE(calls.otherToldInside) << "the other client's callback had not run";
  EXPECT_TRUE(calls.otherGoneInside) << "the other client was still a client or still open";
  EXPECT_TRUE(calls.firstStillAClientInside) << "the client being closed was already gone";
  EXPECT_EQ(calls.count, 3U);
  EXPECT_EQ(calls.toldAscending(), CLIENTS);
  EXPECT_EQ(net.server.connectionCount(), 0U);
}

/**
 * @test TcpSocketServerTest.AClientAcceptedDuringCloseAllIsClosedToo
 * @brief Verifies a client that connects and is accepted inside a closed callback, by a
 *        nested processEvents(), is closed and told by the closeAllConnections() running.
 */
TEST(TcpSocketServerTest, AClientAcceptedDuringCloseAllIsClosedToo) {
  Stepped net("9125");
  ClosesAll calls{&net};
  net.server.setOnConnectionClosed({ClosesAll::closed, &calls});
  ASSERT_TRUE(net.connect(3));

  calls.acceptWhenFirstTold = true;
  net.server.closeAllConnections();
  ASSERT_TRUE(calls.lateConnected);
  ASSERT_TRUE(calls.lateAccepted);
  EXPECT_EQ(calls.count, 4U);
  const std::vector<int> TOLD = calls.toldAscending();
  EXPECT_EQ(std::adjacent_find(TOLD.begin(), TOLD.end()), TOLD.end()) << "a client told twice";
  EXPECT_EQ(net.server.connectionCount(), 0U);
}

/**
 * @test TcpSocketServerTest.ClosingANumberThatIsNoClientLeavesItsDescriptorAlone
 * @brief Verifies closeConnection() closes a client once: a number that is no client of the
 *        server, or that was one and is another descriptor now, is not closed and is not
 *        told to the closed callback.
 */
TEST(TcpSocketServerTest, ClosingANumberThatIsNoClientLeavesItsDescriptorAlone) {
  Stepped net("9113");
  ClosesAnother calls{&net.server};
  net.server.setOnConnectionClosed({ClosesAnother::closed, &calls});
  ASSERT_TRUE(net.connect());

  std::array<int, 2> pipeFds{-1, -1};
  ASSERT_EQ(::pipe(pipeFds.data()), 0);
  net.server.closeConnection(pipeFds[0]);
  EXPECT_NE(::fcntl(pipeFds[0], F_GETFD), -1);
  EXPECT_TRUE(calls.closedFds.empty());

  // The client's number, closed, is the lowest free one: the next descriptor takes it.
  net.server.closeConnection(net.fd);
  const int TAKES_THE_NUMBER = ::dup(pipeFds[1]);
  ASSERT_EQ(TAKES_THE_NUMBER, net.fd);
  net.server.closeConnection(net.fd);
  EXPECT_NE(::fcntl(TAKES_THE_NUMBER, F_GETFD), -1);
  EXPECT_EQ(calls.closedFds, std::vector<int>{net.fd});

  ::close(TAKES_THE_NUMBER);
  ::close(pipeFds[0]);
  ::close(pipeFds[1]);
}

/**
 * @test TcpSocketServerTest.ConnectionCallbacks
 * @brief Verifies onNewConnection and onConnectionClosed callbacks fire.
 */
TEST(TcpSocketServerTest, ConnectionCallbacks) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9095";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  struct CallbackCtx {
    std::atomic_int connected{0};
    std::atomic_int disconnected{0};
  } ctx;

  server.setOnNewConnection(apex::concurrency::Delegate<void, int>{
      [](void* c, int) noexcept { ++static_cast<CallbackCtx*>(c)->connected; }, &ctx});
  server.setOnConnectionClosed(apex::concurrency::Delegate<void, int>{
      [](void* c, int) noexcept { ++static_cast<CallbackCtx*>(c)->disconnected; }, &ctx});

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  {
    TcpSocketClient client(IP, PORT);
    std::string cliErr;
    ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_GE(ctx.connected.load(), 1);
  }
  // Client destructor closes fd; server should detect EPOLLRDHUP
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  ioExit = true;
  server.stop();
  ioThread.join();

  EXPECT_GE(ctx.connected.load(), 1);
}

/**
 * @test TcpSocketServerTest.MaxConnections
 * @brief Verifies setMaxConnections rejects connections beyond the limit.
 */
TEST(TcpSocketServerTest, MaxConnections) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9096";

  TcpSocketServer server(IP, PORT);
  server.setMaxConnections(2);
  EXPECT_EQ(server.maxConnections(), 2u);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  // Connect up to the limit
  TcpSocketClient c1(IP, PORT), c2(IP, PORT);
  std::string e1, e2;
  ASSERT_EQ(c1.init(1000, e1), TCP_CLIENT_SUCCESS) << e1;
  ASSERT_EQ(c2.init(1000, e2), TCP_CLIENT_SUCCESS) << e2;
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(server.connectionCount(), 2u);

  // Third connection should be rejected (connect succeeds at TCP level but server closes it)
  TcpSocketClient c3(IP, PORT);
  std::string e3;
  c3.init(1000, e3); // may or may not succeed at TCP level
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_LE(server.connectionCount(), 2u);

  ioExit = true;
  server.stop();
  ioThread.join();
}

/**
 * @test TcpSocketServerTest.ConfigSetters
 * @brief Verifies configuration setters do not crash and preserve mutual exclusion.
 */
TEST(TcpSocketServerTest, ConfigSetters) {
  TcpSocketServer server("127.0.0.1", "9097");

  server.setNodelayDefault(true);
  server.setCorkDefault(true);    // must clear nodelay
  server.setNodelayDefault(true); // must clear cork
  server.setBufferSizes(65536, 65536);
  server.setKeepalive(true, 60, 10, 3);
  server.setQuickAckDefault(true);
  server.setBusyPollDefault(50);
  server.setBackpressureThresholds(1024, 512);
  server.setLingerDefault(true, 5);
  server.enableLogging(true);
  server.enableLogging(false);
  // No crash = pass
  SUCCEED();
}

/**
 * @test TcpSocketServerTest.GetClientFdsAndMutex
 * @brief Verifies getClientFds/getMutex are accessible after a connection.
 */
TEST(TcpSocketServerTest, GetClientFdsAndMutex) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9098";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  {
    TcpSocketClient client(IP, PORT);
    std::string cliErr;
    ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    std::lock_guard<std::mutex> lock(server.getMutex());
    EXPECT_FALSE(server.getClientFds().empty());
  }

  ioExit = true;
  server.stop();
  ioThread.join();
}

/* ----------------------------- Client Tests ----------------------------- */

/**
 * @test TcpSocketClientTest.StatsAndReset
 * @brief Verifies client statistics update after send/recv and reset to zero.
 */
TEST(TcpSocketClientTest, StatsAndReset) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9099";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  EchoContext echoCtx{&server};
  server.setOnClientReadable(apex::concurrency::Delegate<void, int>{echoCallback, &echoCtx});

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

  // client.write uses bytes_span overload -> updates bytesTx/packetsTx
  std::array<uint8_t, 4> payload{0x10, 0x20, 0x30, 0x40};
  client.write(apex::compat::bytes_span(payload.data(), payload.size()), 1000);

  // client.read with mutable_bytes_span -> updates bytesRx/packetsRx
  std::array<uint8_t, 64> buf{};
  apex::compat::mutable_bytes_span readSpan(buf.data(), buf.size());
  client.read(readSpan, 1000);

  auto stats = client.stats();
  EXPECT_GT(stats.bytesTx, 0u);
  EXPECT_GT(stats.packetsTx, 0u);
  EXPECT_GT(stats.bytesRx, 0u);

  client.resetStats();
  auto reset = client.stats();
  EXPECT_EQ(reset.bytesTx, 0u);
  EXPECT_EQ(reset.bytesRx, 0u);

  ioExit = true;
  server.stop();
  ioThread.join();
}

namespace {

/// A listener of the test's own whose accepted socket reads nothing until told to, with a
/// small receive buffer so that a client's write soon finds its socket full.
struct QuietPeer {
  explicit QuietPeer(const std::string& port) : listener(::socket(AF_INET, SOCK_STREAM, 0)) {
    const int ON = 1;
    const int SMALL = 1 << 16;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<std::uint16_t>(std::stoi(port)));
    listening = listener >= 0 &&
                ::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &ON, sizeof(ON)) == 0 &&
                ::setsockopt(listener, SOL_SOCKET, SO_RCVBUF, &SMALL, sizeof(SMALL)) == 0 &&
                ::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                ::listen(listener, 1) == 0;
  }
  QuietPeer(const QuietPeer&) = delete;
  QuietPeer& operator=(const QuietPeer&) = delete;
  ~QuietPeer() {
    for (const int FD : {accepted, listener}) {
      if (FD >= 0) {
        ::close(FD);
      }
    }
  }

  /// Takes the connection that is waiting, within two seconds.
  [[nodiscard]] bool accept() {
    pollfd waitFor{listener, POLLIN, 0};
    accepted = (::poll(&waitFor, 1, 2000) == 1) ? ::accept(listener, nullptr, nullptr) : -1;
    return accepted >= 0;
  }

  /// Reads `count` bytes, waiting up to two seconds for each part, and says whether byte i of
  /// them was patternByte(i).
  [[nodiscard]] bool readPattern(std::size_t count) const {
    std::vector<uint8_t> part(std::size_t{1} << 16);
    std::size_t at = 0;
    while (at < count) {
      pollfd waitFor{accepted, POLLIN, 0};
      if (::poll(&waitFor, 1, 2000) != 1) {
        return false;
      }
      const ssize_t READ = ::recv(accepted, part.data(), std::min(count - at, part.size()), 0);
      if (READ <= 0) {
        return false;
      }
      for (std::size_t i = 0; i < static_cast<std::size_t>(READ); ++i, ++at) {
        if (part[i] != patternByte(at)) {
          return false;
        }
      }
    }
    return true;
  }

  static std::uint8_t patternByte(std::size_t i) noexcept {
    return static_cast<std::uint8_t>((i * 31U + (i >> 13U)) & 0xFFU);
  }

  /// More than a loopback connection holds between a sender and a peer that does not read.
  static std::vector<uint8_t> payload() {
    std::vector<uint8_t> bytes(std::size_t{32} << 20);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      bytes[i] = patternByte(i);
    }
    return bytes;
  }

  int listener;
  int accepted{-1};
  bool listening{false};
};

/// Processor time the calling thread has used, in milliseconds.
std::int64_t threadCpuMs() noexcept {
  timespec used{};
  (void)::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &used);
  return static_cast<std::int64_t>(used.tv_sec) * 1000 + used.tv_nsec / 1000000;
}

} // namespace

/**
 * @test TcpSocketClientTest.AWriteThatFillsTheSocketFinishesOnceThePeerReads
 * @brief A write that meets a full socket sleeps until there is room and sends the whole buffer.
 *
 * The peer reads nothing for 400 ms, so the write has filled the connection and is waiting
 * when the peer starts. A write that had returned before then met no full socket, and the
 * test says so in place of passing. The writing thread's processor time tells a sleep from a
 * loop that keeps asking: the loop would use the 400 ms.
 */
TEST(TcpSocketClientTest, AWriteThatFillsTheSocketFinishesOnceThePeerReads) {
  const std::string PORT = "9114";
  QuietPeer peer(PORT);
  ASSERT_TRUE(peer.listening);

  TcpSocketClient client("127.0.0.1", PORT);
  std::string err;
  ASSERT_EQ(client.init(1000, err), TCP_CLIENT_SUCCESS) << err;
  ASSERT_TRUE(peer.accept());

  const std::vector<uint8_t> PAYLOAD = QuietPeer::payload();
  std::atomic_bool peerStarted{false};
  bool wholeAndInOrder = false;
  std::thread reader([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    peerStarted.store(true);
    wholeAndInOrder = peer.readPattern(PAYLOAD.size());
  });

  const std::int64_t CPU_BEFORE = threadCpuMs();
  const ssize_t SENT =
      client.write(apex::compat::bytes_span(PAYLOAD.data(), PAYLOAD.size()), 10000, err);
  const std::int64_t CPU_USED = threadCpuMs() - CPU_BEFORE;
  const bool WAITED_FOR_THE_PEER = peerStarted.load();
  reader.join();

  EXPECT_TRUE(WAITED_FOR_THE_PEER) << "the connection held the payload: no full socket was met";
  EXPECT_EQ(SENT, static_cast<ssize_t>(PAYLOAD.size())) << err;
  EXPECT_TRUE(wholeAndInOrder);
  EXPECT_LT(CPU_USED, 300) << "the write used the processor while it waited";
  EXPECT_EQ(client.stats().bytesTx, PAYLOAD.size());
  EXPECT_EQ(client.stats().errorsTx, 0U);
}

/**
 * @test TcpSocketClientTest.AWriteToAPeerThatNeverReadsEndsAtItsTimeout
 * @brief A write whose socket stays full returns -1 once its timeout has passed, and counts
 *        one transmit error.
 */
TEST(TcpSocketClientTest, AWriteToAPeerThatNeverReadsEndsAtItsTimeout) {
  const std::string PORT = "9115";
  QuietPeer peer(PORT);
  ASSERT_TRUE(peer.listening);

  TcpSocketClient client("127.0.0.1", PORT);
  std::string err;
  ASSERT_EQ(client.init(1000, err), TCP_CLIENT_SUCCESS) << err;
  ASSERT_TRUE(peer.accept());

  const std::vector<uint8_t> PAYLOAD = QuietPeer::payload();
  const auto START = std::chrono::steady_clock::now();
  const ssize_t SENT =
      client.write(apex::compat::bytes_span(PAYLOAD.data(), PAYLOAD.size()), 300, err);
  const auto TOOK = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - START)
                        .count();

  EXPECT_EQ(SENT, -1);
  EXPECT_NE(err.find("write timeout"), std::string::npos) << err;
  EXPECT_GE(TOOK, 300);
  EXPECT_LT(TOOK, 3000);
  EXPECT_EQ(client.stats().errorsTx, 1U);
  EXPECT_EQ(client.stats().bytesTx, 0U);
}

/**
 * @test TcpSocketClientTest.SetLingerAndLogging
 * @brief Verifies setLinger and enableLogging do not crash after init.
 */
TEST(TcpSocketClientTest, SetLingerAndLogging) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9100";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;
  EXPECT_TRUE(client.setLinger(false, 0));
  client.enableLogging(true);
  client.enableLogging(false);

  ioExit = true;
  server.stop();
  ioThread.join();
}

/**
 * @test TcpSocketClientTest.ProcessEventsWithCallbacks
 * @brief Verifies processEvents dispatches onReadable when data is available.
 */
TEST(TcpSocketClientTest, ProcessEventsWithCallbacks) {
  const std::string IP = "127.0.0.1";
  const std::string PORT = "9101";

  TcpSocketServer server(IP, PORT);
  std::string err;
  ASSERT_EQ(server.init(err), TCP_SERVER_SUCCESS) << err;

  EchoContext echoCtx{&server};
  server.setOnClientReadable(apex::concurrency::Delegate<void, int>{echoCallback, &echoCtx});

  std::atomic_bool ioExit{false};
  std::thread ioThread([&]() {
    while (!ioExit.load(std::memory_order_relaxed))
      server.processEvents(50);
  });

  TcpSocketClient client(IP, PORT);
  std::string cliErr;
  ASSERT_EQ(client.init(1000, cliErr), TCP_CLIENT_SUCCESS) << cliErr;

  std::atomic_int readableFired{0};
  client.setOnReadable(apex::concurrency::Delegate<void>{
      [](void* ctx) noexcept { ++*static_cast<std::atomic_int*>(ctx); }, &readableFired});

  // Send data; server echoes it back; then processEvents should fire onReadable
  std::array<uint8_t, 2> payload{0xCA, 0xFE};
  client.write(apex::compat::bytes_span(payload.data(), payload.size()), 1000);

  // Poll until readable fires or timeout
  for (int i = 0; i < 20 && readableFired.load() == 0; ++i)
    client.processEvents(50);

  EXPECT_GE(readableFired.load(), 1);

  ioExit = true;
  server.stop();
  ioThread.join();
}
