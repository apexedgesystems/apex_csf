# Apex CSF

**Platform:** Linux (full), bare-metal MCU (embedded subset)
**C++ Standard:** C++23 (host), C++20 (bare-metal)
**License:** MIT

Apex CSF is a real-time control and simulation framework. You write
components -- models, drivers, support services -- and the framework handles
scheduling, lifecycle management, communication, logging, and deployment.
Built on modern C++ with first-class support for CUDA, Monte Carlo
simulation, and bare-metal microcontrollers.

Use it to build real-time control applications, hardware-in-the-loop test
rigs, edge compute pipelines, or any system where deterministic scheduling
matters.

---

## Table of Contents

1. [What You Build](#1-what-you-build)
2. [How It Works](#2-how-it-works)
3. [Quick Start](#3-quick-start)
4. [Where to Go Next](#4-where-to-go-next)
5. [What the Framework Provides](#5-what-the-framework-provides)
6. [Platform Support](#6-platform-support)
7. [Requirements](#7-requirements)
8. [Testing](#8-testing)
9. [Library Catalog](#9-library-catalog)
10. [Documentation](#10-documentation)
11. [License](#11-license)

---

## 1. What You Build

You write **components**. A component is a class that inherits from a
framework base, declares an identity, registers tasks, and implements those
tasks. The framework calls your tasks at the frequencies you configure.

Here is a minimal simulation model:

```cpp
#include "src/system/core/infrastructure/system_component/posix/inc/SwModelBase.hpp"

class ThermalModel final : public system_core::system_component::SwModelBase {
public:
  static constexpr std::uint16_t COMPONENT_ID   = 101;
  static constexpr const char*   COMPONENT_NAME = "ThermalModel";

  [[nodiscard]] std::uint16_t componentId()   const noexcept override { return COMPONENT_ID; }
  [[nodiscard]] const char*   componentName() const noexcept override { return COMPONENT_NAME; }
  [[nodiscard]] const char*   label()         const noexcept override { return "THERMAL"; }

protected:
  [[nodiscard]] std::uint8_t doInit() noexcept override {
    registerTask<ThermalModel, &ThermalModel::step>(1, this, "thermalStep");
    return 0;
  }

public:
  std::uint8_t step() noexcept {
    // Your RT-safe logic here. Called every frame by the scheduler.
    temperature_ += heatInput_ * dt_ - dissipation_ * (temperature_ - ambient_);
    return 0;
  }

private:
  double temperature_{293.15};
  double heatInput_{0.0};
  double dissipation_{0.01};
  double ambient_{293.15};
  double dt_{0.01};
};
```

You then wire components into an **executive** -- a subclass of
`ApexExecutive` that owns your components and registers them at startup:

```cpp
#include "src/system/core/executive/posix/inc/ApexExecutive.hpp"

class MyExecutive final : public executive::ApexExecutive {
public:
  using ApexExecutive::ApexExecutive;
  [[nodiscard]] const char* label() const noexcept override { return "MY_EXEC"; }

protected:
  [[nodiscard]] bool registerComponents() noexcept override {
    return registerComponent(&thermal_, fileSystem().logDir());
  }

private:
  ThermalModel thermal_;
};
```

And run it:

```cpp
int main(int argc, char* argv[]) {
  std::filesystem::path rootfs(".apex_fs");
  std::filesystem::create_directories(rootfs);

  MyExecutive exec(argv[0], {}, rootfs);
  if (exec.init() != 0) { return 1; }
  return exec.run() == executive::RunResult::SUCCESS ? 0 : 1;
}
```

That is the entire pattern. The executive initializes the scheduler, registry,
filesystem, and logging. Your component's `doInit()` registers tasks. The
scheduler calls those tasks at the configured frequency. Initialization and
registration allocate and are not RT-safe. What holds once execution starts
depends on the build, the scheduler model, the target and what your tasks
call: see [How It Works](#2-how-it-works).

For bare-metal targets, the same pattern applies with `McuExecutive`,
`McuComponentBase`, and `McuScheduler<N>` -- zero heap allocation.

---

## 2. How It Works

```
    +------------------------------------------------------+
    |                    ApexExecutive                      |
    +------------------------------------------------------+
    |                                                      |
    |   +-----------+   +----------+   +--------------+    |
    |   | Scheduler |   | Registry |   |  FileSystem  |    |
    |   +-----------+   +----------+   +--------------+    |
    |                                                      |
    +------------------------------------------------------+
           |                  |
           | schedules        | tracks identity, tasks, data
           v                  v
    +------------------------------------------------------+
    |              Your Components                         |
    |                                                      |
    |   ThermalModel    DriverModel    SensorModel   ...   |
    |     .step()         .read()        .sample()         |
    +------------------------------------------------------+
           |                                  |
           v                                  v
    +-----------------+              +-----------------+
    |    Protocols    |              |   Data / Logs   |
    |  (I/O to world) |              | (state capture) |
    +-----------------+              +-----------------+
```

**Lifecycle has three phases:**

1. **Registration** -- The executive assigns each component a unique ID,
   components register their tasks and data blocks with the scheduler and
   registry. Vectors grow. Not RT-safe.
2. **Freeze** -- The registry locks. All queries become RT-safe (fixed-size,
   no allocation). No further registration.
3. **Execution** -- The scheduler ticks at a fundamental frequency. Each task
   fires based on its N/D frequency ratio and phase offset.

What the execution phase guarantees depends on the build, the scheduler
model and your tasks:

- **The prepared path.** Task context storage is sized at initialization,
  and a release build disables its heap fallback. In a release build, a
  tick in which every task is dispatched and none has reported an error
  runs the scheduler's dispatch loop without a heap allocation or a mutex
  of the scheduler's own.
- **Off that path.** A debug build may allocate a task context when the
  preallocated storage runs out. When a task returns an error, overruns
  its period or cannot be dispatched, the dispatching thread formats a log
  message, and the multi-thread scheduler collects reported errors under a
  mutex.
- **The scheduler model.** Single-thread and MCU dispatch visit the tasks
  configured for the tick in order, so that traversal is bounded by the
  task set; the work is bounded only if each task's is. Multi-thread
  dispatch hands each task to a lock-free pool: the enqueue has no
  per-caller retry bound and may wake an idle worker, so it is
  RT-dependent.

A task is as RT-safe as the calls it makes, and none of this alone
qualifies a system deadline on a given host. Each library states its
contract per operation in an RT table: see the
[scheduler](src/system/core/components/scheduler/README.md#rt-safety-summary),
[executive](src/system/core/executive/README.md#rt-safety) and
[concurrency](src/utilities/concurrency/README.md#7-real-time-considerations)
READMEs.

The **scheduler** supports three execution models:

- `SchedulerMultiThread` -- parallel execution with a thread pool (Linux)
- `SchedulerSingleThread` -- deterministic sequential execution (Linux)
- `McuScheduler<N>` -- static task table, zero heap (bare-metal MCU)

Task frequency, priority, phase, and thread affinity are configured externally
via **TPRM** (tunable parameter) files -- not hard-coded. Change timing without
recompiling.

---

## 3. Quick Start

### Build and Test (Docker, recommended)

```bash
make compose-debug
make compose-testp
```

### Build Without Docker

The host needs what [Requirements](#7-requirements) lists, toolkeeper and
its CMake package among it, at the revision `toolkeeper.toml` pins:

```bash
rev=$(sed -n 's/^toolkeeper_rev *= *"\(.*\)"/\1/p' toolkeeper.toml)
cargo install --locked --root ~/.local \
  --git https://github.com/apexedgesystems/toolkeeper --rev "$rev" toolkeeper
# with ~/.local/bin on PATH
toolkeeper cmake --package ~/.local/lib/cmake/Toolkeeper

cmake --preset hosted-x86_64-debug -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build --preset hosted-x86_64-debug -j$(nproc)
ctest --test-dir build/hosted-x86_64-debug --output-on-failure
```

### Cross-Compile

```bash
make compose-jetson-release    # NVIDIA Jetson (aarch64)
make compose-rpi-release       # Raspberry Pi (aarch64)
make compose-riscv-release     # RISC-V 64
```

### Firmware

```bash
make compose-stm32                                            # Build
make compose-stm32-flash STM32_FIRMWARE=stm32_encryptor_demo  # Flash
```

Run `make help` for the full list of targets.

---

## 4. Where to Go Next

After building, start with one of these depending on your interest:

| If you want to...                       | Start here                                                                           |
| --------------------------------------- | ------------------------------------------------------------------------------------ |
| Connect Zenith and see live telemetry   | [apex_ops_demo](demos/apex_ops_demo/)                                                |
| Generate a component from a spec        | [apex_spec_demo](demos/apex_spec_demo/)                                              |
| Run a full executive with GPU models    | [apex_edge_demo](demos/apex_edge_demo/)                                              |
| See host + MCU hardware-in-the-loop     | [apex_hil_demo](demos/apex_hil_demo/)                                                |
| Run Monte Carlo sweeps across all cores | [apex_mc_demo](demos/apex_mc_demo/)                                                  |
| Deploy AES-256-GCM on a microcontroller | [stm32_encryptor_demo](demos/stm32_encryptor_demo/)                                  |
| Understand the component base classes   | [system_component README](src/system/core/infrastructure/system_component/README.md) |
| Understand task scheduling              | [scheduler README](src/system/core/components/scheduler/README.md)                   |
| Browse the full protocol stack          | [Protocols](#protocols) in the library catalog below                                 |

### Demo Applications

Stock examples live under [demos/](demos/); your production applications go
in [apps/](apps/), which the build discovers automatically and which starts
you off with a copyable [template_app](apps/template_app/).

| Application                                             | Description                                                         | Platforms                     |
| ------------------------------------------------------- | ------------------------------------------------------------------- | ----------------------------- |
| [apex_ops_demo](demos/apex_ops_demo/)                   | Waveform telemetry for Zenith operations interface testing          | x86_64, RPi                   |
| [apex_edge_demo](demos/apex_edge_demo/)                 | GPU workloads under ApexExecutive RT scheduling                     | x86_64 + CUDA                 |
| [apex_hil_demo](demos/apex_hil_demo/)                   | POSIX plant model + STM32 flight controller over UART/SLIP          | x86_64 + STM32                |
| [apex_mc_demo](demos/apex_mc_demo/)                     | Monte Carlo voltage regulator tolerance analysis                    | x86_64                        |
| [apex_action_demo](demos/apex_action_demo/)             | Action engine observe-and-react pipeline with runtime data mutation | x86_64                        |
| [apex_circuit_demo](demos/apex_circuit_demo/)           | Transistor-level CMOS gates and analog filters, selected at runtime | x86_64                        |
| [apex_cpu_sim_demo](demos/apex_cpu_sim_demo/)           | Intel 4004 CPU simulation at three device-physics fidelity levels   | x86_64                        |
| [apex_time_demo](demos/apex_time_demo/)                 | TimeServer end to end: PPS ingest, UTC correlation, timed triggers  | x86_64                        |
| [apex_horizon_demo](demos/apex_horizon_demo/)           | Lidar, rover and aircraft producers streamed to a 3D viewer         | x86_64, STM32                 |
| [apex_spec_demo](demos/apex_spec_demo/)                 | Spec-born components from TOML and protobuf specs alike             | x86_64                        |
| [stm32_encryptor_demo](demos/stm32_encryptor_demo/)     | AES-256-GCM encryption with data and command channels               | NUCLEO-L476RG, F767ZI, F446RE |
| [stm32_frames_selftest](demos/stm32_frames_selftest/)   | Frames library golden self-test run on the MCU                      | NUCLEO-L476RG                 |
| [arduino_encryptor_demo](demos/arduino_encryptor_demo/) | AES-256-GCM encryption on ATmega328P (32 KB flash, 2 KB SRAM)       | Arduino Uno R3                |
| [pico_encryptor_demo](demos/pico_encryptor_demo/)       | AES-256-GCM encryption with dual UART                               | Raspberry Pi Pico             |
| [esp32_encryptor_demo](demos/esp32_encryptor_demo/)     | AES-256-GCM encryption with UART + USB CDC                          | Arduino Nano ESP32            |
| [c2000_encryptor_demo](demos/c2000_encryptor_demo/)     | AES-256-GCM + CAN loopback                                          | LAUNCHXL-F280049C             |

---

## 5. What the Framework Provides

### Real-Time Executive

Deterministic scheduling with component lifecycle management, tunable
parameters (TPRM) with runtime reload, and a unified registry for identity,
tasks, and data. Runs on Linux (multi-thread or single-thread) and bare-metal
MCUs (static task table, zero heap).

### Communication Protocols

| Domain    | Protocols                                                  |
| --------- | ---------------------------------------------------------- |
| Aerospace | CCSDS Space Packet (SPP), CCSDS Encapsulation Packet (EPP) |
| Network   | TCP, UDP, Unix sockets (epoll-based)                       |
| Fieldbus  | CAN, LIN, Modbus                                           |
| Serial    | UART, SPI, I2C                                             |
| Wireless  | Bluetooth                                                  |
| Framing   | COBS, SLIP (zero-allocation)                               |
| Custom    | APROTO (command/telemetry with optional AEAD encryption)   |

### Cryptography

AES-128/256 (CBC, CTR, GCM, CCM), ChaCha20-Poly1305, SHA-256/512, BLAKE2s,
SHA3-256, HMAC, CMAC, Poly1305, HKDF. All APIs have zero-allocation variants
for RT-safe use. Bare-metal subset: AES-256-GCM.

### Simulation

Flight dynamics for atmospheric vehicles -- aerodynamics, propulsion,
rigid-body dynamics, GNC by vehicle class, and sensor measurement models --
over environment models for gravity (EGM2008 degree 2190, GRGM1200A degree
1200), atmosphere, terrain, and celestial bodies. Plus multi-fidelity
circuit simulation (MNA, transient, device physics) and Monte Carlo batch
execution across a thread pool.

### GPU Compute (CUDA)

Batched FFT, parallel statistics/reduction, 2D convolution, stream compaction,
and NVML telemetry. Integrated into the executive via async kick/poll tasks
for non-blocking GPU dispatch from the RT loop.

### Math

Linear algebra (non-owning views, optional BLAS/LAPACK/CUDA), ODE integrators
(explicit and implicit, CRTP zero-allocation), Legendre functions, and unit
quaternions with optional GPU batch acceleration.

### Build and Tooling

Docker images for 13 platforms with pre-configured toolchains. Unified Make
interface. CMake infrastructure for libraries, tests, coverage, firmware, and
packaging. Rust CLI tools for TPRM management, data generation, and hardware
testing; Python CLI tools for operations decks and Monte Carlo plotting.

---

## 6. Platform Support

### Host Targets

| Platform               | Build  | Test | CUDA | Pre-built Artifact |
| ---------------------- | ------ | ---- | ---- | ------------------ |
| x86_64 Linux           | Native | Yes  | Yes  | cpu, cuda          |
| Jetson (aarch64)       | Cross  | No   | Yes  | jetson             |
| Raspberry Pi (aarch64) | Cross  | No   | No   | rpi                |
| RISC-V 64              | Cross  | No   | No   | riscv64            |

### Bare-Metal Targets

| Platform    | MCU/Arch          | Compiler              | Flash Tool |
| ----------- | ----------------- | --------------------- | ---------- |
| STM32       | ARM Cortex-M4, M7 | arm-none-eabi-gcc     | st-flash   |
| Arduino     | AVR ATmega328P    | avr-gcc (Arduino CLI) | avrdude    |
| Pico        | ARM Cortex-M0+    | arm-none-eabi-gcc     | picotool   |
| ESP32       | Xtensa LX7        | xtensa-esp32s3-elf    | esptool    |
| ATmega328PB | AVR               | avr-gcc               | avrdude    |
| C2000       | TI C28x DSP       | cl2000                | UniFlash   |
| Zephyr      | ARM Cortex-M      | Zephyr SDK (GCC)      | west       |
| PIC32       | MIPS32            | xc32-gcc              | pic32prog  |

Zephyr, ATmega328PB, and PIC32 ship toolchain images without in-tree demo
firmware yet.

All toolchains are pre-configured in Docker images. See
[docker/README.md](docker/README.md) for the image hierarchy.

---

## 7. Requirements

**Required:**

- C++23 compiler (Clang 21 recommended)
- CMake 3.24+
- Ninja build system
- [toolkeeper](https://github.com/apexedgesystems/toolkeeper#install) with
  its CMake package: the build calls its tools (compiler cache, UPX,
  sanitizers, coverage, Doxygen) through toolkeeper's functions

**Optional:**

- CUDA toolkit 13+ (GPU features)
- OpenSSL (encryption library)
- SuiteSparse (KLU sparse solver, circuit simulation)
- Rust toolchain (CLI tools)
- Python 3.11+ with uv (CLI tools)
- The tools `toolkeeper.toml` names (`toolkeeper doctor` lists what is
  missing; the dev image ships them all). A build goes without a build tool
  that is missing: no compiler cache, no packed copies, no docs target. The
  format targets need theirs; the commit hook can run them in the lint
  image, so commits on the host need docker alone.

All dependencies are available in the provided Docker images.

---

## 8. Testing

```bash
# Build and run all tests (Docker, recommended)
make compose-debug
make compose-testp

# CLI tool tests
make test-rust
make test-py
make test-sh

# Code coverage (report: build/hosted-x86_64-coverage/coverage/html/index.html)
make compose-coverage

# Sanitizers
make compose-asan     # Address sanitizer
make compose-tsan     # Thread sanitizer
make compose-ubsan    # Undefined behavior sanitizer
```

Performance benchmarking uses
[Vernier](https://github.com/apexedgesystems/vernier).

---

## 9. Library Catalog

### Utilities

| Library                                                | Namespace                 | Description                                                                |
| ------------------------------------------------------ | ------------------------- | -------------------------------------------------------------------------- |
| [build_info](src/utilities/build_info/README.md)       | `apex::build_info`        | Build identity strings generated at build time: revision, compiler, target |
| [checksums](src/utilities/checksums/crc/README.md)     | `apex::checksums`         | CRC algorithms with hardware acceleration (SSE4.2, ARM CRC32)              |
| [compatibility](src/utilities/compatibility/README.md) | `apex::compat`            | Header-only shims for C++ standards, OpenSSL, and GPU builds               |
| [concurrency](src/utilities/concurrency/README.md)     | `apex::concurrency`       | Lock-free primitives and synchronization for real-time systems             |
| [data_proxy](src/utilities/data_proxy/README.md)       | `system_core::data_proxy` | Composable byte-level transformation proxies for data pipelines            |
| [encryption](src/utilities/encryption/README.md)       | `apex::encryption`        | AES, ChaCha20-Poly1305, SHA-256/512, HMAC, HKDF with zero-allocation APIs  |
| [helpers](src/utilities/helpers/README.md)             | `apex::helpers`           | Bit manipulation, byte ordering, CPU primitives, socket utilities          |
| [time](src/utilities/time/README.md)                   | `apex::time`              | Time standards, clock providers, and conversion utilities                  |

### Math

| Library                                                 | Namespace                 | Description                                                                    |
| ------------------------------------------------------- | ------------------------- | ------------------------------------------------------------------------------ |
| [celestial](src/utilities/math/celestial/README.md)     | `apex::math::celestial`   | One set of body constants: Earth WGS-84 and lunar geometry and rotation        |
| [frames](src/utilities/math/frames/README.md)           | `apex::math::frames`      | Rigid transforms, a fixed-capacity frame graph, and the standard frame catalog |
| [integration](src/utilities/math/integration/README.md) | `apex::math::integration` | ODE integrators (explicit/implicit) with CRTP zero-allocation design           |
| [legendre](src/utilities/math/legendre/README.md)       | `apex::math::legendre`    | Fully normalized associated Legendre functions with optional GPU acceleration  |
| [linalg](src/utilities/math/linalg/README.md)           | `apex::math::linalg`      | Non-owning 2D array views with optional BLAS/LAPACK and CUDA batch processing  |
| [quaternion](src/utilities/math/quaternion/README.md)   | `apex::math::quaternion`  | Unit quaternion operations for 3D rotations with optional GPU acceleration     |
| [vecmat](src/utilities/math/vecmat/README.md)           | `apex::math::vecmat`      | Fixed-size vector and matrix functions over raw arrays, hosted and bare-metal  |

### System Core -- Components

| Library                                                         | Namespace                  | Description                                                               |
| --------------------------------------------------------------- | -------------------------- | ------------------------------------------------------------------------- |
| [executive](src/system/core/executive/README.md)                | `system_core`              | Central coordinator: owns scheduler, registry, filesystem                 |
| [scheduler](src/system/core/components/scheduler/README.md)     | `system_core::scheduler`   | RT task scheduling with N/D frequency decimation and phase sequencing     |
| [registry](src/system/core/components/registry/README.md)       | `system_core::registry`    | Centralized tracking of components, tasks, and data with RT-safe queries  |
| [filesystem](src/system/core/components/filesystem/README.md)   | `system_core::filesystem`  | Deterministic no-throw file management with atomic writes and archival    |
| [action](src/system/core/components/action/README.md)           | `system_core::action`      | Command sequencing engine for onboard execution (RTS/ATS)                 |
| [interface](src/system/core/components/interface/README.md)     | `system_core::interface`   | Command/telemetry interface over TCP with APROTO and configurable framing |
| [time_server](src/system/core/components/time_server/README.md) | `system_core::time_server` | Wall-clock authority: PPS ingest, UTC correlation, time broadcast         |

### System Core -- Infrastructure

| Library                                                                       | Namespace                       | Description                                                                              |
| ----------------------------------------------------------------------------- | ------------------------------- | ---------------------------------------------------------------------------------------- |
| [system_component](src/system/core/infrastructure/system_component/README.md) | `system_core::system_component` | Component base classes and lifecycle (IComponent, SystemComponentBase, McuComponentBase) |
| [schedulable](src/system/core/infrastructure/schedulable/README.md)           | `system_core::schedulable`      | Lightweight task abstractions (~24 bytes) with zero-cost delegates                       |
| [logs](src/system/core/infrastructure/logs/README.md)                         | `logs`                          | RT-safe asynchronous logging with file-backed persistence and rotation                   |

### System Core -- Support

| Library                                                              | Namespace              | Description                                                            |
| -------------------------------------------------------------------- | ---------------------- | ---------------------------------------------------------------------- |
| [data_transform](src/system/core/support/data_transform/README.md)   | `system_core::support` | Command-driven byte-level data mutation for fault injection and safing |
| [shm_ring_bridge](src/system/core/support/shm_ring_bridge/README.md) | `system_core::support` | Publishes registered data to a shared-memory ring for other processes  |
| [system_monitor](src/system/core/support/system_monitor/README.md)   | `system_core::support` | Runtime CPU, memory and GPU health monitoring with threshold alerts    |

### Protocols

| Library                                                                            | Namespace                                | Description                                                                      |
| ---------------------------------------------------------------------------------- | ---------------------------------------- | -------------------------------------------------------------------------------- |
| [aproto](src/system/core/infrastructure/protocols/aproto/README.md)                | `system_core::protocols::aproto`         | Binary command/telemetry protocol with optional CRC and AEAD encryption          |
| [ccsds_spp](src/system/core/infrastructure/protocols/ccsds/spp/README.md)          | `protocols::ccsds::spp`                  | CCSDS Space Packet Protocol (CCSDS 133.0-B-2)                                    |
| [ccsds_epp](src/system/core/infrastructure/protocols/ccsds/epp/README.md)          | `protocols::ccsds::epp`                  | CCSDS Encapsulation Packet Protocol (CCSDS 133.1-B-3)                            |
| [framing](src/system/core/infrastructure/protocols/framing/README.md)              | `apex::protocols::{slip,cobs}`           | Zero-allocation COBS and SLIP framing for byte streams                           |
| [fieldbus](src/system/core/infrastructure/protocols/fieldbus/README.md)            | `apex::protocols::fieldbus`              | CAN, LIN, and Modbus on caller-provided buffers; I/O contracts are per operation |
| [network](src/system/core/infrastructure/protocols/network/README.md)              | `apex::protocols::{tcp,udp,unix_socket}` | TCP, UDP, Unix sockets with epoll-based event loop                               |
| [uart](src/system/core/infrastructure/protocols/serial/uart/README.md)             | `apex::protocols::serial::uart`          | Linux serial ports: RS-232, RS-422, RS-485 and USB-serial adapters               |
| [spi](src/system/core/infrastructure/protocols/spi/README.md)                      | `apex::protocols::spi`                   | Linux SPI master over the spidev interface                                       |
| [i2c](src/system/core/infrastructure/protocols/i2c/README.md)                      | `apex::protocols::i2c`                   | Linux I2C master over the i2c-dev interface                                      |
| [bluetooth](src/system/core/infrastructure/protocols/wireless/bluetooth/README.md) | `apex::protocols::wireless::bluetooth`   | Bluetooth RFCOMM serial port emulation                                           |
| [common](src/system/core/infrastructure/protocols/common/README.md)                | `apex::protocols`                        | Byte-level I/O tracing and formatting mixins                                     |

### Hardware Abstraction

| Library                              | Namespace   | Description                                                                      |
| ------------------------------------ | ----------- | -------------------------------------------------------------------------------- |
| [hal](src/system/core/hal/README.md) | `apex::hal` | Platform-agnostic UART, CAN, SPI, I2C, Flash interfaces with zero-allocation I/O |

### Simulation

| Library                                                        | Namespace                          | Description                                                                        |
| -------------------------------------------------------------- | ---------------------------------- | ---------------------------------------------------------------------------------- |
| [monte_carlo](src/system/core/monte_carlo/README.md)           | `apex::monte_carlo`                | Header-only batch Monte Carlo execution across a thread pool                       |
| [aerodynamics](src/sim/aerodynamics/README.md)                 | `sim::aerodynamics`                | Body-frame aerodynamic force/moment models for atmospheric vehicles                |
| [dynamics](src/sim/dynamics/README.md)                         | `sim::dynamics`                    | Rigid-body equations of motion, ODE state integration, mass-property tracking      |
| [propulsion](src/sim/propulsion/README.md)                     | `sim::propulsion`                  | Engine thrust models from throttle command and ambient density                     |
| [gnc](src/sim/gnc/README.md)                                   | `sim::gnc`                         | Guidance, navigation, and control organized by vehicle class                       |
| [sensors](src/sim/sensors/README.md)                           | `sim::sensors`                     | Sensor measurement models with physical noise and bias                             |
| [electronics](src/sim/electronics/README.md)                   | `sim::electronics`                 | Multi-fidelity circuit simulation: MNA solvers, transient analysis, device physics |
| [gravity](src/sim/environment/gravity/README.md)               | `sim::environment::gravity`        | Spherical harmonic gravity (EGM2008 degree 2190, GRGM1200A degree 1200) with CUDA  |
| [atmosphere](src/sim/environment/atmosphere/README.md)         | `sim::environment::atmosphere`     | Local fluid-state queries: density, pressure, temperature, speed of sound          |
| [terrain](src/sim/environment/terrain/README.md)               | `sim::environment::terrain`        | Digital elevation queries over a fidelity ladder of models                         |
| [celestial_body](src/sim/environment/celestial_body/README.md) | `sim::environment::celestial_body` | Component representing one celestial body and its environment models               |
| [factory](src/sim/environment/factory/README.md)               | `sim::environment`                 | Builds gravity, terrain, and atmosphere models from a (Body, fidelity) pair        |
| [world](src/sim/environment/world/README.md)                   | `sim::environment`                 | World bundle container: one hash-identified binary of a world's content artifacts  |
| [regulator](src/sim/analog/regulator/README.md)                | `sim::analog`                      | LDO voltage regulator model for Monte Carlo tolerance analysis                     |

### GPU Compute (CUDA)

| Library                                                        | Namespace          | Description                                                              |
| -------------------------------------------------------------- | ------------------ | ------------------------------------------------------------------------ |
| [batch_stats](src/sim/gpu_compute/batch_stats/README.md)       | `sim::gpu_compute` | Parallel reduction: min/max/mean/variance and histogram via warp-shuffle |
| [conv_filter](src/sim/gpu_compute/conv_filter/README.md)       | `sim::gpu_compute` | 2D convolution with shared memory tiling and halo exchange               |
| [fft_analyzer](src/sim/gpu_compute/fft_analyzer/README.md)     | `sim::gpu_compute` | Batched R2C FFT with spectral analysis via cuFFT                         |
| [stream_compact](src/sim/gpu_compute/stream_compact/README.md) | `sim::gpu_compute` | Threshold detection and warp prefix-sum scatter                          |

### Tools

Tools are grouped by the role that uses them; [tools/README.md](tools/README.md)
describes the layout and how to add one.

| Tool                 | Role     | Purpose                                              |
| -------------------- | -------- | ---------------------------------------------------- |
| `cfg2bin`            | build    | Convert configuration files to binary                |
| `tprm_pack`          | build    | Pack/unpack TPRM archives                            |
| `cdef_gen`           | build    | Generate a component's `.auto` headers from its spec |
| `apex_data_gen`      | build    | Generate struct dictionaries from JSON manifests     |
| `tprm_template`      | ops      | Generate TOML templates for tunable parameters       |
| `serial_dev_checker` | ops      | Scan serial device status                            |
| `serial_dev_tester`  | ops      | Serial loopback verification                         |
| `ops-deck`           | ops      | Generate operations display decks (Python)           |
| `zenith-target`      | ops      | Generate Zenith target configuration (Python)        |
| `rdat_tool`          | analysis | Analyze registry RDAT files                          |
| `sdat_tool`          | analysis | Analyze scheduler SDAT files                         |
| `registry-info`      | analysis | Print registry RDAT contents as text or JSON         |
| `mc-plot`            | analysis | Plot Monte Carlo run results (Python)                |

See [tools/docs/rust_tools.md](tools/docs/rust_tools.md),
[tools/docs/python_tools.md](tools/docs/python_tools.md),
[registry-info](tools/analysis/cpp/registry_info/docs/registry_info.md), and
[tools/ops/sh/README.md](tools/ops/sh/README.md) for full documentation.

---

## 10. Documentation

### Project

| Document                                 | Purpose                                               |
| ---------------------------------------- | ----------------------------------------------------- |
| [CHANGELOG.md](CHANGELOG.md)             | Release history and unreleased changes                |
| [CONTRIBUTING.md](CONTRIBUTING.md)       | Development setup, quality gates, project conventions |
| [SUPPORT.md](SUPPORT.md)                 | Where to ask a question or report a problem           |
| [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) | Expected conduct and how to report a concern          |
| [SECURITY.md](SECURITY.md)               | Vulnerability reporting and supported versions        |

### Release Assets

Alongside the per-platform and demo tarballs, every GitHub Release carries
its own provenance:

| Asset                          | Purpose                                                              |
| ------------------------------ | -------------------------------------------------------------------- |
| `SHA256SUMS`                   | Integrity -- verify downloads with `sha256sum -c SHA256SUMS`         |
| `apex-csf-<ver>-sbom.cdx.json` | CycloneDX software bill of materials for the release ref             |
| `THIRD_PARTY_NOTICES.md`       | Third-party components and licenses, derived from the SBOM           |
| `build-metadata.json`          | Source commit, workflow run, and the image digests behind each asset |

The release body is that version's CHANGELOG section.

### Build System

| Document                                     | Purpose                          |
| -------------------------------------------- | -------------------------------- |
| [cmake/apex/README.md](cmake/apex/README.md) | CMake module reference and API   |
| [mk/README.md](mk/README.md)                 | Make targets and configuration   |
| [tools/README.md](tools/README.md)           | Tool layout by role              |
| [docker/README.md](docker/README.md)         | Docker image hierarchy and usage |

### Related Projects

| Project                                               | Purpose                                 |
| ----------------------------------------------------- | --------------------------------------- |
| [Zenith](https://github.com/apexedgesystems/zenith)   | Real-time operations interface (web UI) |
| [Vernier](https://github.com/apexedgesystems/vernier) | Performance benchmarking                |
| [Seeker](https://github.com/apexedgesystems/seeker)   | System diagnostics                      |

---

## 11. License

MIT License. See [LICENSE](LICENSE) for details.
