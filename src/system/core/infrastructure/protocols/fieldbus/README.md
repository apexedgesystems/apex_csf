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

No fieldbus call is RT-safe unconditionally, and a timeout is not a
deadline for the transfer: it limits one wait, and a receive may wait more
than once. What each receive path does, as its source has it:

| Receive path                          | Waits                                                                                                                                                                                                                                                                   | When nothing arrives                                                                                                                        |
| ------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------- |
| CAN `recv`                            | Reads first and waits in `poll` only when no frame is queued. A wait that is interrupted starts again with the full timeout, and a wait that reports ready goes back to the read                                                                                        | `WOULD_BLOCK`                                                                                                                               |
| CAN `recvBatch`                       | Applies the timeout to the first frame, then drains queued frames without waiting                                                                                                                                                                                       | Returns a count of zero, for an error as well                                                                                               |
| Modbus TCP `receiveResponse`          | Two reads, the header and then the body, each one `epoll_wait` with the full timeout                                                                                                                                                                                    | `ERROR_TIMEOUT`, with a zero timeout too, and when the peer has closed the connection. A header or body that arrives short is `ERROR_FRAME` |
| Modbus RTU `receiveResponse`          | Reads the frame in stages, and every partial read within a stage waits with the full timeout again                                                                                                                                                                      | `WOULD_BLOCK` when a wait expires or, with a zero timeout, nothing is ready; `ERROR_TIMEOUT` for an empty read                              |
| LIN `receiveResponse`, `requestFrame` | No timeout argument. The first byte waits up to the configured response timeout and each further chunk up to the inter-byte timeout. `requestFrame` first sends a header: a break through `tcsendbreak`, whose length is the driver's, then a timed write of the header | `ERROR_NO_RESPONSE`, for a response that stops part-way as well                                                                             |
| LIN `waitForHeader`                   | The sync byte waits up to the timeout passed, or the configured response timeout in the overload without one; the identifier byte then waits up to the inter-byte timeout                                                                                               | `ERROR_TIMEOUT`                                                                                                                             |

On the CAN and Modbus receive paths a negative timeout makes each wait
unlimited: the call returns when data arrives or the descriptor reports an
error, and a silent peer holds the caller indefinitely. That is not for an
RT loop. A zero timeout does not wait, but the call still makes system
calls, which alone qualifies no deadline.

A receive that fails part-way keeps nothing for a retry: the next call
starts a new frame. With collision detection on, a LIN write also waits up
to the response timeout for its own bytes to read back.

A caller with a deadline measures it itself, treats the statuses above as
"no frame this cycle" and does not assume that a retry continues the same
frame, and opens, configures and connects before the loop starts. Each
protocol's README marks its operations one by one; read those marks with
the conditions above.

### Buffers

- Frame send and receive use caller-provided buffers.
- How long a receive takes is set by its waits and the peer, not by the
  frame size alone.
- Error reporting is outside the buffer path: the Modbus TCP transport
  writes a message into a `std::string` when a read times out or fails.

### Timeout Argument

On the CAN and Modbus receive paths, which take a signed `timeoutMs`, its
sign sets how each wait the receive makes behaves:

| timeoutMs | Each wait               |
| --------- | ----------------------- |
| `< 0`     | Has no limit            |
| `== 0`    | Returns at once         |
| `> 0`     | Lasts up to `timeoutMs` |

How many waits a receive makes, when one is repeated and which status
reports an expired one differ by protocol and transport: see the table
under [RT-Safety](#rt-safety). CAN `recvBatch` applies the argument to its
first frame only.

LIN's `waitForHeader` takes an unsigned timeout. For it, the last two rows
describe only the sync-byte wait; the identifier byte uses the configured
inter-byte timeout whatever is passed.

Send paths are not covered by this table. The Modbus TCP send, for one,
keeps a single deadline across its retries and treats a negative timeout
as already expired.

### Strongly-Typed Status Codes

Each protocol provides compact status enums with clear error categories:

- `SUCCESS` - Operation completed
- `WOULD_BLOCK` - Not ready
- `ERROR_*` - Specific error conditions

The enums are per protocol, and so is the status an expired wait maps to.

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
