# Apex CMake Build System

Modular CMake infrastructure for the Apex CSF C++ project. Provides consistent
target creation, CUDA integration, testing, cross-compilation, bare-metal
firmware, and release packaging support.

## Quick Start

```cmake
# In your module's CMakeLists.txt
include(apex/All)  # or individual modules as needed

apex_add_library(
  NAME   mylib
  TYPE   SHARED
  INC    ${CMAKE_CURRENT_SOURCE_DIR}/inc
  SRC    src/foo.cpp src/bar.cpp
)
```

## Modules

All modules are included via `All.cmake` in strict dependency order:

| Module                    | Purpose                                                               |
| ------------------------- | --------------------------------------------------------------------- |
| `Core.cmake`              | Guards, module helpers, standard opt-ins                              |
| `BuildAcceleration.cmake` | ccache, fast linker (mold/lld), split DWARF                           |
| `Cuda.cmake`              | CUDA sources, NVML, CUPTI integration                                 |
| `Targets.cmake`           | `apex_add_library`, `apex_add_app`, `apex_add_tool`                   |
| `Manifest.cmake`          | `lib.manifest` support contracts: per-platform probe targets          |
| `BuildInfo.cmake`         | Build identity source regenerated every build (`apex_add_build_info`) |
| `Coverage.cmake`          | Code coverage instrumentation and reporting                           |
| `Testing.cmake`           | GTest/GMock unit, performance, and component tests                    |
| `Docs.cmake`              | Doxygen per-library HTML + docs landing page                          |
| `DataDefinitions.cmake`   | Struct dictionary manifest registration                               |
| `Packaging.cmake`         | Application deployment packaging (`package_<APP>`)                    |
| `Firmware.cmake`          | Bare-metal firmware targets (STM32, AVR, Pico, ESP32)                 |
| `Summary.cmake`           | Configure-time build environment summary                              |
| `All.cmake`               | Convenience include for all modules                                   |

### Tools the build calls

The modules wrap no tool. `toolkeeper.toml` names each tool the build calls
and its version, the images install them, and the root `CMakeLists.txt` loads
toolkeeper's CMake package, whose functions the modules call:

| Function                     | Called from                         |
| ---------------------------- | ----------------------------------- |
| `toolkeeper_ccache`          | `BuildAcceleration.cmake`           |
| `toolkeeper_upx`             | `Core.cmake` (`apex_add_upx_copy`)  |
| `toolkeeper_sanitizers`      | root `CMakeLists.txt` (`SANITIZER`) |
| `toolkeeper_clang_tidy`      | root `CMakeLists.txt`               |
| `toolkeeper_clang_tidy_cuda` | `Core.cmake` (standard opt-ins)     |
| `toolkeeper_coverage`        | `Coverage.cmake`                    |
| `toolkeeper_coverage_report` | `Coverage.cmake`                    |
| `toolkeeper_doxygen`         | `Docs.cmake`                        |

What the modules keep is this project's own: which targets get a packed copy
and where it goes, which libraries a coverage figure is attributed to, and
which directories a library's pages are written from.

## Configuration Options

### Build Types

```bash
cmake -DCMAKE_BUILD_TYPE=Debug    # Debug symbols, no optimization
cmake -DCMAKE_BUILD_TYPE=Release  # Full optimization, NDEBUG defined
```

### Feature Toggles

| Variable               | Default | Description                           |
| ---------------------- | ------- | ------------------------------------- |
| `APEX_TARGETS_VERBOSE` | OFF     | Print per-target details at configure |
| `ENABLE_COVERAGE`      | OFF     | Enable code coverage (Debug only)     |
| `ENABLE_UPX`           | ON      | Create UPX-compressed binaries        |
| `UPX_COMPRESS_SHARED`  | OFF     | Pack shared libraries as well         |
| `ENABLE_CLANG_TIDY`    | OFF     | Run clang-tidy during build           |
| `PROJECT_BUILD_DOCS`   | ON      | Generate Doxygen documentation        |

