# Changelog

All notable changes to Apex CSF are documented in this file. The format
follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) with the
project's own entry form, stated in
[CONTRIBUTING.md](CONTRIBUTING.md#changelog-entries), and the project adheres
to [Semantic Versioning](https://semver.org/spec/v2.0.0.html) for the public
API stated in [CONTRIBUTING.md](CONTRIBUTING.md#versioning). While the major
version is 0, minor releases may contain breaking changes; each one is an
entry that begins with **Breaking:**.

## [Unreleased]

### Added

- `TcpSocketServer::closeAllConnections()` closes every connected client,
  telling the closed callback once for each, and allocates no list of them.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `apex_add_gtest()` takes `TEST_SUFFIX`, which is appended to a target's test
  names so that one test source can be built into several targets, and
  `CXX_STANDARD`, the C++ dialect that target is compiled as.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `InterfaceBase::clientClosed()`, a hook told each TCP client whose connection
  has closed, and `rxClientsRefused()`.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `LockFreeQueue` can close its producers' side (`close()`, `closed()`), tell
  when every accepted element has been taken (`drained()`), pop for a single
  consumer (`tryPopSoleConsumer()`) and publish in sequentially consistent
  order (`tryPushOrdered()`).
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `COMPAT_ALWAYS_INLINE` (`compat_attributes.hpp`) builds a function into each
  of its callers with GCC and Clang; with another compiler it is `inline`, a
  request only. ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `apex::compat::atom::parkIfEq()` blocks while a 32-bit atomic holds an
  expected value, with `unparkOne()` and `unparkAll()` as its wakes. It can
  return early, and where there is no futex it is `waitEq()`.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `MnaSystemSparse` assembles through declared matrix entries and from held
  stamps and can leave the pivot-growth measurement to the solution that is
  relied on, and `CompanionSet` stamps through declared entries.
  ([#222](https://github.com/apexedgesystems/apex_csf/pull/222))
- Project documents: this changelog, `SECURITY.md` with private vulnerability
  reporting, `CONTRIBUTING.md` with the project's conventions and the standards
  they follow, `SUPPORT.md`, `CODE_OF_CONDUCT.md` (Contributor Covenant 2.1),
  issue forms and a pull request template.
  ([#86](https://github.com/apexedgesystems/apex_csf/pull/86),
  [#217](https://github.com/apexedgesystems/apex_csf/pull/217))
- Multi-fidelity circuit simulation: MNA solvers (sparse, dense, batched CUDA),
  transient and AC analysis, device models from R, L and C through MOSFET and
  BJT, a `Circuit` builder API, an ngspice reference wrapper (`NgspiceWrapper`)
  and an Intel 4004 model.
  ([#7](https://github.com/apexedgesystems/apex_csf/pull/7),
  [#195](https://github.com/apexedgesystems/apex_csf/pull/195),
  [#199](https://github.com/apexedgesystems/apex_csf/pull/199),
  [#200](https://github.com/apexedgesystems/apex_csf/pull/200),
  [#204](https://github.com/apexedgesystems/apex_csf/pull/204),
  [#216](https://github.com/apexedgesystems/apex_csf/pull/216),
  [#233](https://github.com/apexedgesystems/apex_csf/pull/233))
- `SwitchNetwork` (`sim::electronics::algorithms::switchlevel`) evaluates a
  network of on/off transistors by events, with no matrix and no time step.
  ([#211](https://github.com/apexedgesystems/apex_csf/pull/211))
- A bundle's `TOOLS` accepts Rust, shell and Python tools as well as C++
  targets, staged to run from wherever the package is copied; a tool that
  cannot run on the target fails the build.
  ([#192](https://github.com/apexedgesystems/apex_csf/pull/192),
  [#201](https://github.com/apexedgesystems/apex_csf/pull/201))
- Build identity (`git describe`, branch, tree state, build type, compiler,
  target): executives log it at boot and firmware images write
  `Build: <identity>` as their first UART line.
  ([#172](https://github.com/apexedgesystems/apex_csf/pull/172),
  [#181](https://github.com/apexedgesystems/apex_csf/pull/181))
- Cached scalar Legendre evaluation from precomputed tables (`ScalarTables`)
  for repeated calls up to a fixed degree.
  ([#167](https://github.com/apexedgesystems/apex_csf/pull/167))
- `make check-data-db` verifies that every registered data manifest generates
  its dictionary; a `MANIFEST` path that does not exist fails configure.
  ([#166](https://github.com/apexedgesystems/apex_csf/pull/166))
- Executive clock wake-lateness summary (p50, p99, max) when the clock stops,
  and `--clock-hz` to override the fundamental frequency for a run.
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- TPRM layout hash: a CRC-32 over each field's name, type, size and offset,
  stamped in the payload prelude; a component that states its expected hash
  rejects another layout with `LAYOUT_MISMATCH`. If you copied the
  `compat/tprm/` vectors, refresh them and re-pin or regenerate the layout
  hashes of nested structs.
  ([#116](https://github.com/apexedgesystems/apex_csf/pull/116),
  [#139](https://github.com/apexedgesystems/apex_csf/pull/139),
  [#160](https://github.com/apexedgesystems/apex_csf/pull/160))
- rover_mcu demo: rover drive control on the host or a NUCLEO-F767ZI, with
  safety halts, mission upload and pushed telemetry.
  ([#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- Six demo applications: operations telemetry, action engine, circuit
  selection, CPU simulation at three fidelity levels, time server and a lidar
  visualization producer.
  ([#1](https://github.com/apexedgesystems/apex_csf/pull/1),
  [#2](https://github.com/apexedgesystems/apex_csf/pull/2),
  [#6](https://github.com/apexedgesystems/apex_csf/pull/6),
  [#7](https://github.com/apexedgesystems/apex_csf/pull/7),
  [#42](https://github.com/apexedgesystems/apex_csf/pull/42),
  [#77](https://github.com/apexedgesystems/apex_csf/pull/77),
  [#83](https://github.com/apexedgesystems/apex_csf/pull/83),
  [#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- `DataTransform` support component: applies zero, high, flip or custom AND/XOR
  byte masks to registered data on command, for fault injection, operator
  overrides and safing.
  ([#2](https://github.com/apexedgesystems/apex_csf/pull/2),
  [#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- Action engine: computed watchpoint functions (`WatchFunction`: delta, rate,
  magnitude, mean, stale, custom) and a `SequenceCatalog` that starts sequences
  by ID with priorities, blocking, exclusion groups and abort events.
  ([#2](https://github.com/apexedgesystems/apex_csf/pull/2),
  [#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- The STM32 encryptor demo runs on the NUCLEO-F767ZI and NUCLEO-F446RE as well
  as the NUCLEO-L476RG, selected with `-DAPEX_STM32_BOARD=<board>`; the STM32
  HAL drivers support the F7 and F4 families.
  ([#149](https://github.com/apexedgesystems/apex_csf/pull/149),
  [#150](https://github.com/apexedgesystems/apex_csf/pull/150))
- World bundles: `world_pack` packs a body's gravity, terrain and atmosphere
  artifacts into one hash-identified file that rides the master TPRM, declared
  with `apex_add_bundle_tprms`; a consumer pins the hash, and `CelestialBody`
  rebinds to a new pin on `RELOAD_TPRM`.
  ([#145](https://github.com/apexedgesystems/apex_csf/pull/145),
  [#146](https://github.com/apexedgesystems/apex_csf/pull/146))
- Component specs: `[[fields.<Struct>]]`, `[[commands]]`, `[[telemetry]]` and
  `[[tasks]]` in `apex_data.toml` generate a component's structs, command
  dispatch and base class with `make cdef`; `make check-cdef` fails on a stale
  `.auto` file. ([#116](https://github.com/apexedgesystems/apex_csf/pull/116),
  [#119](https://github.com/apexedgesystems/apex_csf/pull/119),
  [#131](https://github.com/apexedgesystems/apex_csf/pull/131),
  [#139](https://github.com/apexedgesystems/apex_csf/pull/139))
- A component spec can be written as protobuf: `proto_spec` in `apex_data.toml`
  names a proto3 file, and every spec-defined component emits
  `.auto/<Component>.proto`.
  ([#123](https://github.com/apexedgesystems/apex_csf/pull/123),
  [#139](https://github.com/apexedgesystems/apex_csf/pull/139))
- `cfg2bin --pin-spec <apex_data.toml>:<Struct>` fails when a TOML's layout
  differs from the named spec struct; `apex_add_tprm` applies it to every RTS
  and ATS sequence source.
  ([#139](https://github.com/apexedgesystems/apex_csf/pull/139))
- Struct dictionaries from `apex_data_gen` carry a spec-defined struct's
  `layout_hash` and `canonical_spec` and the component's `commands`,
  `telemetry` and `capabilities`.
  ([#119](https://github.com/apexedgesystems/apex_csf/pull/119),
  [#125](https://github.com/apexedgesystems/apex_csf/pull/125),
  [#137](https://github.com/apexedgesystems/apex_csf/pull/137))
- Executive commands `READBACK_TPRM` and `VERIFY_TPRM` check staged parameters
  before `RELOAD_TPRM`, which refuses a payload that fails the same checks;
  `apex_ops` adds `readback_tprm()` and `verify_tprm()`.
  ([#137](https://github.com/apexedgesystems/apex_csf/pull/137))
- Vehicle demos for an external visualizer: a rover on tiled terrain and a
  transport aircraft in a standard atmosphere, with one-command dynamic-mode
  demonstrations and autopilot recovery.
  ([#107](https://github.com/apexedgesystems/apex_csf/pull/107),
  [#124](https://github.com/apexedgesystems/apex_csf/pull/124),
  [#134](https://github.com/apexedgesystems/apex_csf/pull/134))
- `compat/tprm/` holds reference TPRM payloads, a packed archive and their TOML
  sources; `make compat-tprm` checks the Rust tools and the C++ readers against
  them. ([#100](https://github.com/apexedgesystems/apex_csf/pull/100),
  [#133](https://github.com/apexedgesystems/apex_csf/pull/133))
- Scheduler preflight: PASS/WARN/FAIL checks of the task table at load,
  per-task runtime statistics (`GET_TASK_STATS`), host requirements
  (`GET_REQUIREMENTS`) and a task census before the clock starts
  (`--task-census`).
  ([#130](https://github.com/apexedgesystems/apex_csf/pull/130))
- apex_spec_demo: seven spec-defined components covering the model, driver and
  support tiers, TOML and protobuf specs, every field type and every constraint
  kind, with a checkout script.
  ([#119](https://github.com/apexedgesystems/apex_csf/pull/119),
  [#123](https://github.com/apexedgesystems/apex_csf/pull/123),
  [#125](https://github.com/apexedgesystems/apex_csf/pull/125))
- `ShmRingBridge` support component: publishes a registered data block to a
  shared-memory ring for out-of-process consumers and can dispatch commands
  read from a reverse ring.
  ([#75](https://github.com/apexedgesystems/apex_csf/pull/75),
  [#77](https://github.com/apexedgesystems/apex_csf/pull/77),
  [#124](https://github.com/apexedgesystems/apex_csf/pull/124))
- `cuda-rt` compose service: the CUDA build image with the `rtprio` limit
  raised, so an executive run as a non-root user gets its `SCHED_FIFO`
  priorities. ([#124](https://github.com/apexedgesystems/apex_csf/pull/124))
- `apex_add_tprm(NAME <App> MANIFEST <dir>/tprm.manifest)` builds an app's TPRM
  payloads, sequence files and master archives from TOML at build time; the
  demos' committed TPRM binaries are gone.
  ([#106](https://github.com/apexedgesystems/apex_csf/pull/106),
  [#114](https://github.com/apexedgesystems/apex_csf/pull/114))
- `[constraints.<Struct>]` in a component's `apex_data.toml` (`min`, `max`,
  `allowed`, `step`) is enforced by `cfg2bin`, carried in the struct
  dictionary, and checked on the target (`CONSTRAINT_VIOLATION`).
  ([#113](https://github.com/apexedgesystems/apex_csf/pull/113))
- Hermetic dependency resolution: the images bake the FetchContent sources
  (`APEX_DEPS_DIR`), Rust crates and Python wheels and resolve them offline. A
  changed `GIT_TAG` in `ExternalDependencies.cmake` takes effect once the image
  is rebuilt, or with `APEX_DEPS_DIR` unset.
  ([#73](https://github.com/apexedgesystems/apex_csf/pull/73),
  [#76](https://github.com/apexedgesystems/apex_csf/pull/76),
  [#84](https://github.com/apexedgesystems/apex_csf/pull/84),
  [#104](https://github.com/apexedgesystems/apex_csf/pull/104))
- `utilities_concurrency_mcu` (the `Delegate` types), `utilities_time_mcu` and
  `compat_math.hpp` build for MCU targets; the hosted include paths still work.
  ([#85](https://github.com/apexedgesystems/apex_csf/pull/85),
  [#94](https://github.com/apexedgesystems/apex_csf/pull/94))
- `lib.manifest` support contracts: a library declares the C++ dialects and MCU
  platforms it supports, every build compiles its probe on each one it claims,
  and `make lib-verify LIB=<target>` checks one library on demand.
  ([#94](https://github.com/apexedgesystems/apex_csf/pull/94))
- `make clippy` checks the Rust tools with warnings denied and `make test-sh`
  runs the shell tools' packaging smoke check; the pull request gate runs both
  when the tools change.
  ([#93](https://github.com/apexedgesystems/apex_csf/pull/93))
- stm32_frames_selftest demo: NUCLEO-L476RG firmware that runs the frames
  library's reference checks on the MCU and reports the verdict over UART and
  an LED. ([#89](https://github.com/apexedgesystems/apex_csf/pull/89),
  [#92](https://github.com/apexedgesystems/apex_csf/pull/92))
- `vecmat` (3-vector, 3x3 matrix and rotation-matrix functions on raw arrays)
  and `celestial` (Earth, Moon and time constants) math libraries, built for
  hosted and MCU targets.
  ([#85](https://github.com/apexedgesystems/apex_csf/pull/85),
  [#89](https://github.com/apexedgesystems/apex_csf/pull/89))
- Quaternion library: owned storage (`QuatData`), attitude integration
  (`QuaternionIntegrator`), 3-2-1 Euler conversions and
  `setFromRotationMatrix`; the library builds for MCU targets.
  ([#85](https://github.com/apexedgesystems/apex_csf/pull/85),
  [#89](https://github.com/apexedgesystems/apex_csf/pull/89))
- `frames` reference-frame library: rigid `Transform`, a fixed-capacity
  `FrameGraph` that resolves between connected frames, an Earth and Moon
  catalog (`buildCatalog`), geodetic conversions and sensor mounts.
  ([#89](https://github.com/apexedgesystems/apex_csf/pull/89))
- Release provenance: every GitHub Release attaches `SHA256SUMS`, a CycloneDX
  SBOM, `THIRD_PARTY_NOTICES.md` and build metadata; the release body is that
  version's section of this changelog.
  ([#87](https://github.com/apexedgesystems/apex_csf/pull/87))
- `make sbom` writes a CycloneDX SBOM and `make notices` derives
  `THIRD_PARTY_NOTICES.md` from it.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14),
  [#87](https://github.com/apexedgesystems/apex_csf/pull/87))
- Platform registry: `mk/platforms.mk` holds one row per target platform, and
  the build targets, compose services, CI matrices and image lists derive from
  it. After editing it run `make regen-platforms`; `make check-platforms` fails
  on drift. ([#47](https://github.com/apexedgesystems/apex_csf/pull/47),
  [#76](https://github.com/apexedgesystems/apex_csf/pull/76))
- `make coverage-py` and `make coverage-rust` measure line coverage of the
  Python and Rust tools and, with `SCAN_GATE=1`, fail below
  `COVERAGE_PY_MIN_LINE` or `COVERAGE_RUST_MIN_LINE`.
  ([#39](https://github.com/apexedgesystems/apex_csf/pull/39),
  [#76](https://github.com/apexedgesystems/apex_csf/pull/76))
- `make release APP=<name>` releases an `apex_add_bundle` bundle registered in
  a `release.mk` manifest the same way as an app.
  ([#76](https://github.com/apexedgesystems/apex_csf/pull/76))
- Flight-dynamics simulation domains: aerodynamics, rigid-body dynamics,
  propulsion, guidance, navigation and control by vehicle class, and sensor
  measurement models.
  ([#62](https://github.com/apexedgesystems/apex_csf/pull/62),
  [#72](https://github.com/apexedgesystems/apex_csf/pull/72),
  [#74](https://github.com/apexedgesystems/apex_csf/pull/74))
- `ApexFileSystem` locks its root: a second executive started on the same
  filesystem root is refused with `ERROR_FS_LOCKED`.
  ([#71](https://github.com/apexedgesystems/apex_csf/pull/71))
- `apex_add_firmware_with_<vendor>()` assembles a firmware target's vendor SDK
  from a short argument list, and `apex_add_test_subdirs()` with no arguments
  adds whichever of `utst`, `ptst` and `dtst` exist.
  ([#63](https://github.com/apexedgesystems/apex_csf/pull/63))
- Environment models: atmosphere, terrain elevation and celestial-body
  components beside spherical-harmonic gravity, behind a `(Body, fidelity)`
  factory. ([#59](https://github.com/apexedgesystems/apex_csf/pull/59))
- `make clean-<platform>` removes one cross-compile or firmware platform's
  build trees, and `make clean-cross` removes them all.
  ([#52](https://github.com/apexedgesystems/apex_csf/pull/52))
- Nightly assurance pipeline: firmware builds for every MCU target, sanitizer
  suites, cppcheck, dependency and container scans, coverage floors and CodeQL.
  The scan targets fail on findings only with `SCAN_GATE=1`.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14),
  [#43](https://github.com/apexedgesystems/apex_csf/pull/43))
- `make rtsan`, `make asan-ubsan` and `make hardened` build and test under
  RealtimeSanitizer, AddressSanitizer with UBSan, and a hardened release
  configuration. ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- `APEX_NONBLOCKING` and `APEX_NONALLOCATING` (`compat_rt_attrs.hpp`) mark
  functions that a RealtimeSanitizer build checks for blocking calls and
  allocation. ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- `make cppcheck`, `trivy`, `gitleaks`, `osv` and `semgrep` run each scanner
  locally; `make list-checks` lists every check, and `make checks-gate` and
  `checks-nightly` run a group.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- `make smoke` builds the debug tree and runs each demo's or app's
  `scripts/smoke.sh` against it; `APP=<name>` runs one.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- `make compose-bench BENCH_ARGS='...'` runs the Vernier `bench` CLI in the
  dev-cuda container, which carries its profiler backends; `.bench.yaml` holds
  the defaults. ([#11](https://github.com/apexedgesystems/apex_csf/pull/11))
- `make docs` builds the Doxygen documentation with a landing page that links
  every library's reference, and `make docs-check` fails on any warning.
  ([#4](https://github.com/apexedgesystems/apex_csf/pull/4),
  [#9](https://github.com/apexedgesystems/apex_csf/pull/9))
- Performance tests (`ptst/`) for the utilities, simulation and system core
  libraries, built to `bin/ptests/` and run by hand.
  ([#8](https://github.com/apexedgesystems/apex_csf/pull/8))
- `IPps` HAL interface for PPS edge capture, with Linux, STM32, Pico, ESP32,
  AVR and C2000 implementations and `MockPps` for tests.
  ([#6](https://github.com/apexedgesystems/apex_csf/pull/6))
- `TimeServer` core component: correlates the local clock to UTC from a PPS
  edge and a time reference, and supplies the UTC that ATS `AT_TIME` steps fire
  on. ([#6](https://github.com/apexedgesystems/apex_csf/pull/6))
- CMake presets for sanitizer, coverage and static-analysis builds
  (`hosted-x86_64-asan`, `-tsan`, `-ubsan`, `-coverage`, `-static`), and
  `make cuda-debug`, `cuda-release` and `<board>-debug` builds.
  ([#4](https://github.com/apexedgesystems/apex_csf/pull/4))
- `make size`, `size-<platform>`, `size-app` and `size-diff` report binary size
  by compile unit and symbol; `make profile-configure` and `profile-build`
  write configure and build time traces.
  ([#4](https://github.com/apexedgesystems/apex_csf/pull/4))
- `SystemComponentBase::onBusReady()` hook, called once after every component
  is registered and the internal bus is wired.
  ([#2](https://github.com/apexedgesystems/apex_csf/pull/2))
- File download over APROTO: `FILE_GET` and `FILE_READ_CHUNK` read a file from
  the target in chunks with a CRC-32 over the whole file; `apex_ops` adds
  `recv_file()`. ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))
- Executive commands `GET_REGISTRY` and `GET_DATA_CATALOG` list a running
  target's components and registered data blocks.
  ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))
- `TelemetryManager` support component: pushes registered data blocks to the
  operations link at configured rates, from a TPRM subscription table or by
  command. ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))
- The scheduler, interface and action components answer a health query and
  register the result as `OUTPUT` data that `INSPECT` reads.
  ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))
- `make zenith-target APP=<name>` generates an operations target directory
  (command table, telemetry layouts, struct dictionaries) from the app's
  `app_data.toml`; `make zenith-validate` compares it with a live target.
  ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))
- `MonteCarloDriver` reports progress through `DriverConfig::progressInterval`
  and `onProgress`. ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))

### Changed

- **Breaking:** `TcpSocketServer::writeAll()` returns `std::size_t`, the number
  of clients that did not take the whole buffer, where it returned nothing, and
  takes an optional callback that is told each of them. Code that names the
  function's type, such as a `void (TcpSocketServer::*)(bytes_span)` member
  pointer, takes the new type or deduces it; rebuild dependents.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `InterfaceBase::processBytesRx()` is told which client its
  bytes came from and returns `bool`, where false closes that client. An
  override becomes `bool processBytesRx(serverId, client, rxData)`.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `ApexInterface` permits at most eight TCP command senders
  (`RX_STREAMS_MAX`), each holding its receive stream until it disconnects; a
  ninth sender is closed and counted by `rxClientsRefused()`, and clients that
  only listen take none. Disconnect idle command clients, or keep at most eight
  senders connected.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `TcpSocketServer`, `TcpSocketClient`, `InterfaceBase` and
  `ApexInterface` changed layouts, and `InterfaceBase` gained a virtual.
  Rebuild native TCP callers and interface consumers.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `SystemMonitor` reads procfs, sysfs and NVML on a thread of
  its own, and `telemetry()` checks and posts the last finished reading with
  its age (`sampleValid()`, `sampleAgeMs()`, `lateCount()`); a parameter
  reload withdraws the values until the first reading under the new
  parameters. `SysMonHealthTlm` is 92 bytes where it was 88: `pad0` is
  `sampleValid` and `sampleAgeMs` is appended, and a core that was not read
  has load -1, as the first CPU reading's cores do. Update decoders of
  opcode `0x0100` and rebuild the monitor's dependents.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** Each component queue that `ApexInterface::getQueues()` gives
  out has one consumer, the interface's own drain. Post through the pointer and
  read its state; do not pop from it.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `system_core::data::detail::extractDouble()`
  (`DataWatchpoint.hpp`) takes the number of bytes readable at `data` as its
  second argument and gives 0.0 for a datum shorter than the type. Change
  `extractDouble(data, type)` to `extractDouble(data, dataLen, type)`.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** The constructors of `LockFreeQueue`, `SPSCQueue` and
  `RingBuffer` throw for a capacity whose ring cannot be built
  (`std::bad_array_new_length`, `std::bad_alloc` or the element's own
  exception). Handle the exception where a capacity is not a constant.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** A sparse Newton step of `TransientSolver` stamps the reactive
  elements once, so what a stamp callback changes in one during a step takes
  effect from the next step, and the layout and exported symbols of
  `MnaSystemSparse` changed. Make a change the step must see in the callback
  of `setNrPreBatchCallback`, and rebuild everything that links the sparse
  solver. ([#222](https://github.com/apexedgesystems/apex_csf/pull/222))
- **Breaking:** Tools are organized by role (build, ops, analysis) and install
  to `bin/tools/<role>/`; the Python package `apex_tools` is the `apex_ops` and
  `apex_analysis` wheels, and `make tools-build`, `tools-ops` and
  `tools-analysis` replace `make tools-{rust,py,sh,cpp}`.
  ([#171](https://github.com/apexedgesystems/apex_csf/pull/171),
  [#178](https://github.com/apexedgesystems/apex_csf/pull/178),
  [#203](https://github.com/apexedgesystems/apex_csf/pull/203))
- **Breaking:** TPRM ingest is strict by default: a rejected payload, or a
  missing one that a component does not declare optional, stops the boot.
  `loadTprm` overrides return `TprmIngest` in place of `bool`, executive
  warning codes shift by two, and `--ingest-policy lenient` accepts missing
  payloads. ([#136](https://github.com/apexedgesystems/apex_csf/pull/136),
  [#142](https://github.com/apexedgesystems/apex_csf/pull/142),
  [#192](https://github.com/apexedgesystems/apex_csf/pull/192))
- **Breaking:** Thread pool, ring-queue, `BufferPool` and `MessageBuffer`
  layouts and the pools' `threadsRunning()` symbol changed; `collectErrors()`
  returns `TaskErrors`, the first sixteen failures and a count of the rest;
  `BufferPool::release()` returns whether the reference was given up;
  `MessageBuffer::acquireTimestamp` and `decRef()` are gone; and a
  `ThreadPoolLockFree` must outlive every `tryEnqueue()` call. Read `errors`,
  `count` and `dropped` in place of the queue, release the reference in place of
  `decRef()`, remove uses of the timestamp, and rebuild everything that uses the
  concurrency and interface libraries.
  ([#191](https://github.com/apexedgesystems/apex_csf/pull/191),
  [#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `SystemLog::flush` takes a timeout, `flush(timeoutMs)`. Adapt
  typed callbacks and rebuild C++ consumers of the logs library.
  ([#188](https://github.com/apexedgesystems/apex_csf/pull/188))
- **Breaking:** Scheduler subclasses override `executeCycle(cycle)` in place of
  `executeTick(tick)`, and the multi-thread dispatch hook is
  `executeTasksOnCycleMulti(cycle)`. Migrate dependent schedulers and rebuild.
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- **Breaking:** TPRM component payloads carry a format A v4 prelude, and a
  component rejects a payload without a valid one. Regenerate payloads with
  `cfg2bin --fulluid <uid>` or `apex_add_tprm`; external encoders test against
  `compat/tprm/`.
  ([#111](https://github.com/apexedgesystems/apex_csf/pull/111),
  [#145](https://github.com/apexedgesystems/apex_csf/pull/145),
  [#160](https://github.com/apexedgesystems/apex_csf/pull/160))
- **Breaking:** SystemMonitor's parameters are spec-defined and its loader
  enforces the layout hash. In `system_monitor.toml`, write `monitoredCores`,
  `memPad` and `gpuPad2` as arrays in place of the numbered scalar fields.
  ([#139](https://github.com/apexedgesystems/apex_csf/pull/139))
- **Breaking:** The executive's default RT mode is `SOFT_SKIP_ON_BUSY` in place
  of a hard mode, and an out-of-range executive parameter refuses the boot. An
  application that relied on the hard default sets `rtMode` in its executive
  TPRM or passes `--rt-mode`.
  ([#138](https://github.com/apexedgesystems/apex_csf/pull/138))
- **Breaking:** `PluginLoader` refuses a plugin whose
  `apex_plugin_abi_version()` is missing or differs from
  `APEX_PLUGIN_ABI_VERSION`. Rebuild plugins against the current tree;
  `APEX_PLUGIN_FACTORY` exports the symbol.
  ([#138](https://github.com/apexedgesystems/apex_csf/pull/138))
- **Breaking:** `ParamBank<TParams>`, a member any component can own, replaces
  the `SystemComponent<TParams>` base class, and `SimModelBase` is removed.
  Hold a `ParamBank` and derive models from `SwModelBase` or `HwModelBase`.
  ([#105](https://github.com/apexedgesystems/apex_csf/pull/105),
  [#115](https://github.com/apexedgesystems/apex_csf/pull/115))
- **Breaking:** `cfg2bin --batch` names its outputs `.tprm` in place of `.bin`.
  Update anything that reads the `.bin` names.
  ([#111](https://github.com/apexedgesystems/apex_csf/pull/111))
- **Breaking:** `McuTaskEntry`, the renamed `LiteTaskEntry`, holds its callable
  as `task`, a `Delegate<void>`. Replace the `fn` and `context` members with
  `task.fn` and `task.ctx`.
  ([#3](https://github.com/apexedgesystems/apex_csf/pull/3),
  [#94](https://github.com/apexedgesystems/apex_csf/pull/94))
- **Breaking:** The stock demos live in `demos/`, and `apps/` is the user
  application space with `template_app` as a starting point. Change
  `apps/<demo>` to `demos/<demo>` in include paths, scripts and commands.
  ([#88](https://github.com/apexedgesystems/apex_csf/pull/88))
- **Breaking:** Packaging is declared in CMake: `apex_add_deployment` and
  `apex_add_bundle` replace `pkg_resolve.sh`, `apex_set_app_tprm` and the
  `package_<NAME>` target. Add an `apex_add_deployment` call for each
  application you package.
  ([#68](https://github.com/apexedgesystems/apex_csf/pull/68))
- **Breaking:** `APEX_HAL_PLATFORM` is declared by each firmware toolchain file
  in place of being inferred from the file's name. A toolchain file of your own
  sets it, or pass `-DAPEX_HAL_PLATFORM=<platform>`.
  ([#45](https://github.com/apexedgesystems/apex_csf/pull/45),
  [#46](https://github.com/apexedgesystems/apex_csf/pull/46))
- **Breaking:** Clang builds treat shadowed names, old-style casts, narrowing
  conversions, double promotion and unused variables as errors. Fix the
  reported sites in your own sources.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14),
  [#33](https://github.com/apexedgesystems/apex_csf/pull/33))
- **Breaking:** Unit-test executables build to `bin/utests/` in place of
  `bin/tests/`, and the general `tst` test directory is gone. Update paths that
  name a test binary and move a library's `tst/` tests to `utst/`, `ptst/` or
  `dtst/`. ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- **Breaking:** CMake presets are named `<tier>-<board>-<profile>`
  (`native-linux-debug` is `hosted-x86_64-debug`) and build in
  `build/<preset>`. Update scripts that name a preset or a build directory; the
  `make` targets keep their names.
  ([#4](https://github.com/apexedgesystems/apex_csf/pull/4))
- **Breaking:** The executive, system component, scheduler and filesystem
  libraries are tiered `base/`, `core/`, `posix/` and `mcu/`, and `Lite` names
  are `Mcu`. In include paths replace `apex/` with `posix/` and `lite/` with
  `mcu/`, and rename classes and link targets to match.
  ([#3](https://github.com/apexedgesystems/apex_csf/pull/3))
- **Breaking:** Action sequences have no `DATA_WRITE` step, and the step layout
  drops `andMask`, `xorMask` and `duration`. Rewrite sequence TOML files and
  mutate data with `DataTransform` commands.
  ([#2](https://github.com/apexedgesystems/apex_csf/pull/2))
- **Breaking:** The `system_core_data` library is gone: its data types are in
  `system_component`, its action headers in the action component, and its
  proxies in `utilities_data_proxy`, where `FaultInjectionProxy` is
  `ByteMaskProxy`. Update includes and link targets.
  ([#2](https://github.com/apexedgesystems/apex_csf/pull/2))
- **Breaking:** The `c2` names are `ops`: `make c2-artifacts`, `c2-deck` and
  `c2-sdk` are `make ops-artifacts`, `ops-deck` and `ops-sdk`, and
  `c2_sdk_package.sh` is `ops_sdk_package.sh`. Update scripts that call the old
  names. ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))
- `Concurrency_PTEST` case names changed, so a `--gtest_filter` on an old one
  matches nothing. Use `Latch.Round` for `Latch.CountdownLatency`,
  `SpinLock.StdMutexReference` beside `Contended` for `SpinLock.VsMutex`, the
  two `SingleThreadThroughput` cases for `RingBuffer.VsSPSCQueue`, and
  `ThreadPoolLockFree.RefusedEnqueue`, which times a refused enqueue and
  reports no rejection rate, for `BoundedQueueRejection`; both
  `EnqueueToLiveWorkers` cases and `Barrier.GenerationQuery` are removed with
  no replacement.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- Real-time labels are corrected in headers and READMEs:
  `Semaphore::release()`, `SpinLock::lock()` and `tryLock()`, the interface's
  component-queue posts, its three drains, `popRxMessage()` and
  `TimeServer::tick()` are RT-DEPENDS, and `Latch::countDown()`,
  `Barrier::arriveAndDrop()`, `InterfaceBase::pollSockets()`,
  `SystemMonitor::telemetry()`, `LinuxPps::readCapture()` and
  `TcpSocketServer`'s `read()`, `write()` and `stop()` are NOT RT-safe.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- The performance sections of the concurrency, interface and action READMEs
  give figures for a Jetson AGX Thor and a Raspberry Pi 4.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- Performance tests allocate with the C library's allocator, as the shipped
  executables do; `-DAPEX_PTEST_TCMALLOC=ON` links gperftools' tcmalloc.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- At C++17, `apex::compat::atom::waitEq()` on an atomic narrower than 32 bits
  spins instead of sleeping.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- CI scopes a tools change to its own role and rebuilds an image only for what
  the change bakes into it; lint runs in its own image, `apex.lint`;
  `make test-rust` and `make clippy` take `ROLES=`.
  ([#198](https://github.com/apexedgesystems/apex_csf/pull/198))
- Concurrency library: the two thread pools share `PoolBase`, and queued-task
  dispatch, `BufferPool` acquire and release, and `LockFreeQueue` and
  `SPSCQueue` push and pop take less time.
  ([#191](https://github.com/apexedgesystems/apex_csf/pull/191))
- `LockFreeQueue` and `ThreadPoolLockFree` document that a push can be refused
  as full while a descheduled consumer still holds a cell; a caller that must
  not lose the element tries again.
  ([#191](https://github.com/apexedgesystems/apex_csf/pull/191))
- Scheduler task rates: any `freqN / freqD` up to the fundamental is admitted;
  a rate that does not land on whole ticks runs the exact count per `freqD`
  seconds, unevenly spaced by at most one tick.
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- The scheduler refuses a task with a zero rate field, a rate above the
  fundamental, or an offset at or beyond its first period.
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- A scheduler task added while the clock runs keeps the phase it would have had
  from the first tick.
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- Executive clock: tick deadlines come from the tick index on a nanosecond grid
  and the wait is an absolute-deadline sleep on the monotonic clock; the
  existing 1000 Hz ceiling on `clockFrequencyHz` is stated as policy.
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- Command acknowledgements carry a stage (`AckStage`): a queued command answers
  `QUEUED` when accepted and `COMPLETION` when it runs. A client takes the
  `COMPLETION` frame as a queued command's outcome.
  ([#137](https://github.com/apexedgesystems/apex_csf/pull/137))
- `SchedulerMultiThread` dispatches through `ThreadPoolLockFree` with a bounded
  queue per pool; a dispatch that cannot be queued is rolled back, counted
  (`totalDispatchDrops()`) and logged.
  ([#133](https://github.com/apexedgesystems/apex_csf/pull/133),
  [#135](https://github.com/apexedgesystems/apex_csf/pull/135))
- Build images pin the Rust toolchain (`RUST_VERSION`) in place of the current
  stable, so `make clippy` and `cargo fmt` results change only with a
  deliberate bump.
  ([#129](https://github.com/apexedgesystems/apex_csf/pull/129))
- Executive clock after a stall: missed cycles are run to catch up, and past
  one second of backlog the clock re-anchors and counts the dropped ticks
  (`resyncDroppedTicks`).
  ([#124](https://github.com/apexedgesystems/apex_csf/pull/124))
- A packaged application's `run.sh` passes `--skip-cleanup`, so a graceful
  shutdown leaves the deployment directory in place.
  ([#124](https://github.com/apexedgesystems/apex_csf/pull/124))
- ASYNC `SystemLog` instances share one drain thread per process; a failed
  write returns `ERROR_WRITE` and is counted (`writeErrorCount()`), and
  `setFatalFlush(true)` makes `fatal()` drain the queue before it returns.
  ([#112](https://github.com/apexedgesystems/apex_csf/pull/112))
- Python tooling manages dependencies with uv in place of poetry; building or
  testing the Python tools outside the images needs `uv` on PATH.
  ([#93](https://github.com/apexedgesystems/apex_csf/pull/93))
- A release tag fails before any build unless `CMakeLists.txt`,
  `tools/Cargo.toml` and every Python project carry the tag's version and
  `CHANGELOG.md` has that version's section.
  ([#87](https://github.com/apexedgesystems/apex_csf/pull/87),
  [#93](https://github.com/apexedgesystems/apex_csf/pull/93))
- `make static` runs clang-tidy over the first-party sources, CUDA translation
  units included, in place of scan-build, and fails on a finding in the gated
  check set. ([#14](https://github.com/apexedgesystems/apex_csf/pull/14),
  [#82](https://github.com/apexedgesystems/apex_csf/pull/82))
- GitHub Actions are pinned to commit SHAs, and a pre-commit hook rejects a
  `GIT_TAG` in `ExternalDependencies.cmake` that is neither a version tag nor a
  full commit SHA. ([#76](https://github.com/apexedgesystems/apex_csf/pull/76))
- Build images are tiered: `apex.build-base` holds the compile, link and test
  toolchain, `apex.cuda-build` and `apex.build.jetson` add CUDA and Jetson, and
  the `apex.dev.*` images add the analysis, profiling and documentation tools;
  containers run as a non-root user.
  ([#34](https://github.com/apexedgesystems/apex_csf/pull/34),
  [#53](https://github.com/apexedgesystems/apex_csf/pull/53),
  [#54](https://github.com/apexedgesystems/apex_csf/pull/54),
  [#60](https://github.com/apexedgesystems/apex_csf/pull/60))
- `make coverage` writes one report under
  `build/hosted-x86_64-coverage/coverage/`, with MC/DC beside line and branch
  coverage, in place of per-library reports; `make coverage-check` fails below
  `COVERAGE_MIN_REGION` or `COVERAGE_MIN_LINE`.
  ([#10](https://github.com/apexedgesystems/apex_csf/pull/10),
  [#14](https://github.com/apexedgesystems/apex_csf/pull/14),
  [#48](https://github.com/apexedgesystems/apex_csf/pull/48),
  [#51](https://github.com/apexedgesystems/apex_csf/pull/51))
- Release pipeline rebuilt on parallel per-target builder images:
  `make artifact-<target>` extracts one platform's tarball, and a dispatch
  rehearsal runs the same steps as a tag release. Run `make docker-builders`
  before `make docker-final` or `make artifacts`.
  ([#33](https://github.com/apexedgesystems/apex_csf/pull/33),
  [#40](https://github.com/apexedgesystems/apex_csf/pull/40))
- `make testp` leaves out the CUDA-labeled tests when no GPU is visible;
  `make testp-cpu` and `make testp-cuda` run either set on request.
  ([#26](https://github.com/apexedgesystems/apex_csf/pull/26))
- `make distclean` refuses to run while `build/` holds cross-compile or
  firmware trees; pass `SURE=1` to remove everything.
  ([#4](https://github.com/apexedgesystems/apex_csf/pull/4))
- Routine updates of GitHub Actions and of the Rust and Python tool
  dependencies. ([dependency
  updates](https://github.com/apexedgesystems/apex_csf/pulls?q=is%3Apr+is%3Amerged+author%3Aapp%2Fdependabot+merged%3A%3E2026-03-27))

### Removed

- **Breaking:** `InterfaceBase::TX_BURST_MAX`, with the send it bounded (see
  Fixed). Delete uses of the constant.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `PoolStatus::EXCEPTION_STD`, `EXCEPTION_UNKNOWN` and
  `TASK_FAILED`, `TaskError::status` and `applyPoolConfig()`; `PoolConfig` is an
  alias of `ThreadConfig`. Pool tasks are `noexcept` delegates that report
  failure through their return code: delete uses of the field and the statuses,
  and call `applyThreadConfig()`.
  ([#191](https://github.com/apexedgesystems/apex_csf/pull/191),
  [#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** `SystemLog::setNonBlocking`, which had no effect. Delete the
  call. ([#190](https://github.com/apexedgesystems/apex_csf/pull/190))
- **Breaking:** The public factorial helpers (`Factorials.hpp`:
  `precomputedFactorials`, `largeFactorial`). Replace direct uses before
  updating. ([#167](https://github.com/apexedgesystems/apex_csf/pull/167))
- **Breaking:** `cfg2bin --pattern`, which had no effect. Delete the option.
  ([#111](https://github.com/apexedgesystems/apex_csf/pull/111))
- **Breaking:** linalg `Rotations.hpp`. Use the raw-array functions in vecmat's
  `Rotations.hpp`. ([#94](https://github.com/apexedgesystems/apex_csf/pull/94))
- **Breaking:** Executive command `SET_CLOCK_FREQ` and
  `ApexExecutive::setClockFrequency`. Set `clockFrequencyHz` in the executive
  TPRM or pass `--clock-hz`.
  ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))

### Fixed

- **Breaking:** Concurrency primitives keep their contracts: pool start-up,
  shutdown and signal handling, `Barrier` and `Latch` semantics, timed waits
  given a timeout too long for the clock, `LockFreeQueue` cell alignment and
  `SpinLock::isLocked`. A pool no longer throws when a worker cannot start and
  refuses tasks when it has no workers, and a second `shutdown()` made during
  another returns without waiting for the workers: check `isValid()` after
  constructing one, do not use a second `shutdown()` as a completion barrier,
  and rebuild dependents.
  ([#182](https://github.com/apexedgesystems/apex_csf/pull/182),
  [#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- **Breaking:** The executive's action phase waits for the cycle's in-flight
  tasks, and one thread frames both pushed telemetry and command replies.
  `TaskEntry::isRunning` becomes an in-flight count, copies of
  `ApexInterface::stats()` use `statsSnapshot()`, and `getHealthPacket()`
  returns a value; rebuild dependent code.
  ([#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- `BufferPool::release()` refuses a pointer that is not one of its buffers in
  release builds as it does in debug builds.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `MonteCarloDriver::execute()` returns when its pool refuses a worker task,
  throws when the pool takes none, and lets an exception from the progress
  callback out only once the runs in progress have ended. Calls from several
  threads may overlap; the run function must not call `execute()` on its own
  driver.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- The log I/O threads start with the process signals blocked.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- More than one task can post telemetry for the same component at once.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `apex_add_gtest()` stops the configure when a `TIMING_TESTS` name is not a
  test of its target.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- Idle `ThreadPoolLockFree` workers and threads blocked in
  `Semaphore::acquire()` sleep without `sched_yield` calls.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `TcpSocketServer::writeAll()` allocates only above 64 clients.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- The interface closes a TCP client whose socket took part of a frame, where
  it wrote the next frame after the part and the client read the two as one;
  `InterfaceBase::txPartialFrameCloses()` counts them. Such a client sees its
  connection end and connects again.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- A frame waiting when one TCP client sends something goes to every client,
  where up to four went to that client alone, and `InterfaceBase::pollSocket()`
  sends what waits as `pollSockets()` does.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- A write that `TcpSocketServer`'s writable callback makes and the socket takes
  in part is answered with the next call of the callback; the request was
  dropped and the callback did not run again.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `TcpSocketServer` tells no client an event gathered for a client that was
  closed while a `processEvents()` call still held it and whose descriptor
  number the new client was accepted on; such an event could close the new
  client. `closeConnection()` does nothing for a number that is not a client,
  tells and closes a client once when its closed callback closes it again, and
  is called on the event-loop thread. ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `TcpSocketClient::write()` waits for room in a full socket; it waited for
  incoming data, and timed out unless some arrived.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- A CONNECTED `UdpSocketClient` no longer sets `SO_REUSEADDR`. Two such
  clients of one server could be given the same local port, and one of them
  then received no reply. ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `ApexInterface` keeps the unfinished frame of each TCP client apart. The part
  a client left when it disconnected, or when the interface shut down, was read
  into the next client's first frame, and the frames of two clients that sent
  at once were mixed.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `ApexInterface` answers a `PING` whose payload is over six bytes without
  copying between overlapping buffers.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- A frame that a TCP client's socket has no room for is counted in
  `InterfaceBase::txDropCount()` and in the interface's statistics summary; it
  was lost without a count.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- `InertiaTensor::solve()` returns NaN in every component for a tensor its
  inverse refuses as singular, where it returned uninitialized values.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- A typed comparison or a watch function on a watchpoint or step wait condition
  whose data type is wider than its target reads nothing past it and fires
  nothing. ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- A datum a watchpoint cannot read is no longer kept as the value its next
  `STALE` or `CHANGED` evaluation compares against, and a byte predicate or
  `STALE` on a target longer than its datum reads nothing and is false. On a
  whole-block target, a datum whose length, counted up to eight bytes, differs
  from the last one's is a change for both. Rebuild code that constructs a
  watchpoint. ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- The on-board parameter constraint check refuses a constraint entry whose size
  its kind cannot have, where it read or wrote past the field.
  ([#223](https://github.com/apexedgesystems/apex_csf/pull/223))
- The gitleaks binary in the lint and dev images is owned by root.
  ([#202](https://github.com/apexedgesystems/apex_csf/pull/202))
- Firmware releases fail when the build produces no firmware image.
  ([#192](https://github.com/apexedgesystems/apex_csf/pull/192))
- `BufferPool::release()` no longer loses a buffer when it meets a thread
  descheduled inside `acquire()`.
  ([#191](https://github.com/apexedgesystems/apex_csf/pull/191))
- `LockFreeQueue`: `sizeApprox()` never exceeds `capacity()` and stays correct
  when the indices wrap, and push and pop stay correct once the cursors pass
  2^63. ([#191](https://github.com/apexedgesystems/apex_csf/pull/191))
- `SPSCQueue` and `RingBuffer` store elements at `alignof(T)`, over-aligned
  types included, and `SPSCQueue::sizeApprox()` never exceeds `capacity()`.
  ([#189](https://github.com/apexedgesystems/apex_csf/pull/189))
- ASYNC logging: `flush()` waits for every accepted entry's write attempt, a
  cut line keeps its newline, and a failed rotation keeps the log descriptor.
  ([#188](https://github.com/apexedgesystems/apex_csf/pull/188))
- Log rotation keeps every backup: a rotation within the same second as an
  earlier one gets a numeric suffix.
  ([#187](https://github.com/apexedgesystems/apex_csf/pull/187))
- Build images ship ninja 1.13.1, which rebuilds an object whose header changed
  while its compile was running. An existing build tree keeps building and
  rebuilds once. ([#175](https://github.com/apexedgesystems/apex_csf/pull/175))
- The pre-commit node hooks run on a node baked into the dev image; hooks run
  outside the container need node and npm on PATH.
  ([#175](https://github.com/apexedgesystems/apex_csf/pull/175))
- The zephyr dev image builds on Ubuntu 24.04.
  ([#175](https://github.com/apexedgesystems/apex_csf/pull/175))
- Scalar Legendre accuracy and CPU and GPU triangle accuracy near the poles;
  the simple scalar API is allocation-free, and transformed inputs are clamped
  after transformation.
  ([#167](https://github.com/apexedgesystems/apex_csf/pull/167))
- Data manifests that named a header at the wrong path: SystemMonitor's
  dictionary generates again, `ComponentType` carries its values, and a missing
  declared header fails generation.
  ([#166](https://github.com/apexedgesystems/apex_csf/pull/166))
- Watchpoint and group debounce: one dispatch after `minFireCount` consecutive
  true evaluations, with group settings kept across activation.
  ([#162](https://github.com/apexedgesystems/apex_csf/pull/162))
- Scheduler task rates with a denominator above one run at the stated rate
  (`100/2` at 1000 Hz ran at 25 Hz), and a long-period task's first run comes
  at its offset. ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- A fundamental frequency that does not divide 1000 runs at the requested rate
  (600 Hz ticked at 1000 Hz while the boot log reported 600).
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- The interface sends every frame queued since its last poll in place of a
  fixed burst; the transmit pipe default is 256 messages
  (`pipeCapacityMessages`) and dropped frames are counted (`txDropCount()`).
  ([#144](https://github.com/apexedgesystems/apex_csf/pull/144))
- SLIP decoder: a lost `END` delimiter costs at most the two adjacent frames
  and the stream recovers at the next delimiter.
  ([#133](https://github.com/apexedgesystems/apex_csf/pull/133))
- `apex_data_gen` terminates on a struct whose member resolves back to itself,
  directly or through another struct.
  ([#133](https://github.com/apexedgesystems/apex_csf/pull/133))
- Scheduler shutdown releases workers waiting on a sequence-group phase, which
  could hang the exit; a hard real-time failure names the violating task, and a
  task row that names a pool that does not exist is reported at load.
  ([#120](https://github.com/apexedgesystems/apex_csf/pull/120))
- Gravity constants: Earth `egm2008::J2`, `J3` and `J4` are derived from the
  EGM2008 coefficients, and the lunar `grgm1200a` coefficients and
  `lunar::G_SURFACE` match GRGM1200A as distributed. Results computed from the
  old constants shift.
  ([#103](https://github.com/apexedgesystems/apex_csf/pull/103))
- `tprm_pack` refuses an archive of more than 256 entries, the limit the
  on-board reader enforces.
  ([#100](https://github.com/apexedgesystems/apex_csf/pull/100))
- Reconfiguring an existing pico build directory no longer fails the pico-sdk
  toolchain check. ([#94](https://github.com/apexedgesystems/apex_csf/pull/94))
- The multi-thread scheduler sizes its pools from the scheduler TPRM's
  `workersPerPool`, which was read but never applied.
  ([#75](https://github.com/apexedgesystems/apex_csf/pull/75))
- ESP32 firmware built in the esp32 dev image embeds the ESP-IDF version in
  place of a not-found placeholder.
  ([#41](https://github.com/apexedgesystems/apex_csf/pull/41))
- Executive `--shutdown-after`, `--shutdown-at` and `--shutdown-cycle` take
  effect without `--shutdown-mode`, and a numeric option above the 32-bit range
  is refused in place of truncated.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- `Semaphore::acquire()` cannot miss a concurrent `release()` and stay blocked
  while a permit is available.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- `RELOAD_EXECUTIVE` sends its acknowledgement before the executive restarts,
  in place of dropping the connection without a reply.
  ([#1](https://github.com/apexedgesystems/apex_csf/pull/1))

### Security

- `serde_json` 1.0.157 in the Rust tools lock, clearing three published
  advisories. ([#221](https://github.com/apexedgesystems/apex_csf/pull/221))
- `filelock` 4.3.2 in the Python tools lock, clearing 30 published advisories.
  ([#218](https://github.com/apexedgesystems/apex_csf/pull/218))
- `rustix` 1.1.6 in the Rust tools lock (RUSTSEC-2026-0486), and a seven-day
  dependency cooldown for relocks of the Python tools.
  ([#186](https://github.com/apexedgesystems/apex_csf/pull/186))
- Python tool dependencies re-locked under a 3.11 floor (pillow 13, filelock
  4.2, virtualenv 21.15), and block-buffer 0.12.1 in the Rust lock.
  ([#175](https://github.com/apexedgesystems/apex_csf/pull/175))
- Tool dependency locks moved past the advisories published against pillow,
  click, pygments, pytest, rand and virtualenv.
  ([#35](https://github.com/apexedgesystems/apex_csf/pull/35),
  [#91](https://github.com/apexedgesystems/apex_csf/pull/91),
  [#165](https://github.com/apexedgesystems/apex_csf/pull/165))

## [0.0.1] - 2026-03-27

Initial release: real-time executive (Linux and bare-metal MCU),
communication protocol stack, RT-safe cryptography, simulation (gravity,
analog, GPU compute), Monte Carlo execution, math utilities, and the
multi-platform Docker/CMake/Make build system.

[Unreleased]: https://github.com/apexedgesystems/apex_csf/compare/v0.0.1...HEAD
[0.0.1]: https://github.com/apexedgesystems/apex_csf/releases/tag/v0.0.1
