# TCP Socket Library

**Namespace:** `apex::protocols::tcp`
**Platform:** Linux-only
**C++ Standard:** C++17
**Library:** `system_core_protocols_network_tcp`

High-performance, connection-oriented TCP socket implementation with epoll-based event loop, designed for real-time and embedded systems.

---

## Table of Contents

1. [Quick Reference](#1-quick-reference)
2. [When to Use](#2-when-to-use)
3. [Performance](#3-performance)
4. [Design Principles](#4-design-principles)
5. [API Reference](#5-api-reference)
6. [Usage Examples](#6-usage-examples)
7. [Testing](#7-testing)
8. [See Also](#8-see-also)

---

## 1. Quick Reference

| Component         | Purpose                             | RT-Safe I/O                                                                                                                                                                              |
| ----------------- | ----------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `TcpSocketServer` | Accept connections, stream I/O      | No: nonblocking system calls. A read repeats `recv` until its buffer is full or nothing more is waiting; a write is one `send`, and an `epoll_ctl` call when the socket takes part of it |
| `TcpSocketClient` | Connect to server, request/response | No: waits in `epoll_wait` up to its timeout                                                                                                                                              |

### Headers

```cpp
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketServer.hpp"
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketClient.hpp"
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpTypes.hpp"
```

---

## 2. When to Use

| Scenario                                             | Use TCP?              |
| ---------------------------------------------------- | --------------------- |
| Need reliable, ordered byte stream                   | Yes                   |
| Large data transfers                                 | Yes                   |
| Connection state matters (connect/disconnect events) | Yes                   |
| Need guaranteed delivery                             | Yes                   |
| Low-latency small messages                           | Consider UDP          |
| Same-machine IPC                                     | Consider Unix sockets |

### TCP vs UDP vs Unix

| Aspect             | TCP                    | UDP         | Unix Socket     |
| ------------------ | ---------------------- | ----------- | --------------- |
| Delivery           | Guaranteed, ordered    | Best-effort | Guaranteed      |
| Latency            | ~10.5 us               | ~8.3 us     | ~7.5 us         |
| Connection         | Stateful               | Stateless   | Stateful        |
| Message boundaries | Stream (no boundaries) | Preserved   | Stream or dgram |
| Scope              | Network                | Network     | Same machine    |

---

## 3. Performance

Figures from the module's benchmark on two aarch64 hosts, measured
2026-12-31 with the GCC 13 release build. Each is the median of the
runs, with the lowest and the highest run beside it. The figures
describe those hosts and that build. No figure here is a budget.

- **Thor**: a Jetson AGX Thor, 14 cores, Linux 6.8, pinned to six cores
  with the clocks locked; six runs of 15 repeats.
- **Pi 4**: a Raspberry Pi 4, four Cortex-A72 cores, Linux 6.18, as it
  boots: the `ondemand` governor and nothing pinned; five runs of 15
  repeats.

Client and server are in the benchmark's own process, on loopback: the
server's event loop on one thread, the client's calls on another.

### Echo Round Trip

A client `write()`, the server's echo of every byte, and the client's
`read()` of the whole payload. Each case fails if an echo comes back
short or the server could not write one whole.

| Echo                        | Thor    | Thor, lowest and highest run | Pi 4    | Pi 4, lowest and highest run |
| --------------------------- | ------- | ---------------------------- | ------- | ---------------------------- |
| One client, 64 B            | 9.70 us | 7.43 to 10.5 us              | 51.6 us | 51.3 to 52.0 us              |
| One client, 1 KB            | 7.75 us | 7.30 to 10.8 us              | 52.8 us | 52.8 to 52.9 us              |
| One client, 16 KB           | 21.7 us | 21.7 to 34.7 us              | 97.9 us | 97.5 to 98.7 us              |
| Four clients in turn, 256 B | 7.28 us | 7.26 to 10.8 us              | 52.5 us | 52.4 to 52.5 us              |

On the Thor the repeats inside one run spread by as much as 28 to 45
percent of their mean on the rows of 4 KB and less, so the runs' medians
spread as the table shows; on the Pi by 2 percent at the most.

### Payload Size

The one-client echo again, by payload. The benchmark's echo callback
reads 4,096 bytes at a call, so a larger payload takes several reads
and several writes.

| Payload | Thor    | Thor, lowest and highest run | Pi 4    | Pi 4, lowest and highest run |
| ------- | ------- | ---------------------------- | ------- | ---------------------------- |
| 32 B    | 7.23 us | 7.17 to 8.29 us              | 51.8 us | 51.5 to 51.9 us              |
| 256 B   | 7.25 us | 7.24 to 9.99 us              | 52.0 us | 51.6 to 52.2 us              |
| 4 KB    | 7.94 us | 7.89 to 10.5 us              | 53.1 us | 53.0 to 54.4 us              |
| 8 KB    | 14.0 us | 13.6 to 20.8 us              | 60.3 us | 60.0 to 61.1 us              |
| 32 KB   | 39.2 us | 39.1 to 54.6 us              | 173 us  | 173 to 175 us                |

### Write Without a Reply

A client `write()` of 1 KB to a server that reads and discards. The
case fails if a write does not take the whole payload within its
timeout.

| Write          | Thor   | Thor, lowest and highest run | Pi 4    | Pi 4, lowest and highest run |
| -------------- | ------ | ---------------------------- | ------- | ---------------------------- |
| 1 KB, no reply | 987 ns | 960 to 996 ns                | 1.92 us | 1.90 to 1.98 us              |

### Memory Footprint

| Component         | Object                              | Heap                                                                                                                                   |
| ----------------- | ----------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------- |
| `TcpSocketServer` | 504 bytes on x86-64, 512 on aarch64 | Client set, grown at accept; a `writeAll()` list above 64 clients                                                                      |
| `TcpSocketClient` | 296 bytes                           | 0 after init, except the optional `error` text that a timeout or a failed call writes; a trace or readiness callback's work is its own |
| `ConnectionStats` | 56 bytes                            | 0                                                                                                                                      |

Object sizes are `sizeof` with libstdc++ (clang 21 on x86-64, GCC 13 on aarch64).

---

## 4. Design Principles

### Zero-Allocation I/O

- All read/write paths use caller-provided buffers
- The server's `read()` and `write()` allocate nothing unless a call fails and the caller passed a string for the error text, and `writeAll()` nothing up to 64 clients; accepting a connection adds to the client set, which allocates
- Callbacks use `Delegate` (no `std::function` heap allocation)

### Epoll-Driven Event Loop

Single epoll instance owns all waiting (accept + client I/O) via `processEvents()`. Nonblocking I/O helpers never wait; they return immediately (EAGAIN-safe).

The server queues nothing for a client. A write the socket cannot take whole is not finished later: `write()` returns what the kernel took and keeps neither the rest nor where it starts. What it took is in the stream for good, so a caller that sends frames and writes the next frame after a part of one has broken that client's stream: the receiver reads the next frame as the rest of the cut one. Such a caller either keeps the rest and sends it first, or closes the client. `writeAll()` makes one `write()` for each client and returns how many did not take the whole buffer, a failed send among them; the count does not say which clients, how much each took, or that the others have received anything. Its optional callback is told each such client and what its `write()` returned, and may close it.

A `write()` that takes less than its buffer leaves that client a writable interest. A client has one at most: two writes cut short before the next `processEvents()` get one call of the `setOnClientWritable()` callback between them, when the socket has room again, and not one each. The caller keeps what is left of each buffer, in order, and sends it at the callback. A write made inside the callback that again takes less asks for the next call.

A callback may close any client, its own or another, with `closeConnection()`, and so may the caller between two calls of `processEvents()`; it is not called from another thread. A pass of `processEvents()` gathers events for several clients before it tells any of them, and a closed client's descriptor number is free for the next accept. Closing a client withdraws what the running pass still holds for it, so an event gathered for a closed client is never told to a client accepted on its number. A callback may also call `processEvents()` itself: the close then withdraws the client's events from every pass on the stack, the interrupted ones included. `closeConnection()` does nothing for a number that is not a client. The `setOnConnectionClosed()` callback is called once for each client, while the client is still in the set and its socket open; a `closeConnection()` for that client from inside the callback does nothing, and the close finishes when the callback returns.

### Platform: Linux-Only

This library requires Linux-specific APIs and cannot run on bare-metal targets:

- **epoll:** Event-driven I/O multiplexing for server and client
- **POSIX sockets:** `socket()`, `bind()`, `listen()`, `accept()`, `connect()`
- **TCP socket options:** `TCP_NODELAY`, `TCP_CORK`, `TCP_QUICKACK`, `SO_KEEPALIVE`
- **eventfd:** Stop signal for breaking `epoll_wait()` from another thread
- **fcntl:** Nonblocking mode configuration

These dependencies are fundamental to the implementation, not incidental. TCP requires a kernel network stack.

---

## 5. API Reference

### TcpSocketServer

```cpp
/**
 * @brief Constructs a TCP server with bind address and port.
 * @param addr Bind address (empty for INADDR_ANY).
 * @param port Port number as string.
 * @note NOT RT-safe: Allocates string storage.
 */
TcpSocketServer(const std::string& addr, const std::string& port);

/**
 * @brief Initializes the server: socket, bind, listen, epoll setup.
 * @param error Optional output for error message.
 * @return Status code from TcpServerStatus.
 * @note NOT RT-safe: System calls, memory allocation.
 */
uint8_t init(std::optional<std::reference_wrapper<std::string>> error = std::nullopt);

// I/O (NOT RT-safe: nonblocking system calls. read() repeats recv until the buffer is full,
// nothing more is waiting, the peer has closed or a call fails; write() is one send, and
// adds an epoll_ctl call when the socket takes less than the buffer. No allocation unless
// a failed call fills `error`)
ssize_t read(int clientfd, apex::compat::bytes_span bytes,
             std::optional<std::reference_wrapper<std::string>> error = std::nullopt);
ssize_t write(int clientfd, apex::compat::bytes_span bytes,
              std::optional<std::reference_wrapper<std::string>> error = std::nullopt);
// NOT RT-safe: lists the clients under a lock, then one write() for each; no allocation up to
// 64 clients. Returns how many clients did not take the whole buffer; onIncomplete is told
// each of them and what its write() returned.
std::size_t writeAll(apex::compat::bytes_span bytes, IncompleteWrite onIncomplete = {});
// NOT RT-safe: modifies client set under lock. Event-loop thread only; no-op for a non-client.
void closeConnection(int clientfd);
// NOT RT-safe: closeConnection() for every client, the closed callback told once for each.
// The server allocates nothing to go through them; the callback's work is its own.
// Event-loop thread only.
void closeAllConnections();

// Event loop
void processEvents(int timeoutMilliSecs);  // NOT RT-safe: blocks on epoll_wait
void stop();                                // NOT RT-safe: one write to an eventfd, no wait

// Callbacks (RT-safe Delegate, no heap allocation)
void setOnNewConnection(apex::concurrency::Delegate<void, int> callback);
void setOnClientReadable(apex::concurrency::Delegate<void, int> callback);
void setOnClientWritable(apex::concurrency::Delegate<void, int> callback);
void setOnConnectionClosed(apex::concurrency::Delegate<void, int> callback);

// Configuration (RT-safe: sets member variables)
void setMaxConnections(size_t maxConns);
void setNodelayDefault(bool on);     // TCP_NODELAY
void setCorkDefault(bool on);        // TCP_CORK
void setKeepalive(bool on, int idleSec, int intvlSec, int cnt);
void setBufferSizes(int rcvBytes, int sndBytes);
void setLingerDefault(bool enable, int timeoutSecs);

// Statistics
ConnectionStats stats() const noexcept;   // RT-safe
void resetStats() noexcept;               // RT-safe
size_t connectionCount() const;           // NOT RT-safe: acquires mutex
```

### TcpSocketClient

```cpp
/**
 * @brief Constructs a TCP client for the specified server.
 * @param addr Server address.
 * @param port Server port.
 * @note NOT RT-safe: Allocates string storage.
 */
TcpSocketClient(const std::string& addr, const std::string& port);

/**
 * @brief Initializes the client: connect with timeout, epoll setup.
 * @param timeoutMilliSecs Connection timeout.
 * @param error Optional output for error message.
 * @return Status code from TcpClientStatus.
 * @note NOT RT-safe: System calls, memory allocation.
 */
uint8_t init(int timeoutMilliSecs,
             std::optional<std::reference_wrapper<std::string>> error = std::nullopt);

// I/O (NOT RT-safe: read() waits for data and write() for room in the socket, each up to
// its timeout; write() returns -1 when the whole buffer was not sent in that time)
ssize_t read(apex::compat::mutable_bytes_span bytes, int timeoutMilliSecs,
             std::optional<std::reference_wrapper<std::string>> error = std::nullopt);
ssize_t write(apex::compat::bytes_span bytes, int timeoutMilliSecs,
              std::optional<std::reference_wrapper<std::string>> error = std::nullopt);

// Event loop
void processEvents(int timeoutMilliSecs);  // NOT RT-safe: blocks on epoll_wait

// Callbacks (RT-safe Delegate, no heap allocation)
void setOnReadable(apex::concurrency::Delegate<void> callback);
// The client asks for readable events only: processEvents() has no writable event to pass on.
void setOnWritable(apex::concurrency::Delegate<void> callback);

// Statistics
ConnectionStats stats() const noexcept;  // RT-safe
void resetStats() noexcept;              // RT-safe
```

---

## 6. Usage Examples

### Echo Server

```cpp
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketServer.hpp"

using namespace apex::protocols::tcp;

struct EchoContext {
  TcpSocketServer* server;
};

void echoCallback(void* ctx, int clientfd) noexcept {
  auto* ec = static_cast<EchoContext*>(ctx);
  std::array<uint8_t, 4096> buf{};
  // One event reports an arrival, however large: read until a read comes back short.
  ssize_t n = 0;
  do {
    n = ec->server->read(clientfd, buf, 0);
    if (n > 0) {
      apex::compat::bytes_span out(buf.data(), static_cast<size_t>(n));
      (void)ec->server->write(clientfd, out);
    }
  } while (n == static_cast<ssize_t>(buf.size()));
}

int main() {
  TcpSocketServer server("0.0.0.0", "9000");
  std::string error;
  if (server.init(error) != TCP_SERVER_SUCCESS) {
    std::cerr << "Init failed: " << error << "\n";
    return 1;
  }

  EchoContext ctx{&server};
  server.setOnClientReadable(
      apex::concurrency::Delegate<void, int>{echoCallback, &ctx});

  while (true) {
    server.processEvents(100);
  }
}
```

### Client Request/Response

```cpp
#include "src/system/core/infrastructure/protocols/network/tcp/inc/TcpSocketClient.hpp"

using namespace apex::protocols::tcp;

int main() {
  TcpSocketClient client("127.0.0.1", "9000");
  std::string error;
  if (client.init(1000, error) != TCP_CLIENT_SUCCESS) {
    std::cerr << "Connect failed: " << error << "\n";
    return 1;
  }

  // Send request
  std::array<uint8_t, 64> request{/* ... */};
  client.write(apex::compat::bytes_span(request.data(), request.size()), 1000);

  // Read response
  std::array<uint8_t, 1024> response{};
  ssize_t n = client.read(
      apex::compat::mutable_bytes_span(response.data(), response.size()), 1000);
  if (n > 0) {
    // Process response...
  }
}
```

---

## 7. Testing

### Test Organization

| Directory | Type | Tests | Runs with `make test` |
| --------- | ---- | ----- | --------------------- |
| `utst/`   | Unit | 34    | Yes                   |
| `ptst/`   | Perf | 6     | No (manual)           |

### Test Requirements

- Linux with loopback networking (all modern distributions)
- No special hardware required
- Docker environment provides required permissions

---

## 8. See Also

- **UDP Sockets** (`../udp/`) - For datagram-based communication
- **Unix Sockets** (`../unix/`) - For local IPC (lower latency)
- **Framing Protocols** (`../../framing/`) - SLIP/COBS for message boundaries over TCP
- **CAN Bus** (`../../fieldbus/can/`) - For broadcast bus networks
- **ByteTrace** (`../../common/inc/ByteTrace.hpp`) - Byte-level tracing mixin
