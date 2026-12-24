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

**Design intent:** External communication component for the executive. Single TCP socket with APROTO protocol, configurable framing (SLIP/COBS), lock-free queue routing to registered components. Runtime posts and drains take no lock and allocate no queue or buffer storage; how long they take depends on queue and pool contention, on the components' command handlers and, for the poll, on socket I/O. The RT-Safety Summary gives each operation's label.

---

## 3. Performance

Figures from the module's benchmark on two aarch64 hosts, measured
2026-12-19 with the GCC 13 release build and glibc's allocator. Each is
the median of the runs, with the lowest and the highest run beside it.
They describe those hosts and that build. No figure here is a budget.

- **Thor**: a Jetson AGX Thor, 14 cores, Linux 6.8, pinned to six cores
  with the clocks locked; six runs of 15 repeats.
- **Pi 4**: a Raspberry Pi 4, four Cortex-A72 cores, Linux 6.18, as it
  boots: the `ondemand` governor and nothing pinned; five runs of 15
  repeats.

### Buffer Pool Operations

| Operation                                     | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| --------------------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| Acquire and release                           | 20.7 ns | 19.6 to 37.0 ns              | 48M/s     | 53.0 ns | 51.9 to 55.7 ns              |
| Acquire, copy 256 bytes, release              | 24.7 ns | 22.8 to 24.8 ns              | 41M/s     | 81.8 ns | 81.8 to 85.7 ns              |
| Acquire all 32 buffers of a pool, release all | 642 ns  | 634 to 645 ns                | 1.6M/s    | 1.73 us | 1.70 to 1.83 us              |
| Acquire, share four ways, release four times  | 61.8 ns | 61.7 to 62.2 ns              | 16M/s     | 134 ns  | 134 to 147 ns                |
| Acquire and release, four threads on one pool | 325 ns  | 309 to 341 ns                | 3.1M/s    | 384 ns  | 367 to 389 ns                |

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
| `SPSCQueue` push and pop          | 35.9 ns | 33.5 to 51.2 ns              | 28M/s     | 99.8 ns | 97.0 to 103 ns               |
| `LockFreeQueue` push and pop      | 48.0 ns | 47.9 to 48.5 ns              | 21M/s     | 136 ns  | 136 to 137 ns                |
| `QueueManager` lookup by full UID | 3.9 ns  | 3.8 to 4.0 ns                | 255M/s    | 15.3 ns | 15.3 to 15.6 ns              |

### Internal Bus

Each row is a post, the delivery and the buffer's release.

| Operation                                       | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| ----------------------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| Command of 64 bytes to one component            | 57.9 ns | 56.8 to 63.4 ns              | 17M/s     | 208 ns  | 207 to 220 ns                |
| Telemetry of 128 bytes, encoded at the boundary | 75.3 ns | 74.8 to 76.7 ns              | 13M/s     | 260 ns  | 258 to 264 ns                |
| Command of 32 bytes shared by four recipients   | 169 ns  | 168 to 170 ns                | 5.9M/s    | 625 ns  | 616 to 648 ns                |
| Command of 16 bytes broadcast to eight          | 341 ns  | 341 to 342 ns                | 2.9M/s    | 1.27 us | 1.25 to 1.40 us              |

The two shared rows have been seen at a second level on the Thor: in six
runs taken six days earlier the four-recipient case read 199 and 213 ns in
two, and the broadcast 447 ns in one. What sets the level is not
established.

### Protocol Codecs

| Operation                                 | Thor    | Thor, lowest and highest run | Thor rate | Pi 4    | Pi 4, lowest and highest run |
| ----------------------------------------- | ------- | ---------------------------- | --------- | ------- | ---------------------------- |
| APROTO header encode                      | 5.4 ns  | 4.5 to 5.4 ns                | 185M/s    | 16.1 ns | 16.1 to 16.1 ns              |
| APROTO header decode                      | 22.7 ns | 21.4 to 22.9 ns              | 44M/s     | 44.3 ns | 40.7 to 45.1 ns              |
| APROTO encode and decode, 64-byte payload | 48.0 ns | 46.8 to 48.9 ns              | 21M/s     | 81.4 ns | 80.2 to 83.5 ns              |
| APROTO encode, 1 KiB payload              | 18.6 ns | 18.5 to 19.1 ns              | 54M/s     | 122 ns  | 122 to 137 ns                |
| SLIP encode of a 22-byte packet           | 28.4 ns | 28.2 to 28.7 ns              | 35M/s     | 101 ns  | 101 to 101 ns                |
| SLIP decode of that frame                 | 15.4 ns | 15.3 to 15.5 ns              | 65M/s     | 71.0 ns | 71.0 to 71.0 ns              |

