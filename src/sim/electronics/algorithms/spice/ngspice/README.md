# Ngspice Module

**Namespace:** `sim::electronics::algorithms::spice::ngspice`
**Platform:** Linux-only
**C++ Standard:** C++23

C++ wrapper around libngspice for golden-reference SPICE simulations used to
validate the project's native device models.

---

## Table of Contents

1. [Overview](#1-overview)
2. [Quick Reference](#2-quick-reference)
3. [Design Principles](#3-design-principles)
4. [Module Reference](#4-module-reference)
   - [NgspiceWrapper](#ngspicewrapper) - libngspice wrapper
5. [Common Patterns](#5-common-patterns)
6. [Real-Time Considerations](#6-real-time-considerations)
7. [CLI Tools](#7-cli-tools)
8. [Example: Verify a MOSFET Model](#8-example-verify-a-mosfet-model)
9. [See Also](#9-see-also)

---

## 1. Overview

| Question                                 | Module / API                              |
| ---------------------------------------- | ----------------------------------------- |
| Is libngspice linked at build time?      | `NgspiceWrapper::isLibngspiceAvailable()` |
| How do I load a netlist from a file?     | `NgspiceWrapper::loadNetlist`             |
| How do I load a netlist from a string?   | `NgspiceWrapper::loadNetlistFromString`   |
| How do I run a DC operating point?       | `NgspiceWrapper::runDcOperatingPoint`     |
| How do I run a transient?                | `NgspiceWrapper::runTransient`            |
| How do I read a single node voltage?     | `NgspiceWrapper::getNodeVoltage`          |
| How do I read every node voltage?        | `NgspiceWrapper::getAllNodeVoltages`      |
| How do I read a transient waveform?      | `NgspiceWrapper::getNodeWaveform`         |
| Which libngspice is linked?              | `NgspiceWrapper::getVersion`              |
| What does an `NgspiceStatus` value mean? | `toString(NgspiceStatus)`                 |

---

## 2. Quick Reference

**Header:** `src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp`

```cpp
#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"

using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;
using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;

NgspiceWrapper ngspice;
double vout = 0.0;
if (ngspice.loadNetlist("circuit.sp") == NgspiceStatus::OK &&
    ngspice.runDcOperatingPoint() == NgspiceStatus::OK &&
    ngspice.getNodeVoltage("out", vout) == NgspiceStatus::OK) {
  // vout is ngspice's voltage at the netlist's node "out".
}
```

Node names are ngspice's: lower case, whatever case the netlist wrote them
in.

---

## 3. Design Principles

| Annotation      | Meaning                                                      |
| --------------- | ------------------------------------------------------------ |
| **RT-safe**     | No allocation, bounded execution, safe for real-time loops   |
| **NOT RT-safe** | May allocate or have unbounded I/O; call from non-RT context |

- **Verification only.** This module is a comparison tool for device-model
  validation, not a production solver. Use the native MNA stack for runtime
  simulation.
- **Optional dependency.** libngspice is detected at build time via
  `APEX_HAS_LIBNGSPICE`. When unavailable, the API returns
  `ERROR_LIBNGSPICE_NOT_AVAILABLE`, so a caller can skip the comparison
  and say so.
- **Status enums over exceptions.** Every entry point returns
  `NgspiceStatus`; no operation throws on circuit errors.
- **No answer is better than a wrong one.** A reference that answers for
  something other than what it was asked is worse than none. libngspice
  returns success for a netlist it took and for a command it ran, whatever
  became of either, so the wrapper reads ngspice's messages and reports
  these as failures, keeping nothing to read:
  - **A netlist ngspice reports an error for** (an element it cannot
    parse, a model it does not have, a file it cannot include, no `.end`,
    a command of its control section that fails or that it does not
    have): `ERROR_NETLIST_LOAD_FAILED`.
  - **A netlist ngspice says it read in part.** A resistor, capacitor or
    inductor line it cannot use, or an initial condition on a node that is
    not there, is left out with a warning that says "ignored", and what
    remains is another circuit: `ERROR_NETLIST_LOAD_FAILED`.
  - **An analysis ngspice abandoned** (a singular matrix, a transient
    whose step became too small, a stop time or step it refuses):
    `ERROR_SIMULATION_FAILED`.
  - **A transient that did not reach its stop time.** A breakpoint in the
    netlist's control section pauses a run partway. A transient is passed
    on only when its last time is the stop time that was asked for and
    every vector has a value at every time: `ERROR_SIMULATION_FAILED`,
    with no part of the waveform kept.
  - **An operating point taken from ngspice's transient fallback.** When
    no iteration finds the operating point, ngspice runs a transient for a
    fixed time, takes where it ended and calls that a success. It need not
    be an operating point: a capacitor fed by a current source comes back
    partly charged. `ERROR_SIMULATION_FAILED`, for the operating point and
    for a transient that would start from it. Loosen the tolerances asked
    of ngspice until its iteration converges instead.
- **Only what ngspice reports.** The wrapper sees what libngspice says
  and what it hands back, no more. What ngspice leaves out of a netlist
  without a message is not detected: an option it does not know is
  dropped in silence and the netlist loads. `OK` from a load means that
  ngspice reported no error and no omission, not that every feature the
  netlist asks for was applied.
- **One circuit, and the results are its own.** libngspice is one
  simulator for the process and holds one circuit. A load drops the
  circuit before it and the wrapper's results, whether or not the new
  netlist loads; an analysis drops the results of the analysis before it,
  whether or not it solves or is refused. The wrapper that loaded last has
  the circuit: an analysis on another wrapper returns
  `ERROR_NOT_INITIALIZED` and leaves that wrapper nothing to read.
- **A netlist can end the library's use.** A control section can tell
  libngspice to quit, as decks written for batch runs do, and libngspice
  exits by itself on an error it does not recover from, such as a
  parameter that is not defined. It takes no netlist after that, so that
  load fails and every later load in the process returns
  `ERROR_LIBNGSPICE_NOT_AVAILABLE`.
- **A netlist has an element.** libngspice takes a netlist with no
  element and crashes analysing it. After a load the wrapper reads
  libngspice's own listing of the circuit, and refuses one with no element
  line: elements from an included file and from a subcircuit in use count,
  a subcircuit that is only defined does not.

---

## 4. Module Reference

### NgspiceWrapper

**Header:** `NgspiceWrapper.hpp`
**Purpose:** C++ facade over libngspice's shared-library API.

#### Key Types

```cpp
enum class NgspiceStatus : std::uint8_t {
  OK = 0,
  ERROR_NOT_INITIALIZED,
  ERROR_NETLIST_LOAD_FAILED,
  ERROR_SIMULATION_FAILED,
  ERROR_NODE_NOT_FOUND,
  ERROR_LIBNGSPICE_NOT_AVAILABLE,
};

const char* toString(NgspiceStatus status) noexcept;
```

#### API

| Method                             | Description                                                                     | RT-Safe |
| ---------------------------------- | ------------------------------------------------------------------------------- | ------- |
| `isLibngspiceAvailable()` (static) | Whether libngspice is linked                                                    | Yes     |
| `loadNetlist(path)`                | Load a netlist from a file                                                      | No      |
| `loadNetlistFromString(s)`         | Load a netlist from an in-memory string; its first line is the title            | No      |
| `runDcOperatingPoint()`            | Solve the operating point by iteration                                          | No      |
| `runTransient(tStop, tStep)`       | Solve a transient from such an operating point; `OK` only if it reached `tStop` | No      |
| `getNodeVoltage(name, v)`          | Read one node's voltage; after a transient, at its last time                    | No      |
| `getAllNodeVoltages()`             | Read every node's voltage and every source's current                            | No      |
| `getNodeWaveform(name, ts, vs)`    | Read a transient waveform                                                       | No      |
| `getVersion()`                     | The linked library's version as it reports it, e.g. `ngspice-42`                | No      |
| `clear()`                          | Drop the results and, if this wrapper has it, the circuit                       | No      |

What each status means:

| Status                           | Returned when                                                                                                                  |
| -------------------------------- | ------------------------------------------------------------------------------------------------------------------------------ |
| `OK`                             | ngspice reported no error and no omission reading the netlist; it ran the analysis to its end and solved it; the name is there |
| `ERROR_NOT_INITIALIZED`          | An analysis is asked of a wrapper that has no circuit loaded                                                                   |
| `ERROR_NETLIST_LOAD_FAILED`      | The file cannot be read, the netlist has no element, or ngspice did not read all of it                                         |
| `ERROR_SIMULATION_FAILED`        | ngspice abandoned the analysis, or fell back on its transient operating point                                                  |
| `ERROR_NODE_NOT_FOUND`           | The last analysis solved no node of that name, or failed, or none has run                                                      |
| `ERROR_LIBNGSPICE_NOT_AVAILABLE` | The build has no libngspice: every load and analysis. libngspice has exited: every later load                                  |

The results hold every vector of the analysis. Besides node voltages that
is the current through each voltage source, in amperes, under
`<source>#branch` (for a source `VDS`, `vds#branch`), and after a transient
the last time under `time`.

The checks read the messages of libngspice 42, the version the build images
carry, which hands each message to the wrapper before the call that caused
it returns. The unit tests exercise those messages with libngspice 42 on
Linux, delivered that way. A library of another version, or one that
delivers its messages after the call has returned, is not qualified by
them. Three of the checks have no netlist that reaches them (a command
that is not implemented, an analysis that did not start, a vector shorter
than the time points), and for a paused transient the message and the
stop-time check each catch it alone.

#### Tests

| Target                                           | What it covers                                                                                                                                                                                                                                                        |
| ------------------------------------------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `sim_electronics_algorithms_spice_ngspice_uTest` | Loading, both analyses, reported failures, results, one circuit among wrappers                                                                                                                                                                                        |
| `NgspiceVerification_Dev`                        | The Level 1, Level 2, Level 3 and BSIM3 MOSFET models, the charge Level 2, Level 3 and BSIM3 devices store, the SPICE diode, the SPICE bipolar transistor and the SPICE junction field-effect transistor, against ngspice (built by the dev-test target, run by hand) |
| `Ngspice_PTEST`                                  | The cost of making a wrapper, and of loading, solving and reading a divider                                                                                                                                                                                           |

ngspice's BSIM3 device writes its parameter check to `b3v33check.log` in the
working directory each time a `LEVEL=8` card is loaded, through the wrapper
as anywhere else. The BSIM3 comparison runs each card in a working directory
of its own, made under the system's temporary directory and removed when the
card is done, so it neither writes the file into the directory it is started
in nor removes one from it.

#### Data Sources

- libngspice via `<ngspice/sharedspice.h>` when `APEX_HAS_LIBNGSPICE` is set.

---

## 5. Common Patterns

### Detect libngspice at Startup

```cpp
if (!NgspiceWrapper::isLibngspiceAvailable()) {
  // No reference to compare with: skip the comparison and say so.
  return;
}
```

### DC Operating Point

```cpp
NgspiceWrapper ng;
if (ng.loadNetlist("circuit.sp") != NgspiceStatus::OK) {
  return; // ngspice did not read the whole netlist
}
if (ng.runDcOperatingPoint() != NgspiceStatus::OK) {
  return; // no operating point found by iteration: there is nothing to compare with
}
double vout = 0.0;
if (ng.getNodeVoltage("out", vout) != NgspiceStatus::OK) {
  return; // the netlist has no node "out"
}
```

### Transient Waveform

```cpp
NgspiceWrapper ng;
std::vector<double> ts, vs;
if (ng.loadNetlist("rc_circuit.sp") == NgspiceStatus::OK &&
    ng.runTransient(/*tStop=*/1e-6, /*tStep=*/1e-9) == NgspiceStatus::OK &&
    ng.getNodeWaveform("out", ts, vs) == NgspiceStatus::OK) {
  // ts runs from 0 to tStop at the times ngspice chose; vs is the voltage at each.
}
```

### A Source's Current

```cpp
double amperes = 0.0;
if (ng.getNodeVoltage("vds#branch", amperes) == NgspiceStatus::OK) {
  // The current through source VDS, positive into its + terminal.
}
```

---

## 6. Real-Time Considerations

### RT-Safe Functions

- `NgspiceWrapper::isLibngspiceAvailable()` - trivial accessor.

### NOT RT-Safe Functions

- Every other method. The constructor, `loadNetlist`,
  `loadNetlistFromString`, `runDcOperatingPoint`, `runTransient`, `clear`,
  `getVersion` and the destructor call libngspice, which allocates, performs
  I/O, and runs unbounded numerical solves. `getNodeVoltage`,
  `getAllNodeVoltages` and `getNodeWaveform` read what the last analysis
  left in the wrapper: a name lookup, and for a waveform two copies.

### Recommended Configuration

- Use only for offline verification, never inside a real-time loop.
- Compare against the native MNA solver in unit tests with a tolerance set by
  the expected device-model accuracy (typically 1% for first-order devices).

---

## 7. CLI Tools

None.

---

## 8. Example: Verify a MOSFET Model

```cpp
#include "src/sim/electronics/algorithms/spice/ngspice/inc/NgspiceWrapper.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/MosfetLevel1.hpp"

#include <gtest/gtest.h>
#include <string>

using sim::electronics::algorithms::spice::ngspice::NgspiceStatus;
using sim::electronics::algorithms::spice::ngspice::NgspiceWrapper;
using sim::electronics::devices::nonlinear::MosfetLevel1;
using sim::electronics::devices::nonlinear::MosfetLevel1Params;

TEST(MosfetLevel1, MatchesNgspiceAtFixedBias) {
  // The first line of a netlist is its title.
  const std::string netlist = "MOSFET Level 1 at a fixed bias\n"
                              "M1 drain gate 0 0 NMOD W=10u L=1u\n"
                              ".model NMOD NMOS (LEVEL=1 VTO=0.7 KP=100u LAMBDA=0.02)\n"
                              "VDS drain 0 5.0\n"
                              "VGS gate 0 2.0\n"
                              ".end\n";

  NgspiceWrapper ngspice;
  ASSERT_EQ(ngspice.loadNetlistFromString(netlist), NgspiceStatus::OK);
  ASSERT_EQ(ngspice.runDcOperatingPoint(), NgspiceStatus::OK);

  // The drain current is the current the drain's source supplies: what flows
  // into its + terminal, negated.
  double sourceCurrent = 0.0;
  ASSERT_EQ(ngspice.getNodeVoltage("vds#branch", sourceCurrent), NgspiceStatus::OK);
  const double ngspiceIds = -sourceCurrent;

  // ngspice multiplies KP by W/L; the native model's Kp is that product.
  MosfetLevel1Params params;
  params.Kp = 100e-6 * (10e-6 / 1e-6);
  params.Vth = 0.7;
  params.lambda = 0.02;
  const double ourIds = MosfetLevel1::current(/*vgs=*/2.0, /*vds=*/5.0, params);

  EXPECT_NEAR(ourIds, ngspiceIds, ngspiceIds * 0.01);
}
```

---

## 9. See Also

- [Nonlinear device models](../../../devices/nonlinear/README.md) - Models verified against this wrapper
- [Intel 4004](../../../chips/intel4004/README.md) - Per-gate validation against ngspice
- [ngspice manual](https://ngspice.sourceforge.io/docs.html)
