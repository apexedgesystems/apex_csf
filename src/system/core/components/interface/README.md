# Interface Library

**Namespace:** `system_core::interface`
**Platform:** Linux (POSIX)
**C++ Standard:** C++23

External command/telemetry interface for bidirectional communication with ground systems or external clients over TCP using the APROTO protocol with configurable framing (SLIP or COBS).

---

## Table of Contents

1. [Quick Reference](#1-quick-reference)
2. [When to Use](#2-when-to-use)
3. [Performance](#3-performance)
4. [Architecture](#4-architecture)
5. [Key Features](#5-key-features)
6. [API Reference](#6-api-reference)
7. [Usage Examples](#7-usage-examples)
8. [Requirements](#8-requirements)
9. [Testing](#9-testing)
10. [See Also](#10-see-also)

---

## 1. Quick Reference

| Component               | Purpose                                     | RT-Safe |
| ----------------------- | ------------------------------------------- | ------- |
| `InterfaceBase`         | Abstract socket management, RX/TX pipes     | Partial |
| `ApexInterface`         | Concrete APROTO implementation with routing | Partial |
| `BufferPool`            | Lock-free buffer pool                       | Depends |
| `ComponentQueues`       | Per-component lock-free queue pairs         | Depends |
| `MessageBuffer`         | Zero-copy message buffer with refcount      | Depends |
| `ApexInterfaceTunables` | Configuration struct (host, port, framing)  | Yes     |
| `Status`                | Typed status codes                          | Yes     |

### Quick Example

```cpp
#include "src/system/core/components/interface/inc/ApexInterface.hpp"

using system_core::interface::ApexInterface;
using system_core::interface::ApexInterfaceTunables;
using system_core::interface::FramingType;
using system_core::interface::Status;

// Create interface
ApexInterface iface;

// Configure tunables
ApexInterfaceTunables tun{};
std::snprintf(tun.host.data(), tun.host.size(), "0.0.0.0");
tun.port = 9000;
tun.framing = FramingType::SLIP;

// Configure and start
Status st = iface.configure(tun);
if (st != Status::SUCCESS) {
  // Handle error
}

// Connect registry for component routing
iface.setRegistry(&registry);

// Poll in scheduler task or main loop
iface.pollSockets(10);  // 10ms timeout
```

---

## 2. When to Use

| Scenario                                                   | Use This Library?                                         |
| ---------------------------------------------------------- | --------------------------------------------------------- |
| Bidirectional cmd/tlm over TCP with APROTO routing         | Yes -- `ApexInterface`                                    |
| Per-component async command/telemetry queues               | Yes -- `ComponentQueues`                                  |
| Zero-copy message passing between interface and components | Yes -- `BufferPool` + `MessageBuffer`                     |
| Internal component-to-component messaging                  | Yes -- `postInternalCommand()` / `postMulticastCommand()` |
| Raw TCP/UDP socket management                              | No -- use `protocols/network/tcp` or `udp` directly       |
| Serial/UART communication                                  | No -- use `protocols/serial/uart`                         |

**Design intent:** External communication component for the executive. Single TCP socket with APROTO protocol, configurable framing (SLIP/COBS), lock-free queue routing to registered components. In its own work, a runtime post or drain takes no lock and allocates no queue or buffer storage. A component's command handler is that component's code, and the interface promises nothing about what it locks, allocates or how long it runs. How long a post or drain takes depends on queue and pool contention, on those handlers and, for the poll, on socket I/O. The RT-Safety Summary gives each operation's label.

---

## 3. Performance

Figures from the module's benchmark on two aarch64 hosts, measured
2026-12-30 with the GCC 13 release build and glibc's allocator. Each is
the median of the runs, with the lowest and the highest run beside it.
A timed body counts each call that fails; that count, what the calls
produced and the end state of the pool and the queues are checked after
the runs, so a case fails when a call it timed did not do its work. The
figures describe those hosts and that build. No figure here is a budget.

- **Thor**: a Jetson AGX Thor, 14 cores, Linux 6.8, pinned to six cores
  with the clocks locked; six runs of 15 repeats.
- **Pi 4**: a Raspberry Pi 4, four Cortex-A72 cores, Linux 6.18, as it
  boots: the `ondemand` governor and nothing pinned; five runs of 15
  repeats.

### Buffer Pool Operations

| Operation                                     | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| --------------------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| Acquire and release                           | 21.7 ns | 20.0 to 22.3 ns              | 46M/s     | 55.8 ns | 55.6 to 56.2 ns              |
| Acquire, copy 256 bytes, release              | 24.9 ns | 23.0 to 25.1 ns              | 40M/s     | 84.5 ns | 84.0 to 88.0 ns              |
| Acquire all 32 buffers of a pool, release all | 641 ns  | 633 to 1034 ns               | 1.6M/s    | 1.81 us | 1.70 to 1.82 us              |
| Acquire, share four ways, release four times  | 61.9 ns | 61.8 to 63.1 ns              | 16M/s     | 144 ns  | 142 to 145 ns                |
| Acquire and release, four threads on one pool | 308 ns  | 281 to 338 ns                | 3.2M/s    | 377 ns  | 366 to 401 ns                |

One of the six Thor runs read 1.03 us for the 32-buffer row; the other
five read 633 to 643 ns.

The four-thread row is one thread's time for an acquire and a release
while the others do the same on a pool of 128 buffers; the threads are
running before the measurement starts. On the Pi, which has four cores,
that row ran three threads.

That row is an average. A thread that acquires and releases without pause
can hold up another thread's call on the same pool, and by how much
depends on the core. With one such thread, a probe that timed every call
of a second thread for 10 s, three times, read on the Pi a longest acquire
of 14 to 80 ms and a longest release of 92 to 168 ms; on the Thor, with
one to six such threads, the longest call was 19 us. `BufferPool.hpp` says
what bounds one atomic update on each kind of core (Atomic updates).

### Queue Operations

The queues carry `MessageBuffer` pointers.

| Operation                         | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| --------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| `SPSCQueue` push and pop          | 35.5 ns | 33.6 to 35.8 ns              | 28M/s     | 103 ns  | 97.0 to 103 ns               |
| `LockFreeQueue` push and pop      | 48.2 ns | 47.5 to 48.5 ns              | 21M/s     | 137 ns  | 136 to 141 ns                |
| `QueueManager` lookup by full UID | 3.8 ns  | 3.8 to 3.9 ns                | 264M/s    | 15.6 ns | 15.3 to 15.6 ns              |

### Internal Bus

Each row is a post, the delivery and the buffer's release.

| Operation                                       | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| ----------------------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| Command of 64 bytes to one component            | 56.8 ns | 56.5 to 57.9 ns              | 18M/s     | 208 ns  | 205 to 220 ns                |
| Telemetry of 128 bytes, encoded at the boundary | 75.2 ns | 74.6 to 77.0 ns              | 13M/s     | 258 ns  | 254 to 261 ns                |
| Command of 32 bytes shared by four recipients   | 169 ns  | 168 to 196 ns                | 5.9M/s    | 650 ns  | 614 to 667 ns                |
| Command of 16 bytes broadcast to eight          | 321 ns  | 320 to 322 ns                | 3.1M/s    | 1.34 us | 1.24 to 1.36 us              |

The four-recipient row has a second level on the Thor: two of the six
runs read 196 ns and the other four 168 to 169 ns. What sets the level
is not established.

### Protocol Codecs

| Operation                                 | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| ----------------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| APROTO header encode                      | 6.5 ns  | 6.4 to 6.6 ns                | 153M/s    | 16.1 ns | 16.1 to 16.1 ns              |
| APROTO header decode                      | 22.6 ns | 21.9 to 22.7 ns              | 44M/s     | 42.7 ns | 42.4 to 46.2 ns              |
| APROTO encode and decode, 64-byte payload | 48.4 ns | 48.3 to 48.6 ns              | 21M/s     | 83.0 ns | 81.9 to 84.0 ns              |
| APROTO encode, 1 KiB payload              | 18.6 ns | 18.5 to 18.8 ns              | 54M/s     | 134 ns  | 124 to 137 ns                |
| SLIP encode of a 22-byte packet           | 29.1 ns | 29.1 to 29.2 ns              | 34M/s     | 105 ns  | 105 to 114 ns                |
| SLIP decode of that frame                 | 16.3 ns | 16.3 to 16.4 ns              | 61M/s     | 72.6 ns | 72.4 to 72.7 ns              |

### Full Pipeline

| Operation                                              | Thor    | Thor, lowest and highest run | Thor rate | Pi 4   | Pi 4, lowest and highest run |
| ------------------------------------------------------ | ------- | ---------------------------- | --------- | ------ | ---------------------------- |
| RX: SLIP decode, APROTO parse, buffer acquire and copy | 66.2 ns | 65.8 to 66.4 ns              | 15M/s     | 203 ns | 201 to 205 ns                |
| TX: buffer read, APROTO encode, SLIP frame             | 137 ns  | 136 to 137 ns                | 7.3M/s    | 554 ns | 553 to 558 ns                |
| Internal bus round trip: post, queue, drain, dispatch  | 46.6 ns | 46.4 to 48.2 ns              | 21M/s     | 150 ns | 149 to 155 ns                |

### TX Wire and Chain

The frame is a SLIP-framed telemetry packet of 128 bytes, sent over
loopback TCP to a client thread in the benchmark's own process. In the
two wire rows the client discards what it reads; in the two chain rows
it counts frame delimiters and bytes. The client thread is bound to one
core and the sending thread is kept off that core. That is the
arrangement these rows were measured in, not one a deployment is sure to
have: a client in another process runs wherever the scheduler puts it.
How often the client wakes was not measured.

| Operation                                    | Thor    | Thor, lowest and highest run | Thor frames/s | Pi 4    | Pi 4, lowest and highest run |
| -------------------------------------------- | ------- | ---------------------------- | ------------- | ------- | ---------------------------- |
| Wire write, one frame a call                 | 3.57 us | 3.56 to 3.60 us              | 280K          | 11.1 us | 11.0 to 11.2 us              |
| Wire write, 64 frames a call                 | 4.53 us | 4.37 to 4.61 us              | 14M           | 13.8 us | 13.8 to 14.0 us              |
| Chain drain, 32 frames a tick                | 125 us  | 123 to 130 us                | 256K          | 482 us  | 476 to 482 us                |
| Burst, 8 ticks of 32 frames before one flush | 991 us  | 969 to 1013 us               | n/a           | 3.75 ms | 3.64 to 3.80 ms              |

Before its runs each of the four cases requires the placement
(a refused affinity call fails the case, and with one CPU allowed the
case is skipped, since the row would not be this one), and after them it
checks that the client is still bound to its core and the sender still
kept off it. Each chain case also checks that the client received two
delimiters for every frame posted and at least the payload bytes, and
that the interface counted no dropped frame; a run that loses a frame
fails and publishes no figure for delivered work.

A chain tick of 32 frames (post, outbox drain, pipe, flush, SLIP, one
`send()` for each frame) is 15.1 us per frame on the Pi and 3.9 us on the
Thor. The wire rows are another benchmark body, a bare `send()` loop:
11.1 us and 3.6 us for one frame a call, and 0.22 us and 0.07 us per
frame at 64 frames a call. The two bodies differ in more than the system
call, so the difference between them is not the cost of the rest of the
chain; what the pair shows is that a bare `send()` per frame is already
of the chain's order, and that writing frames together is far cheaper
per frame, which the interface does not do.

A client that shares the sender's core gives other figures, and they are
not in the table. In runs on the Thor sampled once a second, the chain
drain then read near 70 us and the burst near 550 us with the sender
switched out about as often as the client slept, and in three runs the
sender filled the socket and frames were lost. A core of its own is not
an idle core: a run made while other work loaded the client's core lost
frames in the same way, and failed.

Wire throughput scales as external-I/O poll cadence x TX pipe depth (1 ms
x 256 messages by default). A frame is dropped when no buffer is free,
when the TX pipe is full, or when a client's socket takes none of it;
each is counted per server, summed by `txDropCount()` and reported in
the statistics summary. A client whose socket takes part of a frame is
closed at that frame and counted by `txPartialFrameCloses()`: the part
is in its stream, and a frame written after it would be read as its
rest. The client sees its connection end and connects again; nothing is
kept to send it later.

A live run recorded on 2026-09-11 (Raspberry Pi 4, aarch64, SCHED_FIFO)
sustained 32,000 telemetry frames/s at 0.999 delivery (32 channels x
1 kHz) with zero vehicle-side drops and zero steady-state RT overruns. It
has not been repeated on the current build.

### Where the Time Goes

Sampling profiles of two cases on the Thor, recorded 2026-12-12
(`perf record`, about 15,000 samples each, one core).

**TX pipeline:**

| Function               | Self time |
| ---------------------- | --------- |
| `slip::encode`         | 82.4%     |
| `aproto::encodePacket` | 7.1%      |
| The benchmark's loop   | 4.9%      |
| `aproto::buildHeader`  | 4.2%      |

**Command shared by four recipients:**

| Function                                    | Self time |
| ------------------------------------------- | --------- |
| `ApexInterface::postMulticastCommand`       | 32.3%     |
| The compiler's atomic helpers, four of them | 23.0%     |
| `ApexInterface::drainCommandsToComponents`  | 17.2%     |
| `BufferPool::release`                       | 14.9%     |
| `BufferPool::acquire`                       | 5.6%      |
| `QueueManager::get`                         | 3.3%      |

The atomic helpers are the out-of-line calls GCC emits for each atomic
update on aarch64 unless the build names a CPU with the LSE instructions.
The case ran at 172 ns under the profiler.

---

## 4. Architecture

### Design Philosophy

**Single TCP socket for bidirectional cmd/tlm traffic with APROTO routing.**

| Component         | Responsibility                      |
| ----------------- | ----------------------------------- |
| `InterfaceBase`   | Socket lifecycle, RX/TX pipes       |
| `ApexInterface`   | APROTO routing, framing, system ops |
| `QueueManager`    | Per-component async queue pairs     |
| `ComponentQueues` | Lock-free queues for each model     |

This separation enables:

- Protocol-agnostic socket management in base class
- Configurable framing (SLIP/COBS) without socket changes
- Lock-free command/telemetry routing to components

### Library Structure

| File                               | Component               | Purpose                        |
| ---------------------------------- | ----------------------- | ------------------------------ |
| `InterfaceBase.hpp`                | `InterfaceBase`         | Abstract socket management     |
| `ApexInterface.hpp`                | `ApexInterface`         | Concrete APROTO implementation |
| `InterfaceStatus.hpp`              | `Status`                | Typed status codes             |
| `ApexInterfaceTunables.hpp`        | `ApexInterfaceTunables` | Configuration struct           |
| `ComponentQueues.hpp`              | `ComponentQueues`       | Per-component queue pairs      |
| `MessageBuffer.hpp`                | `MessageBuffer`         | Zero-copy message buffer       |
| `BufferPool.hpp`                   | `BufferPool`            | Lock-free buffer pool          |
| `InterfaceSocketConfiguration.hpp` | Config structs          | Socket endpoint config         |

---

## 5. Key Features

### APROTO Protocol

Commands and telemetry use the APROTO packet format:

```
APROTO Packet (14-byte header + payload)
+--------------------------------------------+
| Byte 0-1:  Magic ("AP" = 0x4150)           |
| Byte 2:    Version (1)                     |
| Byte 3:    Flags                           |
|   [0] internalOrigin (0=external, 1=internal)|
|   [1] isResponse (0=cmd, 1=response)       |
|   [2] ackRequested                         |
|   [3] crcPresent                           |
| Byte 4-7:  fullUid (target component)      |
| Byte 8-9:  Opcode                          |
| Byte 10-11: Sequence number                |
| Byte 12-13: Payload length                 |
+--------------------------------------------+
| Payload (0-65535 bytes)                    |
+--------------------------------------------+
| Optional CRC32 (4 bytes if flags.crc=1)    |
+--------------------------------------------+
```

### Receive Streams

TCP is a byte stream and a frame may arrive in pieces. `ApexInterface`
keeps what it has read of an unfinished frame apart for each client: every
client that has sent bytes has a receive stream of its own, with its own
decoder state and frame storage. One client's unfinished frame is never
continued by another client's bytes, and several clients may send at once.

A stream is taken at a client's first bytes and freed when its connection
closes, whichever side closed it, or when the interface shuts down. A
client holds its stream for as long as it is connected, between commands
too. There are `RX_STREAMS_MAX` (8) streams of `FRAME_BUFFER_MAX` (8,192)
bytes, held in the interface itself, so a client's decoder state and frame
storage are not allocated when it connects or sends. The TCP server's own
set of connected clients does grow with each connection.
A client that sends when every stream is taken is closed and counted by
`rxClientsRefused()`: a deployment keeps at most eight clients that send
commands connected, and disconnects the ones that are idle. A client that
only listens takes no stream: the limit is on senders, not on connections.

A class that derives from `InterfaceBase` is given the client with each
read (`processBytesRx(serverId, client, rxData)`) and told when a client's
connection has closed (`clientClosed(serverId, client)`); `shutdown()`
closes every client still connected and tells each one. Returning false
from `processBytesRx()` closes the client.

### System Opcodes (0x0000-0x00FF)

| Opcode | Name       | Description                                         |
| ------ | ---------- | --------------------------------------------------- |
| 0x0000 | NOOP       | No operation, ACK only                              |
| 0x0001 | PING       | Echo payload back                                   |
| 0x0002 | GET_STATUS | Return interface status                             |
| 0x0003 | RESET      | ACK only: a client's decoder restarts at each frame |

### Component Routing

Opcodes 0x0100+ are routed to components via Registry:

1. Lookup component by `fullUid`
2. Push to component's command inbox (async)
3. Component processes in `step()`, pushes response to tlm outbox
4. Interface drains tlm outbox during poll

### Zero-Copy Messaging

The interface uses a zero-copy architecture with pointer-based queues:

**MessageBuffer**: Actual-size allocation (not fixed 4KB) with APROTO metadata.

**BufferPool**: Lock-free buffer pool with pre-allocated buffers and one free bit per buffer. `acquire()` and `release()` take no lock and allocate nothing. `release()` returns a held buffer with one atomic update that cannot be refused, so a buffer is never lost to what other threads are doing, and the pool adds no loop of its own; a pointer that is not one of the pool's buffers is refused with `false` in every build before anything is read or written through it: how long that update takes depends on the target and the build (`BufferPool.hpp`, Atomic updates); `acquire()` retries only when another thread took or returned a buffer of the same 64-buffer word, with no per-caller retry bound. Which free buffer `acquire()` returns is unspecified.

**Pointer-based queues**: queues of `MessageBuffer*` instead of copying large structs. A component's command inbox and telemetry outbox both take several producers: under the multi-thread scheduler more than one task can post for the same component. Each has one consumer, the drain that pops it: `drainCommandsToComponents()` on the thread that owns component dispatch, `drainTelemetryOutboxes()` on the external I/O thread. Nothing else may pop either queue while its drain can run, the holder of a `getQueues()` pointer included.

**Interface-owned lifecycle**: ApexInterface manages all buffer allocation/release.

```cpp
// Interface owns BufferPool (pre-allocated at configure())
// Buffers allocated from pool on RX, released after dispatch

// Components receive handleCommand() callback (no buffer knowledge)
void MyComponent::handleCommand(const AprotoHeader& hdr,
                                apex::compat::rospan<std::uint8_t> payload) {
  // Process command directly from buffer
  // No copying, no buffer management
}

// Internal messaging uses same zero-copy pattern
iface.postInternalCommand(targetUid, opcode, payload);  // Interface allocates buffer
```

**Memory savings**: 99.8% reduction (384KB -> 768 bytes per component)

### RT-Safety Summary

| Operation                     | RT-Safe | Notes                              |
| ----------------------------- | ------- | ---------------------------------- |
| `configure()`                 | No      | Network setup, allocations         |
| `shutdown()`                  | No      | Tears down servers                 |
| `pollSockets()`               | No      | Socket system calls                |
| `allocateQueues()`            | No      | Before freeze only                 |
| `getQueues()`                 | Yes     | O(1) lookup                        |
| `postInternalCommand()`       | Depends | Pool acquire and queue push        |
| `postInternalTelemetry()`     | Depends | Pool acquire and queue push        |
| `drainTelemetryOutboxes()`    | Depends | Runs until the outboxes are empty  |
| `drainCompletionFrames()`     | Depends | Pool release per completed command |
| `drainCommandsToComponents()` | Depends | Runs the component handlers        |

"Depends" is the RT-DEPENDS label of the headers. The operations marked Yes
or Depends take no lock of their own and allocate no queue or buffer storage. A
post repeats its pool acquire and its queue push while other posters contend
for the same pool or queue. A drain's work grows with the messages waiting,
and each message ends in a `BufferPool::release()`, whose bound is the
target's bound on one atomic update (`BufferPool.hpp`, Atomic updates). The
command drain also runs each component's `handleCommand()`, which may grow
its response on the heap. `pollSockets()` waits for socket events up to its
timeout, reads what clients sent, then sends every frame waiting in the
transmit pipe to every TCP client, without blocking; `pollSocket()` does
the same for one server.

### Dedicated Component Log

Interface creates a dedicated log at `logs/interface.log`:

```cpp
iface.initInterfaceLog(logDir);
iface.configure(tun);  // Creates interface.log
```

---

## 6. API Reference

### 6.1 ApexInterfaceTunables

| Field                         | Type        | Default   | Purpose                       |
| ----------------------------- | ----------- | --------- | ----------------------------- |
| `host`                        | char[64]    | 127.0.0.1 | Bind address                  |
| `port`                        | uint16_t    | 9000      | TCP server port               |
| `framing`                     | FramingType | SLIP      | Framing protocol              |
| `crcEnabled`                  | uint8_t     | 0         | Enable CRC in APROTO packets  |
| `cmdQueueCapacity`            | uint16_t    | 32        | Per-component cmd queue size  |
| `tlmQueueCapacity`            | uint16_t    | 64        | Per-component tlm queue size  |
| `maxPayloadBytes`             | uint16_t    | 4096      | Max APROTO payload size       |
| `pollTimeoutMs`               | uint32_t    | 10        | Socket poll timeout           |
| `droppedFrameReportThreshold` | uint16_t    | 1         | NAK after N drops (0=disable) |

### 6.2 InterfaceBase

| Method                      | Purpose                             |
| --------------------------- | ----------------------------------- |
| `configureSockets(cfg)`     | Configure and start servers         |
| `shutdown()`                | Stop servers, clear queues          |
| `pollSockets(timeoutMs)`    | Advance all servers' event loops    |
| `pollSocket(id, timeoutMs)` | Advance one server's event loop     |
| `popRxMessage(id, msg)`     | Pop decoded RX message              |
| `enqueueTxMessage(id, msg)` | Enqueue TX message                  |
| `rxClientsRefused()`        | Senders closed for want of a stream |

### 6.3 ApexInterface

| Method                         | Purpose                       |
| ------------------------------ | ----------------------------- |
| `configure(tunables)`          | Configure with tunables       |
| `setRegistry(reg)`             | Connect registry for routing  |
| `allocateQueues(fullUid)`      | Allocate component queue pair |
| `getQueues(fullUid)`           | Get component queue pair      |
| `freezeQueues()`               | Disable further allocation    |
| `drainTelemetryOutboxes()`     | Transmit pending telemetry    |
| `drainCommandsToComponents(n)` | Dispatch pending commands     |

### 6.4 Status Codes

| Status                      | Meaning                         |
| --------------------------- | ------------------------------- |
| `SUCCESS`                   | Operation completed             |
| `ERROR_NOT_INITIALIZED`     | Requires configure() first      |
| `ERROR_ALREADY_INITIALIZED` | Call shutdown() before reconfig |
| `ERROR_CONFIG`              | Invalid configuration           |
| `ERROR_CREATE_SERVER`       | Socket server creation failed   |
| `ERROR_BIND_OR_LISTEN`      | Socket bind/listen failed       |
| `ERROR_QUEUE_FULL`          | Queue full, message dropped     |
| `ERROR_COMPONENT_NOT_FOUND` | Unknown component fullUid       |

---

## 7. Usage Examples

### 7.1 Basic Interface Setup

```cpp
ApexInterface iface;
iface.initInterfaceLog(logDir);

ApexInterfaceTunables tun{};
tun.port = 9000;
tun.framing = FramingType::SLIP;

iface.configure(tun);
iface.setRegistry(&registry);
```

### 7.2 Polling Loop

```cpp
// In scheduler task or main loop
while (running) {
  // Drain telemetry first (pre-tick)
  iface.drainTelemetryOutboxes();

  // Dispatch commands to components
  iface.drainCommandsToComponents(10);  // Max 10 per component

  // Poll for new I/O
  iface.pollSockets(10);
}
```

### 7.3 Component Queue Registration

```cpp
// During component registration (before freeze)
for (auto* model : models) {
  registry.registerComponent(model->fullUid(), model->componentName(), model);
  iface.allocateQueues(model->fullUid());
}

// Freeze both registry and queues
registry.freeze();
iface.freezeQueues();
```

---

## 8. Requirements

### Build Dependencies

- C++17 compiler (GCC 10+, Clang 12+)
- fmt library (formatting)
- POSIX sockets (sys/socket.h, netinet/in.h)

### Runtime

- Linux (epoll-based event loop)
- Network interface for TCP binding

---

## 9. Testing

| Directory    | Type                   | Tests | Runs with `make test` |
| ------------ | ---------------------- | ----- | --------------------- |
| `apex/utst/` | Unit tests             | 82    | Yes (one disabled)    |
| `apex/ptst/` | Performance benchmarks | 28    | No (manual)           |

### Test Organization

| Component           | Test File                       | Tests  |
| ------------------- | ------------------------------- | ------ |
| ApexInterface       | `ApexInterface_uTest.cpp`       | 11     |
| BufferPool          | `BufferPool_uTest.cpp`          | 20     |
| FileTransferHandler | `FileTransferHandler_uTest.cpp` | 33     |
| **Total**           |                                 | **64** |

---

## 10. See Also

- `src/system/core/components/registry/` - Component lookup for command routing
- `src/system/core/infrastructure/protocols/aproto/` - APROTO protocol codec
- `src/system/core/infrastructure/protocols/framing/slip/` - SLIP framing
- `src/system/core/infrastructure/protocols/framing/cobs/` - COBS framing
- `src/system/core/infrastructure/protocols/network/tcp/` - TCP socket server
- `src/system/core/infrastructure/protocols/network/udp/` - UDP socket server
- `src/system/core/executive/` - ApexExecutive integration
- `src/utilities/concurrency/` - SPSCQueue for RT-safe messaging
