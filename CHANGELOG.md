# Changelog

All notable changes to Apex CSF are documented in this file. The format
follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) with the
project's own entry form, stated in
[CONTRIBUTING.md](CONTRIBUTING.md#changelog-entries), and the project adheres
to [Semantic Versioning](https://semver.org/spec/v2.0.0.html). While the major
version is 0, minor releases may contain breaking changes; each one is an
entry that begins with **Breaking:**.

## [Unreleased]

### Added

- `MnaSystem::addTransconductance` stamps a voltage-controlled current source.
  ([#195](https://github.com/apexedgesystems/apex_csf/pull/195))
- A bundle's `TOOLS` accepts Rust, shell and Python tools as well as C++
  targets, staged to run from wherever the package is copied; a tool that
  cannot run on the target fails the build.
  ([#192](https://github.com/apexedgesystems/apex_csf/pull/192))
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
- rover_mcu demo: rover drive control on the host or a NUCLEO-F767ZI, with
  safety halts, mission upload and pushed telemetry.
  ([#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- Vehicle demos for an external visualizer: a rover on tiled terrain and a
  transport aircraft in a standard atmosphere, with one-command dynamic-mode
  demonstrations (short period, Dutch roll, spiral, phugoid), a 20 Hz mode
  trace and an autopilot recovery when a demonstration leaves the flight
  envelope. ([#107](https://github.com/apexedgesystems/apex_csf/pull/107),
  [#124](https://github.com/apexedgesystems/apex_csf/pull/124),
  [#134](https://github.com/apexedgesystems/apex_csf/pull/134))
- Every tool family has an executed check: clippy with warnings denied gates
  the Rust tools, and a shell smoke exercises the ops SDK packager.
  ([#93](https://github.com/apexedgesystems/apex_csf/pull/93))
- Release provenance: every GitHub Release attaches `SHA256SUMS`, a CycloneDX
  SBOM, `THIRD_PARTY_NOTICES.md` and build metadata recording the image digests
  behind each artifact; the release body is that version's section of this
  changelog. ([#87](https://github.com/apexedgesystems/apex_csf/pull/87))
- Static analysis covers CUDA translation units.
  ([#82](https://github.com/apexedgesystems/apex_csf/pull/82))
- Six demo applications: operations telemetry, action engine, circuit
  selection, CPU simulation at three fidelity levels, time server and a lidar
  visualization producer.
  ([#1](https://github.com/apexedgesystems/apex_csf/pull/1),
  [#2](https://github.com/apexedgesystems/apex_csf/pull/2),
  [#6](https://github.com/apexedgesystems/apex_csf/pull/6),
  [#7](https://github.com/apexedgesystems/apex_csf/pull/7),
  [#77](https://github.com/apexedgesystems/apex_csf/pull/77))
- Hermetic dependency resolution: Rust crates and Python wheels are baked into
  the build images and resolved offline during builds.
  ([#73](https://github.com/apexedgesystems/apex_csf/pull/73),
  [#76](https://github.com/apexedgesystems/apex_csf/pull/76))
- Flight-dynamics simulation domains: aerodynamics, rigid-body dynamics,
  propulsion, guidance, navigation and control by vehicle class, and sensor
  measurement models.
  ([#62](https://github.com/apexedgesystems/apex_csf/pull/62),
  [#72](https://github.com/apexedgesystems/apex_csf/pull/72),
  [#74](https://github.com/apexedgesystems/apex_csf/pull/74))
- Environment models: atmosphere, terrain elevation and celestial-body
  components beside spherical-harmonic gravity, behind a `(Body, fidelity)`
  factory. ([#59](https://github.com/apexedgesystems/apex_csf/pull/59))
- Platform registry: compose services, CI matrices and image lists are
  generated from one table and checked for drift in CI.
  ([#47](https://github.com/apexedgesystems/apex_csf/pull/47))
- Nightly assurance pipeline: firmware builds for every MCU target, sanitizer
  suites, cppcheck, dependency and container scans and per-language coverage
  floors; CodeQL analysis on the default branch.
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- CycloneDX SBOM generation (`make sbom`).
  ([#14](https://github.com/apexedgesystems/apex_csf/pull/14))
- Multi-fidelity circuit simulation: MNA solvers (sparse, dense, batched CUDA),
  transient analysis with companion models, and device models from R, L and C
  through MOSFET and BJT.
  ([#7](https://github.com/apexedgesystems/apex_csf/pull/7))

### Changed

- **Breaking:** Thread pool, ring-queue and `BufferPool` layouts (`RingBuffer`
  is 48 bytes, 16-byte aligned) and the pools' `collectErrors()` and
  `threadsRunning()` symbols changed, and the debug-only
  `MessageBuffer::acquireTimestamp` is gone. Remove any use of it, and rebuild
  the concurrency and interface libraries and everything that uses them
  together, from matching headers and one build type.
  ([#191](https://github.com/apexedgesystems/apex_csf/pull/191))
- **Breaking:** `SystemLog::flush` takes a timeout, `flush(timeoutMs)`. Adapt
  typed callbacks and rebuild C++ consumers of the logs library.
  ([#188](https://github.com/apexedgesystems/apex_csf/pull/188))
- **Breaking:** Tools are organized by role (build, ops, analysis) and install
  to `bin/tools/<role>/`. The Rust tools are one Cargo workspace at `tools/`,
  the Python package `apex_tools` is now the `apex_ops` and `apex_analysis`
  wheels (scripts set `PYTHONPATH=tools/ops/py/apex_ops/src`), and
  `make tools-build`, `tools-ops` and `tools-analysis` replace
  `make tools-{rust,py,sh,cpp}`.
  ([#171](https://github.com/apexedgesystems/apex_csf/pull/171),
  [#178](https://github.com/apexedgesystems/apex_csf/pull/178))
- **Breaking:** Scheduler subclasses override `executeCycle(cycle)` in place of
  `executeTick(tick)`, and the multi-thread dispatch hook is
  `executeTasksOnCycleMulti(cycle)`; the tick-index names remain as non-virtual
  wrappers. Migrate dependent schedulers and rebuild.
  ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
- **Breaking:** TPRM payload prelude is format A v4; readers reject v3
  payloads. Copy the regenerated `compat/tprm/` set.
  ([#145](https://github.com/apexedgesystems/apex_csf/pull/145),
  [#160](https://github.com/apexedgesystems/apex_csf/pull/160))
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
  seconds with spacing uneven by at most one tick, and a warning in the
  scheduler log. ([#161](https://github.com/apexedgesystems/apex_csf/pull/161))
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
- TPRM layout hash: a nested struct contributes only its flattened leaves under
  either value-TOML spelling. File bodies are unchanged; `nested_enum`
  re-stamps as `c77da66d`, so re-pin or regenerate.
  ([#160](https://github.com/apexedgesystems/apex_csf/pull/160))
- Python tooling manages dependencies with uv in place of poetry; the published
  wheel's version matches the release and no longer lists pytest as a runtime
  dependency. ([#93](https://github.com/apexedgesystems/apex_csf/pull/93))
- GitHub Actions are pinned to commit SHAs, with an automated pin guard.
  ([#34](https://github.com/apexedgesystems/apex_csf/pull/34),
  [#76](https://github.com/apexedgesystems/apex_csf/pull/76))
- Build image hierarchy retiered (build-base, dev-base, dev-cuda,
  per-platform); containers run as a non-root user.
  ([#34](https://github.com/apexedgesystems/apex_csf/pull/34),
  [#53](https://github.com/apexedgesystems/apex_csf/pull/53),
  [#54](https://github.com/apexedgesystems/apex_csf/pull/54))
- Release pipeline rebuilt on parallel per-target builder images; a dispatch
  rehearsal runs the same steps as a tag release.
  ([#33](https://github.com/apexedgesystems/apex_csf/pull/33))

### Removed

- **Breaking:** `MnaSystemSparse::refactorize()` and `refactorizeInPlace()`.
  Call `factorize()`, which reuses what still applies.
  ([#199](https://github.com/apexedgesystems/apex_csf/pull/199))
- **Breaking:** `PoolStatus::EXCEPTION_STD` and
  `PoolStatus::EXCEPTION_UNKNOWN`. Pool tasks are `noexcept` delegates and
  report failure through their return code.
  ([#191](https://github.com/apexedgesystems/apex_csf/pull/191))
- **Breaking:** `SystemLog::setNonBlocking`, which had no effect. Delete the
  call. ([#190](https://github.com/apexedgesystems/apex_csf/pull/190))
- **Breaking:** The public factorial helpers (`Factorials.hpp`:
  `precomputedFactorials`, `largeFactorial`). Replace direct uses before
  updating. ([#167](https://github.com/apexedgesystems/apex_csf/pull/167))

### Fixed

- **Breaking:** Transient solver: `run()` counts its steps, dense steps take
  any number of voltage sources, Newton steps that do not converge are counted
  and can be refused, and the two-state factors follow each state's step
  length. Unread `TransientConfig` fields and two unused status values are
  removed, and `cuda::stepCuda` gains an integration-method parameter.
  ([#204](https://github.com/apexedgesystems/apex_csf/pull/204))
- **Breaking:** Companion models: TRAPEZOIDAL is second order, GEAR2's inductor
  uses Gear's coefficients, and a run starts from the operating point. `update`
  and `updateAll` take the integration method and the CUDA evaluators return a
  status; rebuild what uses the companions or the transient solver.
  ([#200](https://github.com/apexedgesystems/apex_csf/pull/200))
- **Breaking:** MNA solvers: the sparse solver reuses an analysis and factors
  only for their own matrix, the AC sweep and the dense solver's
  borrowed-storage modes handle their edge inputs, and the CUDA batch solver
  reports each system it did not solve and waits for its stream before it
  returns. `solveBatchCustom*` return false for such a batch and mark the
  system with not-a-number; rebuild what uses the sparse or batch solvers.
  ([#199](https://github.com/apexedgesystems/apex_csf/pull/199))
- **Breaking:** Nonlinear device stamps, junction currents and FET region
  transitions are corrected, and `BjtCommonEmitter::computeDC` reports failed
  solves. Device currents and Level 1 region codes change, and six model
  parameters are removed.
  ([#195](https://github.com/apexedgesystems/apex_csf/pull/195))
- **Breaking:** Concurrency primitives keep their contracts: pool start-up,
  shutdown and signal handling, `Barrier` and `Latch` semantics,
  `LockFreeQueue` cell alignment and `SpinLock::isLocked`. A pool no longer
  throws when a worker cannot start: check `isValid()` after constructing one,
  and rebuild dependent binaries with `utilities_concurrency`.
  ([#182](https://github.com/apexedgesystems/apex_csf/pull/182))
- **Breaking:** The executive's action phase waits for the cycle's in-flight
  tasks, and one thread frames both pushed telemetry and command replies.
  `TaskEntry::isRunning` becomes an in-flight count (`stillRunning()`,
  `inFlightCount()`, `markDispatched()`, `markCompleted()`,
  `unmarkDispatched()`), copies of `ApexInterface::stats()` use
  `statsSnapshot()`, and `getHealthPacket()` returns a value; rebuild dependent
  code. ([#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- The gitleaks binary in the lint and dev images is owned by root.
  ([#202](https://github.com/apexedgesystems/apex_csf/pull/202))
- `executive::toString` names `ERROR_TPRM_INGEST`.
  ([#192](https://github.com/apexedgesystems/apex_csf/pull/192))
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
- DataTransform holds an applied mask on each hold tick while its entry stays
  armed, so an injected fault stays visible to watchpoints; the action
  component answers a GET_RUNNING query with its count of running sequences.
  ([#151](https://github.com/apexedgesystems/apex_csf/pull/151))
- The action demo's fault campaign chains to its cleanup sequence instead of
  restarting itself.
  ([#151](https://github.com/apexedgesystems/apex_csf/pull/151))

### Security

- `rustix` 1.1.6 in the Rust tools lock (RUSTSEC-2026-0486), and a seven-day
  dependency cooldown for relocks of the Python tools.
  ([#186](https://github.com/apexedgesystems/apex_csf/pull/186))
- Python tool dependencies re-locked under a 3.11 floor (pillow 13, filelock
  4.2, virtualenv 21.15), and block-buffer 0.12.1 in the Rust lock.
  ([#175](https://github.com/apexedgesystems/apex_csf/pull/175))
- Python tooling lock: virtualenv 21.6.1 to 21.14.5, clearing four published
  advisories. ([#165](https://github.com/apexedgesystems/apex_csf/pull/165))

## [0.0.1] - 2026-03-27

Initial release: real-time executive (Linux and bare-metal MCU),
communication protocol stack, RT-safe cryptography, simulation (gravity,
analog, GPU compute), Monte Carlo execution, math utilities, and the
multi-platform Docker/CMake/Make build system.

[Unreleased]: https://github.com/apexedgesystems/apex_csf/compare/v0.0.1...HEAD
[0.0.1]: https://github.com/apexedgesystems/apex_csf/releases/tag/v0.0.1