### CUDA Options

| Variable                  | Default | Description                            |
| ------------------------- | ------- | -------------------------------------- |
| `CUDA_ARCHS`              | 89      | SM architectures (semicolon-separated) |
| `CUDA_KEEP_INTERMEDIATES` | ON      | Keep NVCC .ptx/.cubin files            |
| `APEX_REQUIRE_CUDA`       | OFF     | Fail if CUDA not found (cross builds)  |

### Sanitizers

```bash
cmake -DSANITIZER=asan   # Address sanitizer
cmake -DSANITIZER=tsan   # Thread sanitizer
cmake -DSANITIZER=ubsan  # Undefined behavior sanitizer
cmake -DSANITIZER=rtsan  # Realtime sanitizer (blocking calls in RT code)
```

## Target Creation

### Libraries

```cmake
# Compiled library (STATIC or SHARED)
apex_add_library(
  NAME          mylib
  TYPE          SHARED
  INC           ${CMAKE_CURRENT_SOURCE_DIR}/inc
  SRC           src/impl.cpp
  DEPS_PUBLIC   fmt::fmt
  DEPS_PRIVATE  internal_lib
  DEFS_PUBLIC   MYLIB_HAS_FOO=1 # Compile definitions users of the library inherit
  REQUIRES      POSIX           # Default; use BAREMETAL to include on bare-metal
)

# Header-only library
apex_add_interface_library(
  NAME            mylib_headers
  INC             ${CMAKE_CURRENT_SOURCE_DIR}/inc
  DEPS_INTERFACE  fmt::fmt
)

# CUDA sidecar library
apex_add_library_cuda(
  NAME   mylib_cuda
  CORE   mylib           # Links the CPU library
  SRC    src/kernels.cu
  SEPARABLE              # Enable relocatable device code
)
```

Libraries require POSIX by default and are skipped on bare-metal builds. Add
the `BAREMETAL` flag to include a library in bare-metal builds. SHARED libraries
are automatically converted to STATIC on bare-metal.

### Apps (Production Executables)

```cmake
apex_add_app(
  NAME  myapp
  SRC   main.cpp
  LINK  mylib fmt::fmt
  # NO_UPX       # Optional: skip auto-UPX compression
)
```