### Full Pipeline

| Operation                                              | Thor    | Thor, lowest and highest run | Thor rate | Pi 4   | Pi 4, lowest and highest run |
| ------------------------------------------------------ | ------- | ---------------------------- | --------- | ------ | ---------------------------- |
| RX: SLIP decode, APROTO parse, buffer acquire and copy | 64.9 ns | 64.6 to 65.1 ns              | 15M/s     | 201 ns | 198 to 208 ns                |
| TX: buffer read, APROTO encode, SLIP frame             | 136 ns  | 135 to 137 ns                | 7.4M/s    | 538 ns | 533 to 538 ns                |
| Internal bus round trip: post, queue, drain, dispatch  | 46.8 ns | 46.6 to 47.1 ns              | 21M/s     | 146 ns | 143 to 149 ns                |

### TX Wire and Chain

The frame is a SLIP-framed telemetry packet of 128 bytes, sent over
loopback TCP to a thread that discards it.

| Operation                                    | Thor    | Thor, lowest and highest run | Thor frames/s | Pi 4    | Pi 4, lowest and highest run |
| -------------------------------------------- | ------- | ---------------------------- | ------------- | ------- | ---------------------------- |
| Wire write, one frame a call                 | 3.40 us | 2.24 to 3.62 us              | 294K          | 11.1 us | 11.1 to 11.3 us              |
| Wire write, 64 frames a call                 | 4.45 us | 4.37 to 4.50 us              | 14M           | 13.9 us | 13.7 to 14.0 us              |
| Chain drain, 32 frames a tick                | 122 us  | 77 to 124 us                 | 263K          | 467 us  | 451 to 470 us                |
| Burst, 8 ticks of 32 frames before one flush | 846 us  | 585 to 966 us                | n/a           | 3.69 ms | 3.61 to 3.70 ms              |

The chain path (post, outbox drain, pipe, flush, SLIP, wire) is bound by
the system call: one `send()` per frame, 3.4 us on the Thor and 11.1 us on
the Pi, is most of the chain's 3.8 us and 14.6 us per frame, and 64 frames
a call brings the write to 0.07 us and 0.22 us per frame, headroom held in
reserve and not used. On the Thor the chain and burst rows move from run
to run: the chain drain read 115 to 124 us in five runs and 77 us in one.
The burst case asserts that no frame is dropped.
Wire throughput scales as external-I/O poll cadence x TX pipe depth (1 ms
x 256 messages by default); frames dropped at the TX boundary are counted
per server and reported in the stats summary.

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

### System Opcodes (0x0000-0x00FF)

| Opcode | Name       | Description             |
| ------ | ---------- | ----------------------- |
| 0x0000 | NOOP       | No operation, ACK only  |
| 0x0001 | PING       | Echo payload back       |
| 0x0002 | GET_STATUS | Return interface status |
| 0x0003 | RESET      | Reset decoder state     |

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
timeout, then reads and writes without blocking.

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

| Method                      | Purpose                          |
| --------------------------- | -------------------------------- |
| `configureSockets(cfg)`     | Configure and start servers      |
| `shutdown()`                | Stop servers, clear queues       |
| `pollSockets(timeoutMs)`    | Advance all servers' event loops |
| `pollSocket(id, timeoutMs)` | Advance one server's event loop  |
| `popRxMessage(id, msg)`     | Pop decoded RX message           |
| `enqueueTxMessage(id, msg)` | Enqueue TX message               |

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
| `apex/utst/` | Unit tests             | 64    | Yes (one disabled)    |
| `apex/ptst/` | Performance benchmarks | 25    | No (manual)           |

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
