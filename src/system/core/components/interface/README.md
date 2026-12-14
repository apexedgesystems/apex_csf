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
| `ComponentQueues`       | Per-component lock-free queue pairs         | Yes     |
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

**Design intent:** External communication component for the executive. Single TCP socket with APROTO protocol, configurable framing (SLIP/COBS), lock-free queue routing to registered components. All runtime operations (poll, drain, route) are RT-safe.

---

## 3. Performance

Figures from the module's benchmark on a Jetson AGX Thor (14 aarch64 cores,
Linux 6.8, GCC 13 release build, glibc's allocator), pinned to six cores
with the clocks locked, measured 2026-12-13. Each is the median of six runs
of 15 repeats, with the lowest and the highest run beside it. They describe
that host and build. No figure here is a budget.

### Buffer Pool Operations

| Operation                                     | Time    | Lowest and highest run | Rate   |
| --------------------------------------------- | ------- | ---------------------- | ------ |
| Acquire and release                           | 20.9 ns | 19.7 to 22.5 ns        | 48M/s  |
| Acquire, copy 256 bytes, release              | 23.8 ns | 22.6 to 24.7 ns        | 42M/s  |
| Acquire all 32 buffers of a pool, release all | 641 ns  | 634 to 667 ns          | 1.6M/s |
| Acquire, share four ways, release four times  | 62.1 ns | 61.5 to 62.9 ns        | 16M/s  |
| Acquire and release, four threads on one pool | 328 ns  | 283 to 331 ns          | 3.0M/s |

The four-thread row is one thread's time for an acquire and a release
while the other three do the same on a pool of 128 buffers; the threads
are running before the measurement starts.

### Queue Operations

The queues carry `MessageBuffer` pointers.

| Operation                         | Time    | Lowest and highest run | Rate   |
| --------------------------------- | ------- | ---------------------- | ------ |
| `SPSCQueue` push and pop          | 34.7 ns | 33.4 to 44.4 ns        | 29M/s  |
| `LockFreeQueue` push and pop      | 48.2 ns | 48.0 to 48.5 ns        | 21M/s  |
| `QueueManager` lookup by full UID | 3.9 ns  | 3.8 to 4.0 ns          | 259M/s |

### Internal Bus

Each row is a post, the delivery and the buffer's release.

| Operation                                       | Time    | Lowest and highest run | Rate   |
| ----------------------------------------------- | ------- | ---------------------- | ------ |
| Command of 64 bytes to one component            | 57.3 ns | 56.7 to 59.6 ns        | 17M/s  |
| Telemetry of 128 bytes, encoded at the boundary | 75.2 ns | 75.0 to 76.4 ns        | 13M/s  |
| Command of 32 bytes shared by four recipients   | 169 ns  | 168 to 213 ns          | 5.9M/s |
| Command of 16 bytes broadcast to eight          | 342 ns  | 341 to 447 ns          | 2.9M/s |

The two shared rows have a second level on this host: the four-recipient
case read 168 to 170 ns in four runs and 199 and 213 ns in the other two,
and the broadcast read 341 to 343 ns in five and 447 ns in one. What sets
the level is not established.

### Protocol Codecs

| Operation                                 | Time    | Lowest and highest run | Rate   |
| ----------------------------------------- | ------- | ---------------------- | ------ |
| APROTO header encode                      | 5.0 ns  | 4.5 to 5.4 ns          | 199M/s |
| APROTO header decode                      | 22.2 ns | 21.4 to 22.9 ns        | 45M/s  |
| APROTO encode and decode, 64-byte payload | 47.6 ns | 46.8 to 48.9 ns        | 21M/s  |
| APROTO encode, 1 KiB payload              | 18.5 ns | 18.4 to 20.0 ns        | 54M/s  |
| SLIP encode of a 22-byte packet           | 28.3 ns | 28.2 to 28.7 ns        | 35M/s  |
| SLIP decode of that frame                 | 15.4 ns | 15.4 to 15.5 ns        | 65M/s  |

### Full Pipeline

| Operation                                              | Time    | Lowest and highest run | Rate   |
| ------------------------------------------------------ | ------- | ---------------------- | ------ |
| RX: SLIP decode, APROTO parse, buffer acquire and copy | 64.8 ns | 64.6 to 65.1 ns        | 15M/s  |
| TX: buffer read, APROTO encode, SLIP frame             | 137 ns  | 136 to 138 ns          | 7.3M/s |
| Internal bus round trip: post, queue, drain, dispatch  | 46.9 ns | 46.6 to 47.1 ns        | 21M/s  |

### TX Wire and Chain

The frame is a SLIP-framed telemetry packet of 128 bytes, sent over
loopback TCP to a thread that discards it.

| Operation                                    | Time    | Lowest and highest run | Frames/s |
| -------------------------------------------- | ------- | ---------------------- | -------- |
| Wire write, one frame a call                 | 3.51 us | 3.43 to 3.56 us        | 285K     |
| Wire write, 64 frames a call                 | 4.36 us | 4.15 to 4.57 us        | 15M      |
| Chain drain, 32 frames a tick                | 119 us  | 115 to 124 us          | 270K     |
| Burst, 8 ticks of 32 frames before one flush | 970 us  | 594 to 982 us          | n/a      |

The chain path (post, outbox drain, pipe, flush, SLIP, wire) is bound by
the system call: one `send()` per frame at 3.5 us is most of the chain's
3.7 us per frame, and 64 frames a call brings the write to 0.07 us per
frame, headroom held in reserve and not used. The burst row read 952 to
982 us in five runs and 594 us in one. The burst case asserts that no
frame is dropped.
Wire throughput scales as external-I/O poll cadence x TX pipe depth (1 ms
x 256 messages by default); frames dropped at the TX boundary are counted
per server and reported in the stats summary.

A live run recorded on 2026-09-11 (Raspberry Pi 4, aarch64, SCHED_FIFO)
sustained 32,000 telemetry frames/s at 0.999 delivery (32 channels x
1 kHz) with zero vehicle-side drops and zero steady-state RT overruns. It
has not been repeated on the current build.

### Where the Time Goes

Sampling profiles of two cases on the same host, recorded 2026-12-12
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
The case ran at 172 ns under the profiler, near the lower of its two
levels in the table above.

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

**Pointer-based queues**: queues of `MessageBuffer*` instead of copying large structs. A component's command inbox and telemetry outbox both take several producers: under the multi-thread scheduler more than one task can post for the same component.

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

| Operation                     | RT-Safe | Notes                               |
| ----------------------------- | ------- | ----------------------------------- |
| `configure()`                 | No      | Network setup, allocations          |
| `shutdown()`                  | No      | Tears down servers                  |
| `pollSockets()`               | Yes     | Bounded work per call               |
| `allocateQueues()`            | No      | Before freeze only                  |
| `getQueues()`                 | Yes     | O(1) lookup                         |
| `drainTelemetryOutboxes()`    | Yes     | Lock-free queue operations          |
| `drainCommandsToComponents()` | Yes     | Lock-free, calls component handlers |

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