Apps output to `bin/` and automatically get UPX compression enabled. Defining an
app does not, by itself, make it deployable -- declare a deployment with
`apex_add_deployment()` to package it (see [Packaging](#packaging)).

### Tools (Internal Utilities)

```cmake
apex_add_tool(
  NAME  mytool
  SRC   main.cpp
  LINK  mylib
)
```

Tools output to `bin/tools/<role>`, the role being the `tools/<role>/cpp/<tool>`
directory the call sits in. A build-role tool is part of a plain build and
installs; a tool of any other role builds on request through its role
aggregate (`make tools-<role>`) and does not install.

### Firmware (Bare-Metal Executables)

```cmake
apex_add_firmware(
  NAME          my_firmware
  MCU           STM32L476RG
  LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/linker/memory.ld
  SRC           src/main.cpp src/startup.cpp
  LINK          my_hal_lib
  INC           ${CMAKE_CURRENT_SOURCE_DIR}/inc
  DEFS          HSE_VALUE=8000000
  STACK_SIZE    0x2000
  HEAP_SIZE     0x1000
)
```

Platform-specific post-build actions are dispatched by `APEX_HAL_PLATFORM`:

| Platform | Post-Build                                 | SDK           |
| -------- | ------------------------------------------ | ------------- |
| `stm32`  | objcopy to .bin/.hex, size report          | STM32Cube HAL |
| `avr`    | objcopy to .hex, size with MCU percentages | avr-libc      |
| `pico`   | Size report (Pico SDK generates binaries)  | Pico SDK      |
| `esp32`  | Size report (ESP-IDF generates binaries)   | ESP-IDF       |

### Tests

```cmake
# Unit tests with GoogleTest
apex_add_gtest(
  TARGET   MyLib_Test
  SOURCES  test_foo.cpp test_bar.cpp
  LINK     mylib
  LABELS   Unit
)

# Performance tests (not in CTest, run manually)
apex_add_ptest(
  TARGET   MyLib_PTest
  SOURCES  perf_foo.cpp
  LINK     mylib
  TIMING_ALL            # Serialize all tests
)

# Component-level tests (not in CTest, run manually)
apex_add_devtest(
  TARGET   MyLib_Dev
  SOURCES  dev_foo.cpp
  LINK     mylib
)
```

Test output directories:

| Function           | Output Directory | In CTest |
| ------------------ | ---------------- | -------- |
| `apex_add_gtest`   | `bin/utests/`    | Yes      |
| `apex_add_ptest`   | `bin/ptests/`    | No       |
| `apex_add_devtest` | `bin/dtests/`    | No       |

## Code Coverage

The coverage system provides per-library HTML reports using LLVM's source-based
coverage. Coverage auto-detects project libraries from `LINK` dependencies.

### Requirements

- Clang compiler (coverage disabled with warning if GCC)
- Debug build type
- Native build (not cross-compilation)

### Enabling Coverage

Coverage is automatic for any `apex_add_gtest` that links project libraries.
Use `COVERAGE_FOR` to override the auto-detected library:

```cmake
apex_add_gtest(
  TARGET       TestMyLib
  SOURCES      mylib_test.cpp
  LINK         mylib fmt::fmt
  COVERAGE_FOR mylib          # Override: instrument only mylib
)
```

Use `NO_COVERAGE` to skip coverage entirely for a test target.

### Running Coverage

```bash
make coverage
```

This will:

1. Build with coverage instrumentation (`ENABLE_COVERAGE=ON`)
2. Run only tests labeled `Coverage` (`ctest -L Coverage`)
3. Generate per-library reports

### Output

Reports are generated in `build/<preset>/coverage/`:

| File               | Purpose                                         |
| ------------------ | ----------------------------------------------- |
| `index.html`       | Landing page: per-library and aggregate figures |
| `html/index.html`  | Annotated source report (browser)               |
| `lcov.info`        | LCOV format (Codecov, Coveralls, GitLab CI)     |
| `summary.json`     | Per-file summary the figures are derived from   |
| `.coverage-status` | Aggregate figures `make coverage-check` reads   |

### CUDA Limitations

Coverage only instruments host code. CUDA device kernels compiled by NVCC
are not covered:

| Code Type                | Covered?                     |
| ------------------------ | ---------------------------- |
| `.cpp` files             | Yes                          |
| Host code in `.cu` files | Yes (if Clang host compiler) |
| CUDA device kernels      | No                           |

## CUDA Integration

### Adding CUDA to Existing Targets

```cmake
apex_cuda_sources(mylib
  FILES src/kernel.cu
  SEPARABLE              # Optional: enable RDC
  RESOLVE_DEVICE_SYMBOLS # Optional: resolve at link time
  NO_CUDART              # Optional: don't auto-link cudart
)
```

### NVML and CUPTI

```cmake
# Defines COMPAT_NVML_AVAILABLE=1 or 0
apex_nvml_enable(mylib)

# Defines COMPAT_CUPTI_AVAILABLE=1 or 0
apex_cupti_enable(mylib)
```

In code:

```cpp
#if COMPAT_NVML_AVAILABLE
  nvmlInit();
#endif
```

### Environment Variables

| Variable           | Purpose                        |
| ------------------ | ------------------------------ |
| `NVML_ROOT`        | Custom NVML installation path  |
| `NVIDIA_ML_ROOT`   | Alternative to NVML_ROOT       |
| `CUDAToolkit_ROOT` | Override CUDA toolkit location |

## Data Definitions

Register `apex_data.toml` manifests for struct dictionary generation:

```cmake
apex_add_data_manifest()                          # Uses local apex_data.toml
apex_add_data_manifest(MANIFEST path/to/manifest) # Explicit path
```

The default form is a no-op when the directory holds no `apex_data.toml`; an
explicit `MANIFEST` path that does not exist, a `MANIFEST` keyword without a
value, or an unrecognized argument is a configure error. Manifests
are collected by `apex_finalize_data_manifests()` and written to
`apex_data_manifests.txt` in the build directory. The `make apex-data-db` target
reads this file and invokes `apex_data_gen` to produce JSON struct dictionaries;
`make check-data-db` generates the same list into a scratch tree as a gate.
`make check-data-manifest-helper` asserts the helper's contract on the fixture in
`test/data_manifest/`; `make check-data-db-contract` asserts the gate's verdicts
on `tools/build/fixtures/check-data-db/`.

## TPRM generation

`apex_add_tprm(NAME <App> MANIFEST <dir>/tprm.manifest)` turns a packing
manifest into build rules: every referenced TOML compiles with `cfg2bin`,
every `[master <file>.tprm]` block packs with `tprm_pack`, and every
sequence line compiles into the bank-directory naming the executive
consumes (`rts/{slot:03d}.rts`, `ats/{slot:03d}.ats`). Outputs land in
`<binary-dir>/tprm/` under an `apex_tprm_<App>` target that is part of the
default build, so no generated binary is ever committed and a TOML edit
repacks on the next build.

The manifest composes named groups into masters -- set union with no
shadowing (a fullUid or slot arriving twice in one master is a configure
error). See the grammar reference in
[Tprm.cmake](Tprm.cmake) and any demo's `tprm/tprm.manifest`.

Each packed master registers a **product** addressable as `<App>/<master>`
in deployment declarations.

With `EXEC <target>` the build also assembles a **constraint registry**
into the executive: each payload's declared legal ranges (min/max/
allowed/step, from the component `apex_data.toml` declarations carried
through the authoring TOMLs) compile into a fullUid -> table lookup the
payload reader consults at load. An out-of-range payload rejects with
its own fault code and the component runs on defaults -- the on-board
rail for payloads that bypassed ground tooling.

## Packaging

A **deployment** is one apex filesystem -- `bank_a/{bin,libs,tprm}` + a generic
`run.sh` -- owned by **exactly one executive**. That is the safety invariant:
one filesystem, one `--fs-root` owner. Two executives in one filesystem would
collide on `system.log`, the banks, and telemetry, so the model does not let you
express that -- `EXEC` is singular.

```cmake
apex_add_tprm(NAME ApexHilDemo MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/../tprm/tprm.manifest")
apex_add_deployment(
  NAME ApexHilDemo
  EXEC ApexHilDemo                        # exactly one executive
  TPRM ApexHilDemo/master_1khz.tprm       # optional; product ref or repo path
  TPRM_FALLBACK ApexHilDemo/safe_master.tprm   # optional; pre-stages bank_b
)
```

`TPRM` accepts a product reference (`<App>/<master>`, preferred) or a
repo-relative file path. A product reference also stages the app's
generated mission bank into `bank_a/rts` and `bank_a/ats`, so the
deployed filesystem boots with the manifest's full sequence set
resident. `TPRM_FALLBACK` stages its master into
`bank_b/tprm/master.tprm` -- a pre-staged known-good configuration the
executive can swap to (RELOAD_TPRM against the inactive bank) with zero
uplink; bank_b stays otherwise minimal.

`apex_finalize_packages()` (called once at the end of the root `CMakeLists.txt`)
turns each declared deployment into a `package_<NAME>` target:

1. Derive the executive's shared-library closure from the **build graph** (its
   transitive link targets), not a post-hoc `readelf` walk -- deterministic and
   cross-architecture-trivial.
