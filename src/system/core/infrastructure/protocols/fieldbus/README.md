# Fieldbus Protocols

**Namespace:** `apex::protocols::fieldbus::*`
**Platform:** Linux
**C++ Standard:** C++17

Industrial fieldbus protocol implementations for real-time and embedded systems. Frame I/O works on caller-provided buffers; whether a call suits a real-time loop depends on the operation, the backend and the timeout passed (see [Design Principles](#3-design-principles)).

---

## Table of Contents

1. [Quick Reference](#1-quick-reference)
2. [Protocol Selection Guide](#2-protocol-selection-guide)
3. [Design Principles](#3-design-principles)
4. [Testing](#4-testing)
5. [See Also](#5-see-also)

---

## 1. Quick Reference

| Protocol                   | Namespace                           | Best For                                       |
| -------------------------- | ----------------------------------- | ---------------------------------------------- |
| [CAN Bus](can/README.md)   | `apex::protocols::fieldbus::can`    | Automotive, industrial control                 |
| [LIN](lin/README.md)       | `apex::protocols::fieldbus::lin`    | Automotive body electronics, low-speed sensors |
| [Modbus](modbus/README.md) | `apex::protocols::fieldbus::modbus` | Industrial automation over RTU or TCP          |

### Headers

```cpp
// CAN Bus
#include "src/system/core/infrastructure/protocols/fieldbus/can/inc/CanDevice.hpp"
#include "src/system/core/infrastructure/protocols/fieldbus/can/inc/CanBusAdapter.hpp"

// LIN
#include "src/system/core/infrastructure/protocols/fieldbus/lin/inc/LinController.hpp"

// Modbus
#include "src/system/core/infrastructure/protocols/fieldbus/modbus/inc/ModbusMaster.hpp"
#include "src/system/core/infrastructure/protocols/fieldbus/modbus/inc/ModbusRtuTransport.hpp"
#include "src/system/core/infrastructure/protocols/fieldbus/modbus/inc/ModbusTcpTransport.hpp"
```

---

## 2. Protocol Selection Guide

### When to Use Fieldbus Protocols

| Scenario                          | Recommended                 |
| --------------------------------- | --------------------------- |
| Vehicle ECU communication         | **CAN**                     |
| Industrial sensor networks        | **CAN**                     |
| Deterministic real-time messaging | **CAN**                     |
| Automotive body electronics       | **LIN**                     |
| PLCs, drives and industrial I/O   | **Modbus** (RTU or TCP)     |
| Remote network communication      | TCP/UDP (not fieldbus)      |
| Same-machine IPC                  | Unix sockets (not fieldbus) |

### Fieldbus vs Network Protocols

| Aspect             | Fieldbus (CAN)                    | Network (TCP/UDP)        |
| ------------------ | --------------------------------- | ------------------------ |
| **Physical layer** | Dedicated bus hardware            | Ethernet/IP              |
| **Frame size**     | Fixed small (8 bytes classic CAN) | Variable (up to MTU)     |
| **Latency**        | Deterministic, sub-ms             | Variable, us-ms          |
| **Topology**       | Broadcast bus                     | Point-to-point/multicast |
| **Use case**       | Embedded/automotive               | Internet/datacenter      |

### Decision Tree

```
Do you need industrial/automotive bus communication?
  |
  +-- YES --> Is it CAN bus (SocketCAN)?
  |             |
  |             +-- YES --> CAN Bus library
  |             |
  |             +-- NO --> Is it a LIN sub-bus over UART?
  |                          |
  |                          +-- YES --> LIN library
  |                          |
  |                          +-- NO --> Modbus RTU or TCP? --> Modbus library
  |
  +-- NO --> Need network communication?
              |
              +-- YES --> See Network Protocols (TCP/UDP/Unix)
```

---

## 3. Design Principles

### RT-Safety

No fieldbus call is RT-safe unconditionally. On the CAN and Modbus (TCP and
RTU) receive paths, what the call does depends on the timeout the caller
passes:

| Timeout passed | What the call does                                                                                                   |
| -------------- | -------------------------------------------------------------------------------------------------------------------- |
| Negative       | Waits in `poll` or `epoll_wait` until data arrives. A silent peer holds the caller indefinitely: not for an RT loop  |
| Positive       | Waits up to the timeout, best effort, in a blocking system call                                                      |
| Zero           | Returns at once, `WOULD_BLOCK` when nothing is ready. It still makes system calls, which alone qualifies no deadline |

LIN takes no per-call timeout: its transfers wait up to the configured
response timeout, as in the positive row.

The caller picks a timeout that fits its period, handles `WOULD_BLOCK`, and
opens, configures and connects before the loop starts. Each protocol's
README marks its operations one by one; read those marks with the
conditions above.

### Buffers

- Frame send and receive use caller-provided buffers.
- How long a receive takes is set by the timeout and the peer, not by the
  frame size alone.
- Error reporting is outside the buffer path: the Modbus TCP transport
  writes a message into a `std::string` when a read times out or fails.

### Consistent Timeout Semantics

All fieldbus protocols follow consistent timeout conventions:

| timeoutMs | Behavior                                   |
| --------- | ------------------------------------------ |
| `< 0`     | Block until I/O is ready                   |
| `== 0`    | Nonblocking poll (immediate return)        |
| `> 0`     | Bounded wait (best-effort up to timeoutMs) |

### Strongly-Typed Status Codes

Each protocol provides compact status enums with clear error categories:

- `SUCCESS` - Operation completed
- `WOULD_BLOCK` - Not ready (nonblocking mode)
- `ERROR_*` - Specific error conditions

---

## 4. Testing

Run all fieldbus tests:

```bash
# Build first
docker compose run --rm -T dev-cuda make debug

# Run all fieldbus tests
docker compose run --rm -T dev-cuda ctest --test-dir build/hosted-x86_64-debug -L fieldbus

# Run CAN-specific tests
docker compose run --rm -T dev-cuda ctest --test-dir build/hosted-x86_64-debug -R FieldbusCan
```

### Test Requirements

- Linux with appropriate kernel modules (e.g., `vcan` for CAN)
- NET_ADMIN privileges for virtual interface creation
- Docker environment provides required permissions

---

## 5. See Also

- **[CAN Bus Library](can/README.md)** - SocketCAN implementation
- **[LIN Library](lin/README.md)** - LIN master/slave controller over UART
- **[Modbus Library](modbus/README.md)** - Modbus RTU and TCP master
- **[Network Protocols](../network/README.md)** - TCP/UDP/Unix sockets
- **[Framing Protocols](../framing/README.md)** - SLIP/COBS for message boundaries