2. `install(COMPONENT <NAME>)` rules stage the executive, its closure (runtime
   symlink chains), the TPRM, and the launcher into the canonical
   `bank_a/{bin,libs,tprm}` + `run.sh` layout.
3. `package_<NAME>` runs `cmake --install --component <NAME>` into
   `packages/<NAME>` and tars it.

Deployed binaries carry a relative RPATH -- `$ORIGIN/../libs` on the executive,
`$ORIGIN` on each shared library -- so a deployment is **self-contained**: every
binary finds its own libs with no `LD_LIBRARY_PATH`, and one deployment can
launch an executive in another.

Defining an executable with `apex_add_app()` does not, by itself, make it a
deployment -- packaging is declared explicitly. `mk/release.mk` consumes the
`package_<NAME>` targets for multi-platform release packaging.

### Supervisors (the watchdog)

A supervisor like `ApexWatchdog` owns **no** filesystem -- it `exec`s and
heartbeat-monitors an executive (via an inherited pipe, not the filesystem). So
it is its own single-exec deployment, and it launches the executive of another
deployment across filesystems:

```bash
./ApexWatchdog/run.sh --max-crashes 5 -- ../ApexHilDemo   # supervise a sibling
```

`run.sh` chooses the mode by the presence of `--`: without it, run this
deployment's executive directly; with it, this deployment's executive is a
supervisor and the token after `--` is the target deployment to launch.

### Bundles

`apex_add_bundle()` is the level above a deployment: it consolidates several
deployments + custom tools + arbitrary support files (docs, configs) into one
shippable tarball -- for a system that ships more than one apex filesystem at
once.

```cmake
apex_add_bundle(
  NAME        GroundStation
  DEPLOYMENTS ApexOpsDemo ApexActionDemo   # each its own apex filesystem
  TOOLS       my_cli_tool tprm_template    # tools of any kind, by name
  FILES       docs/OPERATIONS.md           # arbitrary support files/dirs
)
ninja package_GroundStation
```

`package_<NAME>` builds what the bundle stages (each deployment's executive and
TPRM products, each listed tool), then stages each deployment into its own
subdir (reusing that deployment's component), tools under `tools/`, and files at
the bundle root, and tars it:

```
GroundStation/ApexOpsDemo/run.sh + bank_a/{bin,libs,tprm}
GroundStation/ApexActionDemo/run.sh + bank_a/{bin,libs,tprm}
GroundStation/tools/bin/my_cli_tool + tools/libs/*.so*
GroundStation/tools/bin/tprm_template
GroundStation/tools/REQUIREMENTS.txt
GroundStation/docs/OPERATIONS.md
```

A bundle is the user's filesystem for one target: it is copied onto the target
and run in place, with nothing installed, built or fetched afterwards.

#### Tools in a bundle

`TOOLS` takes tools by name. What each kind brings and needs:

| Kind                  | Named by                                 | Staged as                                                                                      | Needs on the target                                                |
| --------------------- | ---------------------------------------- | ---------------------------------------------------------------------------------------------- | ------------------------------------------------------------------ |
| C++ tool              | its executable target                    | `tools/bin/<name>` and its project shared libraries in `tools/libs`                            | nothing beyond the package                                         |
| Rust tool             | the binary's name                        | `tools/bin/<name>`                                                                             | the system C library, and the commands it declares                 |
| Shell tool            | the script's file name                   | `tools/bin/<name>`                                                                             | the interpreter its first line names, and the commands it declares |
| Python console script | the script's name in `[project.scripts]` | `tools/bin/<name>`; its distribution and the distributions that requires in `tools/lib/python` | a `python3` its metadata allows; the interpreter is not carried    |

The Rust, shell and Python tools of this repository are registered by the tools
build (`tools/CMakeLists.txt`); a tool from elsewhere registers itself with
`apex_register_tool(NAME <name> KIND <bin|script|py> FILE <path> [DEPENDS
<target>] [PYTHON_LIB <dir>] [REQUIRES <command>...])`.

**What a tool runs on the target.** A package cannot carry the target's own
commands, so the tool's owner declares them and the package states them.
`REQUIRES` takes `<command>` for a command every run needs and
`<command>: <use>` for one that only that use needs. This repository's tools
declare them where each language declares a tool:

| Kind  | Declared in                                                                                                |
| ----- | ---------------------------------------------------------------------------------------------------------- |
| Rust  | `[package.metadata.apex.requires]` in the crate's `Cargo.toml`: `<binary> = ["upx", "tar: --archive-dir"]` |
| Shell | the `# Requires:` line of the script's header, separated by commas: `# Requires: cp, sed, tar`             |

`tools/REQUIREMENTS.txt` in the package lists each staged tool with its
interpreter and these commands, and the package step prints each tool's staged
payload size. A tool with an interpreter or an every-run command to find is started by
a launcher in `tools/bin/<name>` (the tool itself is in `tools/libexec`): it
looks for each one first and, when one is missing, prints one line naming it
and exits 127 without starting the tool.

**Python tools.** A Python tool carries only its own distribution and what that
requires, not the rest of its role's installed packages:

- A requirement is followed with the extras it asks for (`dep[fast]` brings what
  `dep` requires under `fast`), and its environment marker is decided for the
  active extras and the `python3` that runs the build, which stands for the one
  the library was installed for. What the marker selects has to be installed, or
  the package step fails, and is carried; anything else stays behind, even when
  it is installed for another tool.
- The launcher finds `tools/lib/python` relative to itself and checks the
  interpreter before importing the tool: every `Requires-Python` clause of every
  carried distribution has to hold. A clause it cannot check (a pre-release
  version, `===`, more than three numbers) fails the package step.
- A marker can come out differently on the target, so the launcher holds the
  target to the build's answers. Each comparison of `python_version` or
  `python_full_version` that selected a requirement has to give the target's
  `python3` the answer it gave the build's; `tools/REQUIREMENTS.txt` lists them
  in the form that is true (`python_version >= 3.10`). A requirement selected by
  the Python implementation holds the target to the build's implementation, and
  compiled modules tie the package to the build's `python3` minor version.
  `os_name`, `sys_platform` and `platform_system` are the same on both sides.
- A requirement whose selection the build cannot answer for the target fails
  the package step: one that turns on `platform_machine` in a cross build, and
  one that turns on the kernel version (`platform_release`, `platform_version`)
  or on `implementation_version` in any build. So does a comparison outside what
  is read: `~=`, `===` or `in` on a version, more than three numbers, a
  pre-release or a trailing `.*` written on the left of the comparison
  (`"3.11.0rc1" < python_full_version`), an ordering of text, text or an
  extra's name compared with something an installer may read as a version
  (`os_name == "V3"`, `extra == "v1"`), or an extra written on the right of
  the comparison.
- An interpreter is read by its release numbers (major, minor, micro), so a
  pre-release `python3` counts as its release.

What cannot work on the target fails the build, not the user's first run:

- a `TOOLS` name that is neither an executable target nor a registered tool
  fails the configure, naming the bundle and the tool;
- a tool built for another architecture than the bundle's executive (a Rust tool
  in a cross build, a Python distribution with modules compiled for the build
  machine) fails the package step, naming the tool and both architectures;
- `TOOLS` in a bare-metal build fails the configure: firmware ships as a
  flashable image and has no filesystem to carry tools.

`make check-bundle-packaging` asserts all of this on a fixture
(`cmake/apex/test/bundle_packaging`).

An executive and its watchdog are **two** deployments (two filesystems), shipped
together in a bundle; the watchdog supervises the executive across them. A bundle
is for distinct filesystems shipped as one artifact -- never for putting two
executives in one filesystem.

## Cross-Compilation

### Jetson (aarch64)

```bash
cmake --preset cross-jetson-debug
```

The toolchain automatically:

- Selects aarch64 cross-compilers
- Points CUDA to aarch64 target libraries
- Uses QEMU for test discovery (if available)

### Key Variables

| Variable                        | Description                 |
| ------------------------------- | --------------------------- |
| `CMAKE_TOOLCHAIN_FILE`          | Path to toolchain file      |
| `CMAKE_SYSROOT`                 | Target system root          |
| `CMAKE_CROSSCOMPILING_EMULATOR` | QEMU path for running tests |

### Available Toolchains

| File                           | Target                     |
| ------------------------------ | -------------------------- |
| `toolchains/jetson-aarch64`    | Jetson (aarch64 + CUDA)    |
| `toolchains/rpi-aarch64`       | Raspberry Pi 4/5 (aarch64) |
| `toolchains/riscv64-linux-gnu` | RISC-V 64-bit Linux        |
| `toolchains/stm32-gcc`         | ARM Cortex-M4 (STM32L4xx)  |
| `toolchains/avr-gcc`           | AVR ATmega328P (Arduino)   |
| `toolchains/pico-gcc`          | ARM Cortex-M0+ (RP2040)    |
| `toolchains/esp32-gcc`         | Xtensa LX7 (ESP32-S3)      |
| `toolchains/zephyr`            | Zephyr RTOS (multi-arch)   |

## Output Structure

```
build/
  bin/
    MyApp           # Production apps (apex_add_app)
    upx/MyApp.upx   # UPX-compressed copy
    tools/          # Internal tools (apex_add_tool)
    utests/         # Unit tests
    ptests/         # Performance tests
    dtests/         # Component-level tests
  lib/              # Shared/static libraries
  firmware/         # Bare-metal firmware (.elf, .bin, .hex)
  docs/             # Doxygen output
  nvcc/             # CUDA intermediates (if enabled)
  packages/         # Release packages (per-app bin/ + lib/)
  coverage/         # Coverage report
    index.html      # Per-library and aggregate figures
    html/           # Annotated sources
    lcov.info       # LCOV export
    summary.json    # Per-file summary
```

## Build Performance

The `BuildAcceleration` module auto-detects and enables optimizations:

| Feature        | Tool              | Speedup          | Auto-enabled |
| -------------- | ----------------- | ---------------- | ------------ |
| Compiler cache | ccache            | 10-100x rebuilds | Yes          |
| Fast linker    | mold > lld > gold | 2-10x link time  | Yes (native) |
| Split DWARF    | -gsplit-dwarf     | 2-5x debug link  | Yes (Debug)  |

### Acceleration Options

| Variable               | Default | Description                     |
| ---------------------- | ------- | ------------------------------- |
| `APEX_USE_CCACHE`      | ON      | Use ccache if found             |
| `APEX_USE_FAST_LINKER` | ON      | Use mold/lld/gold if found      |
| `APEX_USE_SPLIT_DWARF` | ON      | Split debug info (Debug builds) |

## Troubleshooting

### NVML Not Found

NVML requires the NVIDIA driver. On systems without a GPU:

- Cross builds: Uses stubs (link-time only, runtime requires driver)
- Native builds: Set `NVML_ROOT` to a custom location

### CUDA Wrong Architecture (Cross Build)

Ensure `CUDAToolkit_ROOT` points to the target architecture:

```bash
cmake -DCUDAToolkit_ROOT=/usr/local/cuda/targets/aarch64-linux ...
```

### Compiler Triple Mismatch

Cross builds show `[OK]`/`[FAIL]` for compiler triples in the configure summary.
A failure means the compiler targets the wrong architecture. Check
`CMAKE_C_COMPILER_TARGET`.

### Coverage Shows 0%

- Verify Clang is the compiler (GCC not supported)
- Ensure tests link project libraries (auto-detected from `LINK`)
- Check that tests actually exercise the library code
