# Nonlinear Devices Module

**Namespace:** `sim::electronics::devices::nonlinear`
**Platform:** Linux-only
**C++ Standard:** C++23

Physics-based models for nonlinear circuit elements (diodes, MOSFETs,
JFETs, BJTs) with smooth I-V curves and analytic / numeric derivatives
suitable for Newton-Raphson stamping.

---

## Table of Contents

1. [Overview](#1-overview)
2. [Quick Reference](#2-quick-reference)
3. [Design Principles](#3-design-principles)
4. [Module Reference](#4-module-reference)
   - [Diode family](#diode-family) - Shockley, series resistance, SPICE, Schottky, Zener
   - [JFET family](#jfet-family) - Shichman, Level 2, SPICE
   - [MOSFET family](#mosfet-family) - Binary switch, Level 1, Level 2, Level 3, BSIM3
   - [BJT family](#bjt-family) - Ebers-Moll, SPICE
5. [Common Patterns](#5-common-patterns)
6. [Real-Time Considerations](#6-real-time-considerations)
7. [CLI Tools](#7-cli-tools)
8. [Example: Diode Forward Bias](#8-example-diode-forward-bias)
9. [See Also](#9-see-also)

---

## 1. Overview

| Question                                                  | Model                                                         |
| --------------------------------------------------------- | ------------------------------------------------------------- |
| How do I model a generic forward-biased diode?            | `DiodeShockley`                                               |
| How do I run a SPICE diode `.model D` card?               | `DiodeSpice`                                                  |
| How do I model a junction with series R and junction cap? | `DiodeSeriesResistance`                                       |
| How do I model a Schottky diode?                          | `SchottkyDiode`                                               |
| How do I model a Zener regulator?                         | `ZenerDiode`                                                  |
| How do I model a JFET?                                    | `JfetShichman` (3-region) or `JfetLevel2` (adds gate leakage) |
| How do I run a SPICE `.model NJF` or `PJF` card?          | `JfetSpice`                                                   |
| How do I model a digital MOSFET switch?                   | `MosfetBinarySwitch`                                          |
| How do I model an analog MOSFET?                          | `MosfetLevel1` (Shichman-Hodges)                              |
| How do I run a SPICE `LEVEL=2` model card?                | `MosfetLevel2`                                                |
| How do I run a SPICE `LEVEL=3` model card?                | `MosfetLevel3`                                                |
| How do I run a BSIM3v3 (`LEVEL=8`) model card?            | `MosfetBsim3`                                                 |
| How do I capture short-channel effects?                   | `MosfetLevel2`, `MosfetLevel3` or `MosfetBsim3`               |
| How do I model weak and moderate inversion?               | `MosfetBsim3`                                                 |
| How do I model a bipolar transistor?                      | `BjtEbersMoll`                                                |
| How do I run a SPICE `.model NPN` or `PNP` card?          | `BjtSpice`                                                    |

### Selection by Circuit Type

| Circuit Type           | Model                                 | Why                                              |
| ---------------------- | ------------------------------------- | ------------------------------------------------ |
| Intel 4004 CPU         | `MosfetBinarySwitch` / `MosfetLevel1` | Digital logic, 2,242 transistors, speed critical |
| Bipolar op-amp (LM741) | `BjtEbersMoll` / `BjtSpice`           | 4-region BJT model; a vendor's card with charge  |
| CMOS op-amp            | `MosfetLevel1` / `MosfetBsim3`        | Smooth I-V from weak inversion to strong         |
| Power supply rectifier | `DiodeShockley` / `DiodeSpice`        | Exponential diode characteristic                 |
| Voltage reference      | `ZenerDiode`                          | Breakdown-region regulation                      |

---

## 2. Quick Reference

```cpp
#include "src/sim/electronics/devices/nonlinear/inc/DiodeShockley.hpp"

using sim::electronics::devices::nonlinear::DiodeShockley;
using sim::electronics::devices::nonlinear::DiodeShockleyParams;

DiodeShockleyParams params{.Is = 1e-14, .n = 1.0, .Vt = 0.026};
const double I = DiodeShockley::current(/*v=*/0.7, params);
DiodeShockley::stamp(mna, anodeNet, cathodeNet, /*vDiode=*/0.7, params);
```

---

## 3. Design Principles

| Annotation      | Meaning                                                      |
| --------------- | ------------------------------------------------------------ |
| **RT-safe**     | No allocation, bounded execution, safe for real-time loops   |
| **NOT RT-safe** | May allocate or have unbounded I/O; call from non-RT context |

- **Static helpers, not classes.** Each model is a stateless `struct` /
  namespace with static `current`, `stamp`, and derivative helpers. The
  caller owns terminal voltages and net IDs.
- **Linearization on demand.** Every model exposes the Norton equivalent
  needed by Newton-Raphson stamping (`I_device = G * V + Ieq`).
- **No exceptions.** A junction's exponential is continued along its
  tangent above an argument of 80, so with positive finite parameters
  currents and conductances stay finite at the junction voltages a solve
  passes through (checked to 100 V either way). That is not a guarantee
  for every input: a parameter that is not positive or a value that is not
  finite is not guarded against, except in the series-resistance solve of
  `DiodeSeriesResistance` and `SchottkyDiode`, which refuses both and
  returns NaN, and in `DiodeSpice::prepare()`, which returns false.
  A NaN stamped into an MNA system is not reported by the system's solve,
  which can succeed with a node voltage that is NaN: a caller that may pass
  such values has to check its results.
- **Bounded, allocation-free evaluation.** Every model function is static,
  allocates nothing and does a bounded amount of work; stamping into a
  pre-sized MNA system performs only arithmetic. The series-resistance
  solve iterates, up to 60 times, and how many depends on its inputs.
  What a call costs, and whether a circuit built from these models meets
  a deadline, is for the user of the model to measure.

---

## 4. Module Reference

### Diode family

**Headers:** `DiodeShockley.hpp`, `DiodeSeriesResistance.hpp`,
`DiodeSpice.hpp`, `DiodeSpiceModel.hpp`, `DiodeSpiceCard.hpp`,
`SchottkyDiode.hpp`, `ZenerDiode.hpp`

| Model                   | Captures                                  | Notes                            |
| ----------------------- | ----------------------------------------- | -------------------------------- |
| `DiodeShockley`         | Forward exponential, reverse saturation   | Basic Is / n / Vt model          |
| `DiodeSeriesResistance` | Adds series R, junction capacitance       | A reduced model, not SPICE's     |
| `DiodeSpice`            | SPICE's diode from a `.model D` card      | Held to ngspice's device (below) |
| `SchottkyDiode`         | Lower turn-on, fast reverse recovery      | Suitable for low-voltage power   |
| `ZenerDiode`            | Forward conduction plus reverse breakdown | Vz, Ibv, Vbv parameters          |

Each model but `DiodeSpice` provides:

```cpp
[[nodiscard]] static double current(double v, const Params& p) noexcept;
[[nodiscard]] static double conductance(double v, const Params& p) noexcept;

static void stamp(MnaSystem& mna, NetID anode, NetID cathode,
                  double vDiode, const Params& p);
```

`DiodeSeriesResistance` is an ideal junction in series with a resistance,
with a junction capacitance. It has no breakdown, no reverse-region term,
no temperature laws and no knee currents, and its capacitance stays at
`Cj0` under forward bias.

#### DiodeSpice

SPICE's diode: the junction of a `.model D` card at an area and a
temperature. `DiodeSpiceModel` carries the card with SPICE's parameter
names, units and defaults.

| Parameter | Field  | Default  | Meaning                                                    |
| --------- | ------ | -------- | ---------------------------------------------------------- |
| `IS`      | `is`   | 1e-14 A  | Saturation current; below 1e-28 A it is taken as 1e-28 A   |
| `N`       | `n`    | 1        | Emission coefficient                                       |
| `RS`      | `rs`   | 0 ohm    | Series resistance; 0 = none                                |
| `BV`      | `bv`   | none     | Reverse breakdown voltage, a magnitude                     |
| `IBV`     | `ibv`  | 1e-3 A   | Reverse current at the breakdown voltage                   |
| `NBV`     | `nbv`  | `N`      | Breakdown emission coefficient                             |
| `IKF`     | `ikf`  | none     | Forward knee current; below 1e-28 A it is none             |
| `IKR`     | `ikr`  | none     | Reverse knee current; below 1e-28 A it is none             |
| `CJO`     | `cjo`  | 0 F      | Zero-bias junction capacitance                             |
| `VJ`      | `vj`   | 1 V      | Junction potential; above 1 / `FC` it is taken as 1 / `FC` |
| `M`       | `m`    | 0.5      | Grading coefficient; above 0.9 it is taken as 0.9          |
| `FC`      | `fc`   | 0.5      | Fraction of `VJ` above which the capacitance is straight   |
| `TT`      | `tt`   | 0 s      | Transit time                                               |
| `EG`      | `eg`   | 1.11 eV  | Activation energy                                          |
| `XTI`     | `xti`  | 3        | Temperature exponent of the saturation current             |
| `TNOM`    | `tnom` | 300.15 K | Temperature the parameters were measured at                |

`DiodeSpiceInstance` gives the area (`AREA`, default 1) and the device
temperature (K, default 300.15). `IS`, 1 / `RS`, `CJO` and the knee
currents scale with the area; `IBV` does not.

| Call                                                | Gives                                                      |
| --------------------------------------------------- | ---------------------------------------------------------- |
| `prepare(card, instance, device)`                   | The device at its temperature; false when refused          |
| `evaluate(vd, device, gmin)`                        | Junction current and conductance, `gmin`'s share included  |
| `charge(vd, at, device)`                            | Depletion and diffusion charge, and their capacitance      |
| `limit(vNew, vOld, device)`                         | The junction voltage to evaluate at between two iterations |
| `stamp(mna, anode, inner, cathode, vd, at, device)` | The linearized diode in a dense system                     |

```cpp
#include "src/sim/electronics/devices/nonlinear/inc/DiodeSpice.hpp"

using namespace sim::electronics::devices::nonlinear;

DiodeSpiceModel card;
card.is = 2.5e-9;
card.n = 1.8;
card.rs = 0.6;
card.bv = 75.0;
card.cjo = 4e-12;

DiodeSpiceDevice device;
if (!DiodeSpice::prepare(card, {.area = 1.0, .temp = 300.15}, device)) {
  // the card or the instance is refused
}

// At a Newton iterate: the junction's voltage, inner net to cathode.
const double VD = DiodeSpice::limit(proposed, previous, device);
const DiodeSpicePoint AT = DiodeSpice::evaluate(VD, device);
DiodeSpice::stamp(mna, anodeNet, innerNet, cathodeNet, VD, AT, device);
```

**The current.** Forward, and down to -3 `N` vt: `IS (exp(v / (N vt)) - 1)`.
Below that: `-IS (1 + (3 N vt / (e v))^3)`, which tends to `-IS`. Beyond the
breakdown voltage, when the card gives one: `-IS exp(-(BV' + v) / (NBV vt))`,
where `prepare()` finds `BV'` by SPICE's matching:
`IS (exp((BV - BV') / (NBV vt)) - 1 + BV' / vt)` is `IBV` to a thousandth.
An `IBV` below `IS BV / vt` leaves `BV'` at `BV`. The knee
currents bend the current toward its square root at high injection.
`evaluate()` adds `gmin` across the junction, 1e-12 S unless the caller
gives another.

**The charge.** The depletion charge of a graded junction, continued along
a straight capacitance above `FC VJ`, and the diffusion charge `TT` times
the current. `charge()` returns the charge and its capacitance: integrating
it over a time step is the caller's.

**The series resistance is a net.** With `RS` above zero the junction is
between a net of the device's own and the cathode, and `stamp()` puts
`AREA / RS` between the anode and that net: the caller allots the net and
reads the junction voltage across it. Without `RS`, pass the anode's net as
the inner one.

**Temperature.** `IS`, `VJ` and `CJO` move from `TNOM` to the device
temperature as SPICE moves them, and vt with it.

**The card as text.** `spiceCardText(card)` (`DiodeSpiceCard.hpp`) is the
card as the parameter list of a `.model D` line, naming every parameter
that is off its default, for running the same card in an external
simulator. It builds a string and is not for a real-time path.

**Not modelled.** The card has no sidewall junction (`JSW`, `CJSW` and their
kin), no tunnel or recombination current (`JTUN`, `ISR`), no temperature
coefficients of `BV`, `RS`, `M` and `TT`, no second set of temperature laws
(`TLEV`, `TLEVC`), no self-heating and none of the metal and polysilicon
capacitors of `LEVEL=3`. Noise is not modelled.

**Checked against ngspice 42.** `DiodeSpiceVerification_dTest.cpp` (in
`algorithms/spice/ngspice/dtst`) runs eleven cards, one of them at three
temperatures, over 229 source voltages from beyond breakdown to well forward:
the default card, a rectifier with and without `RS`, knee currents with an
`NBV` of its own, an `IBV` below what the reverse branch carries and one
just above it that takes two matching passes, an area of four, -40, 85 and 125 C with `EG` and `XTI` of the card's own, a `TNOM` of
50 C, an `IS` below the floor, and `M` and `VJ` above their limits. At each
voltage the current and conductance from an operating point, and the charge
and capacitance from the end of a run in time, are compared at the junction
voltage ngspice holds the device at. All agree to 1e-9 of the value, with
1e-22 (A, S, C or F) besides. The largest differences measured, relative to
the value: current 7.0e-15, conductance 7.4e-15, charge 6.9e-15, capacitance
6.8e-15, all four on the card with knee currents.

Not compared: `limit()`, which ngspice does not report and the unit tests
hold to its formulas, and any voltage that takes an exponent above 80.

**Where it differs from ngspice's device.**

- Above an exponent of 80 (2.07 V across a junction of `N` = 1 at 27 C) an
  exponential is continued along its tangent, where ngspice evaluates the
  exponential itself.
- `prepare()` refuses a card or an instance that ngspice's device takes: a
  temperature not above zero; `IS`, `N`, `IBV`, `NBV`, `VJ` or the area not
  above zero; a `BV` given and not above zero; `RS`, `CJO` or `TT` below
  zero; `FC` outside [0, 1); a value that is not a number. What ngspice
  computes from those was not compared.
- ngspice warns when it raises `IBV` to what the reverse branch carries, or
  cannot match the breakdown branch in 25 passes. `prepare()` makes the same
  choices and reports nothing.
- ngspice's PSPICE and LTSPICE compatibility modes put 100 micro-ohm in a
  card without `RS`. The model does not.

### JFET family

**Headers:** `JfetShichman.hpp`, `JfetLevel2.hpp`, `JfetSpice.hpp`,
`JfetSpiceModel.hpp`, `JfetSpiceCard.hpp`

| Model          | Captures                                        |
| -------------- | ----------------------------------------------- |
| `JfetShichman` | Three-region Shichman-Hodges I-V                |
| `JfetLevel2`   | Adds gate leakage and subthreshold conduction   |
| `JfetSpice`    | SPICE's transistor from a `.model NJF/PJF` card |

`JfetShichman` and `JfetLevel2`:

```cpp
[[nodiscard]] static double current(double vgs, double vds, const Params& p) noexcept;
static void stamp(MnaSystem& mna, NetID drain, NetID gate, NetID source,
                  double vgs, double vds, const Params& p);
```

#### JfetSpice

SPICE's junction field-effect transistor from a `.model NJF` or
`.model PJF` card, at an area and a temperature, held to ngspice's device.
`JfetSpiceModel` carries the card with SPICE's parameter names, units and
defaults:

| Parameters                       | What they set                                               |
| -------------------------------- | ----------------------------------------------------------- |
| `VTO`, `BETA`, `LAMBDA`, `B`     | The channel: threshold, square law, its slope, doping tail  |
| `IS`                             | The two gate junctions' current                             |
| `RD`, `RS`                       | The drain and source resistances                            |
| `CGS`, `CGD`, `PB`, `FC`         | The two gate junctions' depletion charges                   |
| `TCV`, `VTOTC`, `BEX`, `BETATCE` | The threshold's and the transconductance's temperature laws |
| `EG`, `XTI`, `TNOM`              | The junctions' temperature law, and where the card was read |

`pChannel` chooses the type. `VTO` is negative for a device that conducts
at zero gate voltage, of either type. `VTOTC`, `BETATCE` and `XTI` are
optional values: `VTOTC` given stands in place of `TCV` (a rise of the
threshold per kelvin where `TCV` is a fall), `BETATCE` given stands in
place of `BEX` (`BETA` times 1.01 to the power `BETATCE` times the kelvins
from `TNOM`), and `XTI` multiplies `IS` by `(T / TNOM)^XTI` only when
given. `FC` above 0.95 is taken as 0.95.

`JfetSpiceInstance` gives the area (`AREA`, default 1) and the device
temperature (default 300.15 K). `BETA`, `IS`, `CGS`, `CGD` and the inverses
of `RD` and `RS` scale with the area.

```cpp
#include "src/sim/electronics/devices/nonlinear/inc/JfetSpice.hpp"

using namespace sim::electronics::devices::nonlinear;

JfetSpiceModel card;
card.vto = -1.4;
card.beta = 1.3e-3;
card.lambda = 4e-3;
card.rd = 12.0;
card.rs = 9.0;
card.cgs = 4e-12;
card.cgd = 2e-12;

JfetSpiceDevice device;
if (!JfetSpice::prepare(card, {.area = 1.0, .temp = 300.15}, device)) {
  // the card or the instance is refused
}

// At a Newton iterate, from the nets' voltages (times device.sign):
const JfetSpiceVoltages V = JfetSpice::limit(vgsProposed, vgdProposed, vgsPrevious, vgdPrevious, device);
const JfetSpicePoint AT = JfetSpice::evaluate(V.vgs, V.vgd, device);
JfetSpice::stamp(mna, nets, V.vgs, V.vgd, AT, device);

// In time: the charges and their capacitances at the same voltages.
const JfetSpiceCharge Q = JfetSpice::charge(V.vgs, V.vgd, device);
```

| Function     | What it returns                                                                       |
| ------------ | ------------------------------------------------------------------------------------- |
| `prepare()`  | Whether the card and instance are a transistor; fills a `JfetSpiceDevice`             |
| `evaluate()` | The channel current, the two gate junction currents, and `gm`, `gds`, `ggs`, `ggd`    |
| `charge()`   | The two gate junctions' charges and their capacitances                                |
| `limit()`    | The two gate junction voltages to evaluate at, and whether either is not the proposal |
| `stamp()`    | Nothing: stamps the resistances and the linearized currents into a dense system       |

**The voltages.** `vgs` and `vgd` are the gate above the inner source and
the inner drain, times the device's sign (`device.sign`, +1 for an
N-channel device and -1 for a P-channel one), so the same equations serve
both types. The currents are in that sense too; `stamp()` applies the sign.

**The channel.** With `vds = vgs - vgd`, `vgst = vgs - VTO` and
`bFac = (1 - B) / (PB - VTO)`, the current from the inner drain to the
inner source is nothing at `vgst <= 0`,
`BETA (1 + LAMBDA vds) vgst^2 (B + bFac vgst)` while `vgst < vds`, and
`BETA (1 + LAMBDA vds) vds (vds (bFac vds - B) + vgst (2 B + 3 bFac (vgst - vds)))`
otherwise, which at `B` = 1 is the plain square law
`BETA (1 + LAMBDA vds) vds (2 vgst - vds)`. With the drain below the source
the two ends of the channel change places. `gm` is the current's slope by
`vgs` at a fixed `vds` and `gds` its slope by `vds` at a fixed `vgs`, either
way round. `bFac` is of the card's own `PB` and `VTO` at any temperature.

**The gate junctions.** Each carries `IS (exp(v / vt) - 1)` down to -3 vt
and `-IS (1 + (3 vt / (e v))^3)` below, and `evaluate()` adds `gmin` across
each, 1e-12 S unless the caller gives another. The drain current of the
device is the channel's less the gate-drain junction's, and the gate
current the two junctions' sum.

**The resistances are nets.** With `RD` or `RS` above zero the channel and
the junctions are on a net of the device's own on that side, and `stamp()`
puts the resistance between the terminal and that net: the caller allots
the nets (`JfetSpiceNets`) and reads the junction voltages across them.
Where a resistance is zero, pass the terminal's net as the inner one.

**The charges.** Each gate junction stores the depletion charge of a
junction graded at one half, `2 PB C (1 - sqrt(1 - v / PB))`, continued
along a straight capacitance above `FC` times `PB`. The power is taken as
a square root, as ngspice takes it. `charge()` returns each charge and its
capacitance: integrating them over a time step is the caller's.

**Limiting.** `limit()` limits each junction's step as SPICE limits a
junction's (`Junction::limitStep`) and then as it limits a gate's about the
threshold (`MosfetLevel1::fetlim`). Its flag is set when either voltage is
not the proposal, by either rule.

**Temperature.** `VTO`, `BETA`, `IS`, `PB` and the capacitances move from
`TNOM` to the device temperature as SPICE moves them, and vt with it.

**The card as text.** `spiceTypeWord(card)` and `spiceCardText(card)`
(`JfetSpiceCard.hpp`) are the type word and the parameter list of a
`.model` line, naming every parameter that is off its default and each
optional one that is given, for running the same card in an external
simulator. `spiceCardText()` builds a string and is not for a real-time
path.

**Not modelled.** Noise (`KF`, `AF`, `NLEV`, `GDSNOI`). The instance's
parallel multiplier `M`: an area is that many devices side by side.
ngspice's second JFET device, which a card chooses with `LEVEL=2`:
`JfetSpice` is the device of a card without a level or with `LEVEL=1`, and
`JfetLevel2` above is not the `LEVEL=2` device either.

**Checked against ngspice 42.** `JfetSpiceVerification_dTest.cpp` (in
`algorithms/spice/ngspice/dtst`) makes seventeen runs over 28 biases of the
gate and the drain each, cut off, saturated and linear with the drain to
either side of the source, a gate junction forward, and both far in
reverse: the default card, a small-signal transistor with every part of
the model with and without its resistances, the same as a P-channel
device, `B` at 0, 0.35, 1 and 1.6, -40, 85 and 125 C by `TCV`, `BEX` and
`EG`, -40 and 85 C by `VTOTC`, `BETATCE` and `XTI`, a `TNOM` of 50 C, `FC`
at 0.99 and at zero, and an area of three. At each bias the drain, gate and
gate-drain currents and `gm`, `gds`, `ggs` and `ggd` from an operating
point, and the two charges from the end of a run in time, are compared at
the junction voltages ngspice holds the device at. All agree to 1e-9 of the
value, with 1e-22 (A, S or C) besides. The largest differences measured,
relative to the value: currents 4.4e-13, conductances 7.5e-13, charges
4.3e-16. The first two are at a gate a millivolt from the threshold, where
the last bit of the gate's voltage is that much of what is above it.

Not compared: `limit()`, which ngspice does not report and the unit tests
hold to the two rules it is made of; the capacitances, which ngspice does
not report for this device and the unit tests hold to the charges' own
differences; a gate at the threshold itself, where the transconductance is
the last bit of the gate's voltage and the two differ by that bit; and any
voltage that takes an exponent above 80.

**Where it differs from ngspice's device.**

- Above an exponent of 80 (2.07 V across a gate junction at 27 C) an
  exponential is continued along its tangent, where ngspice evaluates the
  exponential itself.
- `prepare()` refuses a card or an instance that ngspice's device takes: a
  temperature not above zero; `BETA`, `IS`, `PB` or the area not above
  zero; a negative `LAMBDA`, `B`, `RD`, `RS`, `CGS` or `CGD`; `FC` outside
  [0, 1); `PB` equal to `VTO`; and a value that is not a number. What
  ngspice computes from those was not compared.
- ngspice warns when it holds `FC` to its limit. `prepare()` makes the same
  choice and reports nothing.

### MOSFET family

**Headers:** `MosfetBinarySwitch.hpp`, `MosfetLevel1.hpp`, `MosfetLevel2.hpp`,
`MosfetLevel3.hpp`, `MosfetOperatingPoint.hpp`, `MosfetBsim3.hpp`,
`MosfetLevel2Model.hpp`, `MosfetLevel3Model.hpp`, `MosfetBsim3Model.hpp`,
`MosfetChargeModel.hpp`, `MosfetCharge.hpp`, `MosfetBsim3Charge.hpp`,
`MosfetSpiceCard.hpp`

| Model                | Captures                                                             | When to use                           |
| -------------------- | -------------------------------------------------------------------- | ------------------------------------- |
| `MosfetBinarySwitch` | ON / OFF resistor only                                               | Fastest digital simulation            |
| `MosfetLevel1`       | Shichman-Hodges 3-region                                             | Default analog model                  |
| `MosfetLevel2`       | SPICE level 2: bulk charge, short and narrow channel, weak inversion | A SPICE `LEVEL=2` card as it stands   |
| `MosfetLevel3`       | SPICE level 3: semi-empirical short-channel model, static feedback   | A SPICE `LEVEL=3` card as it stands   |
| `MosfetBsim3`        | BSIM3v3.3: smooth from weak inversion to saturation, submicron       | A BSIM3v3 `LEVEL=8` card as it stands |

Each header says what the model computes.

`MosfetLevel1`'s expressions hold for `Vds >= 0`. `stampNmos()` and
`stampPmos()` exchange the ends of a device biased the other way; `current()`,
`stampValues()`, `transconductance()`, `outputConductance()`, `region()` and
`stamp()` leave that to the caller.

`MosfetBinarySwitch` provides `resistance`, `isOn` and `stamp`.
`MosfetLevel1` provides `current`, `transconductance`, `outputConductance`,
`stampValues` and the `stamp` entry points, which write the linearized stamp
into a dense `MnaSystem`. `MosfetLevel2`, `MosfetLevel3` and `MosfetBsim3`
share one shape, described below: a card, `prepare()`, `evaluate()` and
`stamp()`. `MosfetLevel1BatchCuda.cuh` exposes a CUDA batch evaluator for
large device arrays.

#### MosfetLevel2

SPICE's level 2 MOSFET: the static currents of the channel and of the two
bulk junctions, with their derivatives, from a `.model` card of `LEVEL=2` by
its own parameter names and units. Parameters extracted for a SPICE
`LEVEL=2` device carry over as they are.

```cpp
MosfetLevel2Model card;            // the .model card
card.vto = 0.8;                    // given: VTO, KP, GAMMA, PHI ...
card.tox = 40e-9;                  // ... or derived from TOX, NSUB, NSS, TPG, U0
card.nsub = 2e16;

MosfetLevel2Device device;         // one transistor of that card, prepared once
if (!MosfetLevel2::prepare(card, {.w = 10e-6, .l = 2e-6}, device)) {
  // the card and geometry are not a device: nothing was written
}

// Each Newton iteration: the operating point at the terminal voltages, then its stamp.
const auto AT = MosfetLevel2::evaluate(vd, vg, vs, vb, device);
MosfetLevel2::stamp(mna, drain, gate, source, bulk, vd, vg, vs, vb, AT);
```

`prepare()` does everything that does not depend on the terminal voltages:
the parameters a card leaves out, their change with temperature and the
geometry. It refuses a card, geometry or temperature that is not a device
and leaves the device untouched:

- `TOX`, `W`, `M` or the channel length `L - 2 LD` not positive, `PHI` not
  positive, `NSUB` given at or below the intrinsic concentration;
- the device temperature or `TNOM` not a finite number of kelvins above
  zero;
- `PHI` or `PB` not positive at the device temperature (the model takes the
  root of both, and both fall as the device heats: a `PHI` of 0.65 V is
  0.32 V at 450 K and below zero at 600 K);
- any quantity the prepared device keeps not a finite number: `KP` at the
  device temperature, each junction's saturation current as the device
  takes it (`IS`, or `JS` times the junction's area where `JS` and both areas
  are given) at the device temperature and times `M`, a card value the
  device keeps as it is, such as `VMAX`, or a product of card values past
  the range of a `double`. A card value the device does not take is not
  examined: `JS` where an area is zero, `IS` where `JS` and both areas are
  given.

The temperature laws are SPICE's, fitted to silicon around room temperature;
a device far from it is taken as long as those quantities exist. `evaluate()`
takes the four terminal voltages of an N- or P-channel device, with either
channel end acting as the drain. `channel()` is the channel alone, for
`vds >= 0` in the N-channel frame.

What the card's parameters do:

| Parameters                        | Effect                                                                             |
| --------------------------------- | ---------------------------------------------------------------------------------- |
| `VTO`, `KP`, `GAMMA`, `PHI`       | Threshold, gain, body factor, surface potential; derived when left out             |
| `TOX`, `NSUB`, `NSS`, `TPG`, `UO` | The process parameters the four above are derived from                             |
| `LAMBDA`                          | Channel-length modulation; computed from `NSUB` when zero                          |
| `XJ`, `LD`                        | Short channel: threshold moved by the junction depletion widths; channel shortened |
| `DELTA`                           | Narrow channel: threshold raised with falling width                                |
| `UCRIT`, `UEXP`                   | Mobility falling with the gate's drive                                             |
| `VMAX`, `NEFF`                    | Saturation voltage set by the carriers' limiting velocity                          |
| `NFS`                             | Weak inversion: current below the turn-on voltage                                  |
| `IS`, `JS`, `PB`                  | The bulk junctions                                                                 |
| `TNOM`, and the instance's `temp` | Temperature the card was extracted at, and the device's own                        |

`evaluate()` is the static device. The charge it stores is beside it, in
the prepared device's `charge` (see "Charge storage of levels 2 and 3"
below). Not in the model: the series resistances `RD`, `RS` and `RSH`, and
noise. A circuit that needs them adds resistors around the device. The
model limits no voltage step: a solver applies its own drain and junction
limiting between iterations, as `MosfetLevel1::limvds()` does for a drain.

**Checked against ngspice 42.** `MosfetLevel2Verification_dTest.cpp` (in
`algorithms/spice/ngspice/dtst`) runs 17 cards over a grid of 320 biases
each, 5,440 operating points, with ngspice's convergence tolerances
tightened (`reltol=1e-12 abstol=1e-20 vntol=1e-14`). The cards cover the
electrical and the process parameters, each effect alone, the effects
together, a channel shortened past the punch-through width, both channel
types and three temperatures (-40, 27 and 85 C). The
grid crosses body bias from -3 V to 0.3 V, gate voltage from 0 to 5 V and
drain voltage from -2 to 5 V. At every point the drain current, `gm`, `gds`,
`gmbs`, the turn-on and saturation voltages and both junction currents agree
with ngspice's device to 1e-9 of the value and 1e-18 A or S besides (1e-12 V
for the two voltages), which is what the test allows. What is compared is
the result of `evaluate()` as it returns it, at the terminal voltages
ngspice holds the device at. The largest differences measured, relative to
the larger value and to at least 1 pA or 1 pS:

| Cards                          | Drain current | `gm`, `gds`, `gmbs` |
| ------------------------------ | ------------- | ------------------- |
| 14 without a limiting velocity | 7.9e-12       | 7.9e-12             |
| 2 with `VMAX` and `NFS`        | 2.8e-12       | 2.7e-11             |
| 1 with `VMAX` and no `NFS`     | 1.4e-08       | 3.3e-08             |

The last row is on a drain current below 0.1 nA and a `gmbs` below 0.1 nS.
The two models differ there by no more than 1.1e-18 A and S, which is within
the absolute allowance.

ngspice's step limiter takes the drain voltage as `vgs - (vgs - vds)` in
floating point, and for a channel that runs the other way takes the bulk
voltage from that. At 99 of the 320 biases one or both of the voltages it
holds differ from the grid's by that rounding: the drain's alone at 81, the
bulk's alone at 15 and both at 3. A held drain voltage is between 1 and 123
representable values off the grid's (123 at `vgs = 5 V`, `vds = 10 mV`).
There the comparison also holds `evaluate()` at the grid's own voltages, to
the same tolerance, with one exception, at one bias of three cards. At
`vgs = 0.8 V`, `vds = -2 V`, `vbs = 0` the channel runs the other way with
the bulk at its drain end's voltage, and ngspice holds the bulk 2.2e-16 V
above it. The level's body-bias expression at the drain end is one at zero
and below and another above, and `gmbs` differs between the two: by 1.2e-4 to
1.6e-4 of its value on the three cards that combine the short-channel and
narrow-channel effects, and within the tolerance on the others. Every other
quantity is the same on both sides. `evaluate()` at the terminal voltages
themselves gives the value at zero, which is what ngspice reports where it
holds the bulk at the drain end exactly (`vgs = 1.0 V` at the same drain and
bulk voltages). For those three cards the comparison allows `gmbs` at the
grid's own voltages 1e-3 of its value at that one bias; the largest
difference it finds there is 1.6e-4. Every other card, and every other bias
and quantity of those three, is held to the ordinary tolerance.
`MosfetLevel2_uTest.cpp` holds both sides against ngspice's values.

**Behaviour shared with ngspice's device.** The model reproduces these, so
a result here is the result ngspice gives:

- Without `NFS` the current is zero from cut-off up to the turn-on voltage,
  and `gm` and `gmbs` are not zero just below it.
- With `VMAX` and without `NFS` the saturation voltage can come out negative
  below the threshold, and the device then carries current there: 35.7 uA at
  `vgs = 0`, `vds = 2 V` on the comparison's card of `VTO = 0.8 V` and
  `VMAX = 5e4`.
- With `DELTA` the narrow-channel factor is taken against the oxide
  capacitance of all `M` devices together. The threshold of a device with
  `M` above 1 is raised less than that of one device of its width, and it
  carries more than `M` times that device's current. The comparison's card
  with every effect has an `M` of 2.
- `gm`, `gds` and `gmbs` are the level's own expressions, and are the slopes
  of the current only in part of the bias range. Against slopes taken
  numerically at random biases:

  | Where                                                       | Derivative against slope                                           |
  | ----------------------------------------------------------- | ------------------------------------------------------------------ |
  | Strong inversion, reverse body bias, a card with one effect | Equal to 2e-7 relative                                             |
  | The same with the effects combined                          | `gds` off by up to 5%, `gmbs` by 1%                                |
  | Linear region with `VMAX` and a computed `LAMBDA`           | Off by up to half                                                  |
  | Below the turn-on voltage                                   | `gds`, `gmbs`, and with `VMAX` `gm`, off by up to the value itself |
  | Forward body bias                                           | Off by up to the value itself                                      |

  The stamp carries the model's current at each iterate, so a Newton solve
  that converges has converged to the current's own operating point. The
  derivatives decide whether and how fast it does: where they are not the
  current's slopes a solve takes more iterations and may not converge. A
  small-signal result is made of the derivatives as they are.

#### MosfetLevel3

SPICE's level 3 MOSFET, in the same shape as `MosfetLevel2`: a `.model` card
of `LEVEL=3` by its own parameter names and units, prepared once for each
transistor, then evaluated and stamped at each Newton iteration. Parameters
extracted for a SPICE `LEVEL=3` device carry over as they are.

```cpp
MosfetLevel3Model card;
card.vto = 0.8;
card.tox = 20e-9;
card.nsub = 5e16;
card.theta = 0.08;
card.eta = 0.03;

MosfetLevel3Device device;
if (!MosfetLevel3::prepare(card, {.w = 10e-6, .l = 1e-6}, device)) {
  // the card and geometry are not a device: nothing was written
}

const auto AT = MosfetLevel3::evaluate(vd, vg, vs, vb, device);
MosfetLevel3::stamp(mna, drain, gate, source, bulk, vd, vg, vs, vb, AT);
```

Level 3 is semi-empirical. Where level 2 integrates the bulk charge along
the channel, level 3 expands it to first order in the drain voltage and fits
the rest, which makes it the cheaper of the two and the one usually
extracted for channels near a micron. `prepare()` refuses a card or geometry
that is not a device (`TOX`, `M`, the channel length `L - 2 LD + XL` or the
channel width `W - 2 WD + XW` not positive, `PHI` not positive, `NSUB` given
at or below the intrinsic concentration at `TNOM`) and a temperature that is
not one, as level 2 does: the device temperature or `TNOM` not a finite
number of kelvins above zero, `PHI` not positive at the device temperature,
or any quantity the prepared device keeps not a finite number, the
saturation currents being the ones the device takes, as in level 2 (at
4.2 K the intrinsic concentration is zero in a `double`, and a surface
potential derived from `NSUB` is not finite). Both levels evaluate to the same
`MosfetOperatingPoint` and stamp through the same function
(`MosfetOperatingPoint.hpp`).

`stampMosfetOperatingPoint` has two forms. Into a dense `MnaSystem` it
stamps by net. Into an `MnaSystemSparse` it stamps through a
`MosfetEntries`, the twelve matrix entries `declareMosfetEntries` declares
once for a device's four nets, with one indexed add per term and no sorting
at assembly. Both carry the same currents, and both hold with terminals on
one net or on ground. A branch whose two ends are one net carries nothing,
and a term controlled by the voltage between two terminals on one net is
zero: the channel with the drain on the source, what the gate or the bulk
controls from the acting source's net, the substrate current with the bulk
on the acting drain, a junction or a capacitance between tied terminals.
None of these is written, so a device adds to an entry what it carries and
never two values that only cancel, which beside a small entry would leave
the rounding of the large ones. `declareMosfetEntries` records the ties
(`MosfetEntries::ties`, a `MosfetTies`), and a device on four nets of its
own stamps by the path compiled without them.

A `MosfetFoldedStamp` is everything one device adds to a sparse system at
an iterate, summed: a value for each of the sixteen entries of its four
rows and a current into each of its four nets. `stampMosfetOperatingPoint`,
`stampMosfetCharge` and `stampMosfetBsim3Charge` each have a form that adds
to one in place of a system, given the device's ties so that the same terms
are left out, and `stampMosfetFolded()` adds the sums to a system through
the device's declared entries. A device whose linearization
and charge step hold over several iterates is summed once and added at
each, twenty adds an iterate. The system solves to the same voltages
either way, to rounding: the sums are the same terms added in another
order.

**Charge storage of levels 2 and 3.** The two levels store charge the same
way (`MosfetCharge.hpp`), from the part of the card they share
(`MosfetChargeModel`, the card's `charge`):

| Card or instance                            | What it gives                                                               |
| ------------------------------------------- | --------------------------------------------------------------------------- |
| `TOX`, and the channel's area               | The oxide capacitance, divided between source, drain and bulk by state      |
| `CGSO`, `CGDO` (F/m of width)               | Fixed gate-source and gate-drain overlap capacitances                       |
| `CGBO` (F/m of length)                      | Fixed gate-bulk overlap capacitance                                         |
| `CBD`, `CBS` (F)                            | A bulk junction's bottom capacitance at zero bias, when given               |
| `CJ` (F/m^2) with the instance's `ad`, `as` | That capacitance from the junction's area, when `CBD` or `CBS` is not given |
| `CJSW` (F/m) with the instance's `pd`, `ps` | The junction's sidewall capacitance at zero bias                            |
| `MJ`, `MJSW`, `PB`, `FC`                    | How a junction's capacitance falls in reverse and continues forward         |

`prepare()` of either level fills the device's `charge` (a
`MosfetChargeDevice`) and refuses a card whose capacitances, areas or
perimeters are negative or not finite, or come to a capacitance that is not
finite at the device's size, and, where a junction has a capacitance, an
`MJ`, `MJSW` or `FC` outside 0 to 1 or a junction potential that is not
positive. At one bias:

- `gateCapacitancesAt(at, vd, vg, vs, phi, oxide)` is Meyer's model: the
  oxide capacitance to the bulk while the device is off, two thirds of it to
  the source while it is saturated, divided between the ends while it
  conducts from end to end, with straight passages between. It reads the
  turn-on and saturation voltages of the operating point `at`, so it costs
  no evaluation of its own.
- `depletionCharge(v, junction, charge)` is a junction's charge and its
  capacitance, the charge's slope: `C0 (1 - v / PB)^-M` for the bottom and
  the sidewall up to `FC PB`, and the straight line that leaves that law
  there above it.

Over a step in time, `mosfetChargeStep()` gives the five capacitances'
currents from a `MosfetChargeState` (what the device stored at the step's
start, `mosfetChargeStateAt()` of the voltages there), and
`stampMosfetCharge()` stamps them through the device's `MosfetEntries` and
the four entries of its gate row (`declareMosfetGateEntries`). A gate
capacitance over a step is the overlap and the mean of Meyer's at the
step's two ends, as SPICE takes it, and a junction's current is the
linearization of its charge.

That step is backward Euler's: the charge the step moves, divided by the
step. A `MosfetChargeRule` says how another integration turns charges into
currents. With dq the charge the step moves through a capacitance, dq1 the
charge the step before moved and i1 the current at the step's start, the
current at the end is `now dq - before dq1 - current i1`:

| Integration, step h    | `now` | `before` | `current` |
| ---------------------- | ----- | -------- | --------- |
| Backward Euler         | 1/h   | 0        | 0         |
| Trapezoidal            | 2/h   | 0        | 1         |
| Gear 2, weights a0, a2 | a0/h  | a2/h     | 0         |

A `MosfetChargeCarried` is what a solved step leaves for such a rule: the
charge it moved through each capacitance and the current through each at
its end, nothing of either at rest. `mosfetChargeHistory()` makes of it
the part of the next step's currents that the step's start decides,
`-(before dq1 + current i1)`, one value for every Newton iterate of the
step; `mosfetChargeStep()` with a weight and that history is the step by
the rule, and `mosfetChargeCarryOn()` takes the state and what is carried
on to the end of a solved step. BSIM3 has a charge model of its own, which
`MosfetBsim3::stored()` gives, and a step of its own by the same rules
([below](#mosfetbsim3)).

**The junctions and overlaps, checked against ngspice 42.**
`MosfetChargeVerification_dTest.cpp` (in `algorithms/spice/ngspice/dtst`)
holds a device off and moves one channel end through a megohm, 3 V into
reverse and then 0.55 V forward, where it comes to rest past `FC PB`. What
the end does in time is set by its junction's charge and its overlap. The
same equation integrated with `depletionCharge()` of the prepared device
stays within 0.001 mV of ngspice's waveform over 1.5 us, at either end, for
each level and each of five cases: junctions by area and perimeter at 27 C
and at 85 C, a card measured at 50 C on a device at -20 C, bottoms given as
`CBD` and `CBS` with an `FC` of 0.3, and a P-channel device at 85 C. Every
device there has an `M` of 2. The test requires 0.01 mV.

A card is plain data in a header of its own (`MosfetLevel2Model.hpp`,
`MosfetLevel3Model.hpp`, `MosfetBsim3Model.hpp`), which the model's header
includes, so code that holds or passes cards does not compile the model.
Cards compare with `==`, parameter by parameter. `spiceCardText(card)`
(`MosfetSpiceCard.hpp`) gives a card as the parameter list of a SPICE
`.model` line, for running the same card in an external simulator: the level
(`LEVEL=2`, `LEVEL=3`, or `LEVEL=8 VERSION=3.3.0` for BSIM3), then every
parameter that is not at its default, numbers with the fewest digits that
read back as the same value and `TNOM` in degrees Celsius. The polarity is
the `NMOS` or `PMOS` before the list on the line. The comparison with ngspice
described below runs every card through it.

What the card's parameters do:

| Parameters                        | Effect                                                                       |
| --------------------------------- | ---------------------------------------------------------------------------- |
| `VTO`, `KP`, `GAMMA`, `PHI`       | Threshold, gain, body factor, surface potential; derived when left out       |
| `TOX`, `NSUB`, `NSS`, `TPG`, `UO` | The process parameters the four above are derived from                       |
| `DELVTO`                          | Added to the threshold                                                       |
| `XJ`, `LD`                        | Short channel: the body factor reduced by the junctions' share of the charge |
| `XL`, `WD`, `XW`                  | Channel length `L - 2 LD + XL` and width `W - 2 WD + XW`                     |
| `DELTA`                           | Narrow channel: threshold raised with falling width                          |
| `ETA`                             | Static feedback: threshold lowered in proportion to the drain voltage        |
| `THETA`                           | Mobility falling with the gate's drive                                       |
| `VMAX`                            | Saturation voltage and current set by the carriers' limiting velocity        |
| `KAPPA`                           | Channel-length modulation; default 0.2                                       |
| `NFS`                             | Weak inversion: current below the turn-on voltage                            |
| `IS`, `JS`, `PB`                  | The bulk junctions                                                           |
| `TNOM`, and the instance's `temp` | Temperature the card was extracted at, and the device's own                  |

Not in the model, as for level 2: the series resistances `RD`, `RS` and
`RSH`, noise, and voltage-step limiting. The charge it stores is level 2's.

**Checked against ngspice 42.** `MosfetLevel3Verification_dTest.cpp` runs 20
cards over the same grid of 320 biases, 6,400 operating points, with the
same tightened tolerances. The cards cover the electrical and the process
parameters, each effect alone, the effects together, a channel shortened
past half its length, both channel types and three temperatures. At every
point the drain current, `gm`, `gds`, `gmbs`, the turn-on and saturation
voltages and both junction currents agree with ngspice's device to 1e-9 of
the value and 1e-18 A or S besides (1e-12 V for the two voltages), which is
what the test allows: of `evaluate()` as it returns it, at the terminal
voltages ngspice holds the device at and, at the 99 biases where one or
both of those differ from the grid's, at the grid's own as well, with no
bias excepted. The largest differences measured, relative to the larger
value and to at least 1 pA, 1 pS or 1 mV:

| Quantity                        | Largest difference |
| ------------------------------- | ------------------ |
| Drain current                   | 5.3e-14            |
| `gm`, `gds`, `gmbs`             | 6.5e-12            |
| Turn-on and saturation voltages | 2.7e-14            |
| Junction currents               | 1.3e-13            |

**Behaviour shared with ngspice's device.** The model reproduces these, so
a result here is the result ngspice gives:

- The short-channel factor (`XJ`) and the channel-length modulation
  (`KAPPA`) are both built on the depletion width that `NSUB` gives. A card
  without `NSUB` has neither, whatever its `XJ` and `KAPPA`.
- A bulk junction more than three thermal voltages in reverse does not
  carry the diode's exponential but a cubic in the reciprocal of its
  voltage, which meets the exponential there in value and slope and tends to
  the saturation current.
- `gm`, `gds` and `gmbs` are the level's own expressions, and are the slopes
  of the current only on part of the cards. Against slopes taken numerically
  over a grid of biases:

  | Where                                                       | Derivative against slope                                                           |
  | ----------------------------------------------------------- | ---------------------------------------------------------------------------------- |
  | No channel-length modulation and no `VMAX`, any region      | Equal to 3e-9 relative                                                             |
  | Channel-length modulation on (`NSUB`, and `KAPPA` not zero) | `gds` equal; `gm`, `gmbs` off by up to 1%, 5% with the short-channel effects on    |
  | Saturation with `VMAX`                                      | `gm`, `gmbs` off by up to 8%; with every effect on, `gm` 14%, `gmbs` 12%, `gds` 5% |
  | Forward body bias with `DELTA`                              | `gmbs` off by up to 31%, 60% with the effects combined                             |

#### MosfetBsim3

BSIM3v3.3: the channel current, the substrate current of impact ionization
and the currents of the two bulk junctions, with their derivatives, and the
charge the device stores with its capacitances, from a `.model` card of
`LEVEL=8 VERSION=3.3.0` by its own parameter names and units. Parameters
extracted for a BSIM3v3 device carry over as they are. The shape is that of
the two levels: a card, prepared once for each transistor, then evaluated
and stamped at each Newton iteration.

```cpp
MosfetBsim3Model card;
card.tox = 4.1e-9;
card.vth0.value = 0.37;              // left out, VTH0 is derived from VFB
card.k1.value = 0.59;                // left out, K1 and K2 come from the doping profile
card.k2.value = 0.0032;
card.u0.value = 262.0;
card.rdsw = {150.0};
card.eta0 = {0.003, 1.0e-4, 0.0, 0.0};   // ETA0 with its LETA0, WETA0, PETA0

MosfetBsim3Device device;
if (!MosfetBsim3::prepare(card, {.w = 1e-6, .l = 0.18e-6}, device)) {
  // the card and geometry are not a device: nothing was written
}

const auto AT = MosfetBsim3::evaluate(vd, vg, vs, vb, device);
MosfetBsim3::stamp(mna, drain, gate, source, bulk, vd, vg, vs, vb, AT);
```

Where levels 1 to 3 join regions of operation at corners, BSIM3 is one
expression from weak inversion to strong and from the linear region to
saturation, smooth in every terminal voltage. A parameter that BSIM3 scales
with the channel's size is a value with the card's three coefficients of
`1/Leff`, `1/Weff` and `1/(Leff Weff)`; a parameter whose default depends on
the rest of the card is optional. `prepare()` applies the size offsets and
the coefficients, moves the parameters from `TNOM` to the device's
temperature and derives what the card leaves out. `evaluate()` returns the
same `MosfetOperatingPoint` as the levels, with the substrate current and
its three derivatives filled in, and `stamp()` adds that current from the
channel's drain end to the bulk.

What does not depend on the gate and drain voltages is computed once for a
body bias: `MosfetBsim3::body(vbs, device)` gives that state and
`channel(vgs, vds, state, device)` evaluates from it. A device whose bulk
is at its source's voltage uses the state `prepare()` stored and skips that
part of the work.

**Stored charge.** `stored()` gives the charge on the gate, bulk and drain
terminals at a set of terminal voltages, the source holding minus their sum,
and each one's capacitance with the gate, drain and source voltages:

```cpp
const auto STORED = MosfetBsim3::stored(vd, vg, vs, vb, device);
// STORED.gate, STORED.bulk, STORED.drain           charge on each terminal (C)
// STORED.cgg, .cgd, .cgs, .cbg, ... .cds           d charge / d voltage (F)
// STORED.capbd, STORED.capbs                       the two junctions' capacitances (F)
```

Three parts make it up. The channel's charge is BSIM3's charge-thickness
form, `CAPMOD=3`, the model's default: the inversion charge sits at a finite
depth below the oxide, the surface potential rises with the gate drive, and
accumulation, depletion and inversion are joined smoothly. `XPART` divides
the channel's charge between drain and source in saturation, 40/60, 50/50 or
0/100. Each gate overlap has a part over a lightly doped region that a
negative gate-to-diffusion voltage depletes. Each bulk junction stores the
depletion charge of its bottom, its sidewall and its sidewall along the
gate, each with a built-in potential and grading of its own.

The values are those of the `M` devices together, in the frame of an
N-channel device: a P-channel device stores what the N-channel one does
with every voltage reversed. `STORED.channel` is one device's channel part
between its acting ends, the nine capacitances ngspice reports for a device.

**That charge over a step in time** (`MosfetBsim3Charge.hpp`). The model
gives charge on terminals, so a step has three currents, into the gate, the
bulk and the drain, with the source returning their sum:

```cpp
// What the device stored at the last solved time, and what that step carried on.
MosfetBsim3ChargeState last{vd0, vg0, vs0, vb0, MosfetBsim3::stored(vd0, vg0, vs0, vb0, device)};
MosfetBsim3ChargeCarried carried;                       // nothing of either at rest

const MosfetChargeRule RULE = ...;                      // the integration's weights for this step
const auto HISTORY = mosfetBsim3ChargeHistory(carried, RULE);
// Every Newton iterate of the step, at its voltages:
const auto NOW = MosfetBsim3::stored(vd, vg, vs, vb, device);
const auto STEP = mosfetBsim3ChargeStep(last.stored, NOW, vd, vg, vs, vb, device.sign,
                                        RULE.now, HISTORY);
stampMosfetBsim3Charge(mna, entries, gateEntries, drain, gate, source, bulk, STEP);
// When the step is solved, at its end's voltages:
mosfetBsim3ChargeCarryOn(last, carried, NOW, vd, vg, vs, vb, device.sign, RULE.now, HISTORY);
```

A terminal's current at the step's end is `sign (now (q - q0)) + history`,
with q0 the charge at the step's start and the history
`-(before dq1 + current i1)` of the rule's table above, taken for a terminal
in place of a capacitance. `mosfetBsim3ChargeStep()` gives that current
linear in the four terminal voltages: its slopes are the model's
capacitances at the rule's weight, the one with the bulk voltage minus the
sum of the other three, since the charge depends on voltage differences
alone. `stampMosfetBsim3Charge()` writes the three rows and the source's,
which is minus their sum, through the device's `MosfetEntries` and the four
entries of its gate row.

A device with terminals on one net is stamped by nets: the rows of the
terminals on a net are summed, then their columns, and each sum is added
once. The row of the net the source is on is taken as minus the rows of the
terminals off it, and the column of the net the bulk is on as minus the
columns of the terminals off it, which is what the two sums are by the
step's own definition. So no value is added to an entry only to be taken
away again: a current between two terminals on one net adds nothing, and a
device with all four on one net adds nothing at all. The stamp relies on a
step's slope with the bulk voltage being minus its other three, as
`mosfetBsim3ChargeStep()` makes it. A device with its bulk on its source and
its drain and gate on nets of their own has a body of its own, nine values
and two currents written out; any other device with terminals on one net
takes the general one.

A step solved with currents linear from one evaluation, without a new one
at the voltages it arrived at, has moved the charges along that evaluation's
line there, not the model's own. `mosfetBsim3StoredAlong()` gives them, and
taking them for what the device stores at the step's end keeps every
coulomb the step moved:

```cpp
// KEPT = MosfetBsim3::stored() at (vdK, vgK, vsK, vbK); the step arrived at (vd, vg, vs, vb).
const MosfetBsim3Stored END =
    mosfetBsim3StoredAlong(KEPT, vdK, vgK, vsK, vbK, vd, vg, vs, vb, device.sign);
mosfetBsim3ChargeCarryOn(last, carried, END, vd, vg, vs, vb, device.sign, RULE.now, HISTORY);
```

The linear form follows the charges where the capacitances are their
slopes. Past the charge's saturation voltage the model's capacitances with
the bulk voltage, and so with the source's, are not (the comparison with
ngspice below gives by how much), and a Newton iterate's slopes there are
off by as much. The solved step's currents are the charges' own either way.

What the card's parameters do:

| Parameters                                                            | Effect                                                                              |
| --------------------------------------------------------------------- | ----------------------------------------------------------------------------------- |
| `TOX`, `TOXM`, `XJ`, `NCH`, `NSUB`, `XT`, `VBM`, `VBX`, `GAMMA1/2`    | The process; the body coefficients are derived from the doping profile              |
| `VTH0` or `VFB`, `K1`, `K2`                                           | Threshold at no body bias and its rise with the body bias                           |
| `NLX`, `K3`, `K3B`, `W0`                                              | Threshold raised by lateral doping and in a narrow channel                          |
| `DVT0`, `DVT1`, `DVT2`, `DVT0W`, `DVT1W`, `DVT2W`                     | Threshold falling in a short channel, and in one that is narrow as well             |
| `ETA0`, `ETAB`, `DSUB`                                                | Threshold lowered in proportion to the drain voltage                                |
| `VOFF`, `NFACTOR`, `CDSC`, `CDSCB`, `CDSCD`, `CIT`                    | Subthreshold current and its slope                                                  |
| `NGATE`                                                               | Gate voltage lost across a depleted polysilicon gate                                |
| `MOBMOD`, `U0`, `UA`, `UB`, `UC`                                      | Mobility and its fall with the vertical field, in one of three forms                |
| `VSAT`, `A0`, `AGS`, `B0`, `B1`, `KETA`, `A1`, `A2`, `DELTA`          | Velocity saturation, the bulk charge, and the join of linear and saturation         |
| `RDSW`, `PRWG`, `PRWB`, `WR`                                          | Source and drain resistance inside the current's expression                         |
| `LINT`, `WINT`, `XL`, `XW`, `LL`, `LW`, `LWL`, `WL`, `WW`, `WWL`...   | Channel length and width from the drawn size                                        |
| `DWG`, `DWB`                                                          | Channel width narrowing with the gate drive and the body bias                       |
| `PCLM`, `PDIBLC1`, `PDIBLC2`, `PDIBLCB`, `DROUT`, `PVAG`              | Output resistance: channel-length modulation and the drain's hold on the barrier    |
| `PSCBE1`, `PSCBE2`                                                    | Output resistance lowered by the substrate current's effect on the body             |
| `ALPHA0`, `ALPHA1`, `BETA0`                                           | Substrate current of impact ionization                                              |
| `KT1`, `KT1L`, `KT2`, `UTE`, `UA1`, `UB1`, `UC1`, `AT`, `PRT`, `TNOM` | Change of threshold, mobility, velocity and resistance with temperature             |
| `JS`, `JSW`, `NJ`, `XTI`, `IJTH`, and the instance's areas            | The bulk junctions                                                                  |
| `CAPMOD`, `XPART`, `NOFF`, `VOFFCV`, `ACDE`, `MOIN`, `CLC`, `CLE`     | The channel's charge: its division between the ends, turn-on, depth and bulk charge |
| `DLC`, `DWC`, `LLC`, `LWC`, `LWLC`, `WLC`, `WWC`, `WWLC`              | Length and width of the charge from the drawn size                                  |
| `CGSO`, `CGDO`, `CGBO`, `CF`, `CGSL`, `CGDL`, `CKAPPA`                | Gate overlaps, the fringe, and the overlaps' part over a lightly doped region       |
| `CJ`, `MJ`, `PB`, `CJSW`, `MJSW`, `PBSW`, `CJSWG`, `MJSWG`, `PBSWG`   | Junction capacitance: bottom, sidewall and the sidewall along the gate              |
| `TCJ`, `TCJSW`, `TCJSWG`, `TPB`, `TPBSW`, `TPBSWG`                    | Change of the junction capacitances and built-in potentials with temperature        |
| `BINUNIT`, and `LX`, `WX`, `PX` of each parameter `X` above           | Scaling of a parameter with the channel's size                                      |
| The instance's `M`, `DELVTO`, `MULU0`                                 | Devices in parallel; one transistor's threshold shift and mobility multiplier       |

Not in the model: the capacitance forms `CAPMOD` 0, 1 and 2 (the card
carries `VFBCV`, which only `CAPMOD=0` reads), the non-quasi-static model,
noise, the sheet resistance `RSH` with its two internal nodes, the area
calculation methods other than `ACM=0`, the parameter clamps of
`PARAMCHK=1`, the choice of a card among several by `LMIN`, `LMAX`, `WMIN`
and `WMAX`, and voltage-step limiting.

**Checked against ngspice 42.** `MosfetBsim3Verification_dTest.cpp` runs 51
cards over the levels' grid of 320 biases, 16,320 operating points, with the
same tightened tolerances. The cards cover the defaults, a 0.18 um card with
every part of the model on, both channel types, the three mobility forms,
each way of giving the threshold and body coefficients, size scaling in
both units, the size offsets, five temperatures from -40 to 125 C, the
junctions with and without `IJTH`, each continuation the model applies
where a term leaves its range, and for the charge its three divisions and
none, the overlaps given and derived, its own size offsets, its turn-on and
depth, and the junction capacitances at temperature and at their bounds.
Between them they take every branch of the current's evaluation both ways,
one guard against rounding aside; the unit tests take every branch of the
charge's. The cards' values are made up for that purpose; none is a
process's. At every point the channel current, `gm`, `gds`, `gmbs`, the
threshold and saturation voltages, both junctions' currents and
conductances, the currents into the drain and bulk terminals, the three
terminal charges, the channel's nine capacitances and the two junction
capacitances agree with ngspice's device to 1e-9 of the value, with 1e-18 A
or S, 1e-12 V and 1e-24 C or F besides, which is what the test allows. The
largest differences measured, relative to the larger value and to at least
1 pA, 1 pS, 1 mV, 1e-20 C or 1e-20 F:

| Quantity                                  | Largest difference |
| ----------------------------------------- | ------------------ |
| Channel current                           | 4.5e-14            |
| `gm`, `gds`, `gmbs`                       | 1.4e-10            |
| Threshold and saturation voltages         | 2.2e-14            |
| Junction currents and conductances        | 2.4e-14            |
| Currents into the drain and bulk terminal | 3.7e-13            |
| Stored charges                            | 7.0e-13            |
| Capacitances                              | 5.9e-10            |

The derivatives' figure is one `gmbs` of 1.3e-10 S at a drain current of
12 uA; the next largest is 2.2e-11. The capacitances' is on values under
1e-17 F; relative to at least that it is 1.3e-10.

ngspice does not report the substrate current. The comparison holds it
through the two terminal currents, which contain it: 2,826 of the points, on
37 of the cards, carry more than 1 fA of it. Its three derivatives have no
counterpart in ngspice's output; the unit tests hold them to the slopes of
the substrate current.

**Behaviour shared with ngspice's device.** The model reproduces these, so
a result here is the result ngspice gives:

- The surface potential and the junctions' built-in potential are those of
  `TNOM` at every device temperature; temperature acts through the
  parameters of the table's temperature row and the thermal voltage.
- A junction given neither area nor perimeter has a saturation current of
  1e-14 A. Above the current `IJTH` a junction is the tangent of its
  exponential.
- The six derivatives are the model's own expressions. Against slopes taken
  numerically on 18 cards over a grid of biases, relative to the largest of
  a current's three derivatives:

  | Where             | Derivative against slope                                                                  |
  | ----------------- | ----------------------------------------------------------------------------------------- |
  | Reverse body bias | Equal to 2e-10; 2e-7 on a card built to reach the continuations                           |
  | Forward body bias | `gm`, `gds` equal; `gmbs` and the substrate current's body derivative off by up to 1.1e-4 |

  Under forward body bias the model takes the body bias itself as the
  effective one and keeps the derivative of the join it uses below zero.

- The capacitances are the model's own expressions likewise. Against slopes
  of the stored charges taken numerically on nine cards over a grid of
  biases, relative to the oxide's capacitance `cox W L`:

  | Capacitance with the voltage of      | Against slope                                                           |
  | ------------------------------------ | ----------------------------------------------------------------------- |
  | The gate, the channel's acting drain | Equal to 5e-11                                                          |
  | The bulk, and so the acting source   | Off by up to 1.5e-2; 2.5e-4 with `A0 = 0`, 2.9e-5 with no `KETA` either |

  Past the charge's saturation voltage the model's expression for the drain
  voltage the charge sees leaves a term out of its derivative with the body
  bias, a term in proportion to the bulk charge factor's change with the
  body bias (`A0`, `KETA`). The charges themselves are not affected.
  At a drain voltage of exactly zero the model takes that derivative as
  zero. Under the charge's turn-on the capacitances with the bulk's and the
  acting source's voltage therefore step between a drain voltage of zero and
  the smallest above it: by up to 5.0e-3 of `cox W L` on the default card.

- A junction above no bias stores charge along the straight line its
  capacitance has there, whatever its grading.

**Refused here and not by ngspice.** `prepare()` refuses what ngspice's
device refuses (listed in the header). It refuses besides, where ngspice's
device has no check: `MOBMOD` outside 1 to 3, `M`, `NJ` or `MULU0` not
positive, `PSCBE1` negative with `PSCBE2` positive, a channel doping at
or below the intrinsic concentration, a device temperature or `TNOM` that is
not a finite number of kelvins above zero, and a `CAPMOD` other than 3.

Refused where it is not a finite number is a card value that a selection or
a clamp would turn into a finite setting: `XPART`, which selects how the
channel's charge divides; `CLC` and `CLE`, whose power is one at an exponent
of zero; `VBM`, which bounds the body bias of the threshold's fit; the
junction capacitances and potentials with their temperature coefficients
(`CJ`, `CJSW`, `CJSWG`, `TCJ`, `TCJSW`, `TCJSWG`, `PB`, `PBSW`, `PBSWG`,
`TPB`, `TPBSW`, `TPBSWG`); and `JS` and `JSW` where a junction has an area
or a perimeter. A finite value on either side of such a selection is taken
as the model takes it: a capacitance whose coefficient takes it below zero
is none, a potential is held at 0.01 V, and a negative current density is
none.

Refused last is a device that keeps a quantity that is not a finite number.
The temperature laws leave the range of a double far below where they were
fitted: with `TNOM` and the device both at 15 K the square of the intrinsic
concentration is zero and the built-in potential taken from it is not finite,
so the card is refused, as it is at 4.2 K; at 77 K it is a device. A card
value whose product with a width, a length or an area is not finite is
refused the same way. Three kept quantities are voltages at which something
sets in, and are positive infinity where it never does: the two at which a
junction carries `IJTH`, on a card without `IJTH`, and the drain voltage
past saturation at which the substrate current or its body effect leaves
its floor, on a card with neither. A card value the device does not take is
not examined: `JS` and `JSW` of a junction without an area or a perimeter,
which carries the model's own 1e-14 A, may be any value.

### BJT family

**Headers:** `BjtEbersMoll.hpp`, `BjtSpice.hpp`, `BjtSpiceModel.hpp`,
`BjtSpiceCard.hpp`

| Model          | Description                                     | Parameters                       |
| -------------- | ----------------------------------------------- | -------------------------------- |
| `BjtEbersMoll` | Ebers-Moll in transport form, no charge         | Is, Bf, Br, Vt                   |
| `BjtSpice`     | SPICE's transistor from a `.model NPN/PNP` card | Held to ngspice's device (below) |

#### BjtEbersMoll

```cpp
[[nodiscard]] static double collectorCurrent(double vbe, double vbc, const Params& p) noexcept;
[[nodiscard]] static double baseCurrent     (double vbe, double vbc, const Params& p) noexcept;
[[nodiscard]] static double transconductance(double vbe, double vbc, const Params& p) noexcept;
[[nodiscard]] static double outputConductance(double vbe, double vbc, const Params& p) noexcept;

static void stamp(MnaSystem& mna, NetID collector, NetID base, NetID emitter,
                  double vbe, double vbc, const Params& p);
```

Operating regions (forward / reverse active, saturation, cutoff) emerge
from the Ebers-Moll equations in transport form,
`Ic = Is*(exp(Vbe/Vt) - exp(Vbc/Vt)) - (Is/Br)*(exp(Vbc/Vt) - 1)`, so the
reverse-active region has a current gain of `Br`. The stamp linearizes
around the current (vbe, vbc) operating point for Newton-Raphson.

#### BjtSpice

SPICE's bipolar transistor from a `.model NPN` or `.model PNP` card, at an
area and a temperature. `BjtSpiceModel` carries the card with SPICE's
parameter names, units and defaults:

| Parameters                                             | What they set                                             |
| ------------------------------------------------------ | --------------------------------------------------------- |
| `IS`, `BF`, `NF`, `BR`, `NR`                           | The transport current and the two ideal base currents     |
| `ISE`, `NE`, `ISC`, `NC`                               | The two leakage currents of the base                      |
| `VAF`, `VAR`, `IKF`, `IKR`, `NKF`                      | The base charge: Early voltages and knee currents         |
| `RB`, `IRB`, `RBM`, `RE`, `RC`                         | The three resistances and the base's fall under current   |
| `CJE`, `VJE`, `MJE`, `CJC`, `VJC`, `MJC`, `XCJC`, `FC` | The two depletion charges and the collector's split       |
| `TF`, `XTF`, `VTF`, `ITF`, `TR`                        | The diffusion charges and the forward transit time's rise |
| `XTB`, `EG`, `XTI`, `TNOM`                             | Temperature                                               |

`pnp` chooses the type. `VAF`, `VAR`, `IKF`, `IKR`, `NKF`, `RBM` and `VTF`
are optional values: an Early voltage, a knee current or a `VTF` that is
absent or zero is none, `RBM` defaults to `RB` and `NKF` to a half. A
leakage current above 1e-4 is a multiple of `IS`, the older form of a card.
`MJE` and `MJC` above 0.999, `FC` above 0.9999 and `NKF` above 1 are taken
as those limits.

`BjtSpiceInstance` gives the area (`AREA`, default 1) and the device
temperature (default 300.15 K). `IS`, `ISE`, `ISC`, the knee currents,
`IRB`, `ITF`, the capacitances and the inverses of the resistances scale
with the area.

```cpp
#include "src/sim/electronics/devices/nonlinear/inc/BjtSpice.hpp"

using namespace sim::electronics::devices::nonlinear;

BjtSpiceModel card;
card.is = 1.4e-14;
card.bf = 255.0;
card.vaf = 74.0;
card.ikf = 0.28;
card.rb = 10.0;
card.cje = 2.2e-11;

BjtSpiceDevice device;
if (!BjtSpice::prepare(card, {.area = 1.0, .temp = 300.15}, device)) {
  // the card or the instance is refused
}

// At a Newton iterate, from the nets' voltages (times device.sign):
const BjtSpiceVoltages V = BjtSpice::limit(vbeProposed, vbcProposed, vbePrevious, vbcPrevious, device);
const BjtSpicePoint AT = BjtSpice::evaluate(V.vbe, V.vbc, device);
BjtSpice::stamp(mna, nets, V.vbe, V.vbc, AT, device);

// In time: the charges and their capacitances at the same voltages.
const BjtSpiceCharge Q = BjtSpice::charge(V.vbe, V.vbc, vbx, AT, device);
```

| Function     | What it returns                                                                                                              |
| ------------ | ---------------------------------------------------------------------------------------------------------------------------- |
| `prepare()`  | Whether the card and instance are a transistor; fills a `BjtSpiceDevice`                                                     |
| `evaluate()` | Collector and base current, `gm`, `go`, `gpi`, `gmu`, the base resistance's conductance, and the base charge with its slopes |
| `charge()`   | The three charges and their capacitances, and the emitter junction's charge by the collector voltage                         |
| `limit()`    | The two junction voltages to evaluate at, and whether either is not the proposal                                             |
| `stamp()`    | Nothing: stamps the resistances and the linearized currents into a dense system                                              |

**The voltages.** `vbe` and `vbc` are the inner base above the inner
emitter and the inner collector, times the device's sign (`device.sign`, +1
for an NPN and -1 for a PNP), so the same equations serve both types. The
currents are into the collector and the base for an NPN and out of them for
a PNP; `stamp()` applies the sign.

**The currents.** Each junction carries an ideal current
`IS (exp(v / (N vt)) - 1)` and a leakage current of the same form; below
-3 `N` vt each is `-IS (1 + (3 N vt / (e v))^3)`, which tends to `-IS`. The
transport current is the difference of the two ideal currents over the base
charge `qb = q1 (1 + (1 + 4 q2)^NKF) / 2`, with
`q1 = 1 / (1 - vbc / VAF - vbe / VAR)` and `q2 = ibe / IKF + ibc / IKR`.
`ic = (ibe - ibc) / qb - ibc / BR - ibcn` and
`ib = ibe / BF + iben + ibc / BR + ibcn`. `evaluate()` adds `gmin` across
each junction, 1e-12 S unless the caller gives another. `qb` has a pole
where `vbc / VAF + vbe / VAR` reaches one, as SPICE's has.

**The resistances are nets.** With `RC`, `RE` or `RB` above zero the
junctions are on a net of the device's own on that side, and `stamp()` puts
the resistance between the terminal and that net: the caller allots the
nets (`BjtSpiceNets`) and reads the junction voltages across them. Where a
resistance is zero, pass the terminal's net as the inner one. The base
resistance is `RBM + (RB - RBM) / qb`, or with `IRB` the form in the base
current that is `RB` at none, halfway at `IRB` and `RBM` far above;
`evaluate()` returns its conductance at the point.

**The charges.** On each junction the depletion charge of a graded junction,
continued along a straight capacitance above `FC` times its potential, and
the diffusion charge: `TR` times the collector junction's ideal current;
`TF` times the emitter junction's, over `qb` and times
`1 + XTF exp(vbc / (1.44 VTF)) (ibe / (ibe + ITF))^2` while that junction is
forward. The share `1 - XCJC` of the collector junction's depletion charge
is between the base terminal and the inner collector, at their voltage
`vbx`. `charge()` returns each charge and its capacitance, and the emitter
junction's charge by `vbc`: integrating them over a time step is the
caller's.

**Temperature.** `IS`, `ISE`, `ISC`, `BF`, `BR`, the junction potentials
and the capacitances move from `TNOM` to the device temperature as SPICE
moves them, and vt with it.

**The card as text.** `spiceTypeWord(card)` and `spiceCardText(card)`
(`BjtSpiceCard.hpp`) are the type word and the parameter list of a `.model`
line, naming every parameter that is off its default, for running the same
card in an external simulator. `spiceCardText()` builds a string and is not
for a real-time path.

**Not modelled.** The card has no substrate junction or terminal (`CJS`,
`VJS`, `MJS`, `ISS`, `NS`, `SUBS`), no separate saturation currents for the
two junctions (`IBE`, `IBC`), no excess phase (`PTF`), no quasi-saturation
of the collector (`RCO`, `VO`, `GAMMA`, `QCO`), no polynomial temperature
coefficients or second sets of temperature laws (`TLEV`, `TLEVC`), and no
base or collector area apart from the emitter's (`AREAB`, `AREAC`). Noise
is not modelled.

**Checked against ngspice 42.** `BjtSpiceVerification_dTest.cpp` (in
`algorithms/spice/ngspice/dtst`) makes sixteen runs of thirteen cards over
394 biases of the base and the collector, in cut-off, forward active,
saturated and reverse active: the default card, a switching transistor with
every part of the model with and without its resistances, the same as a
PNP, `IRB`, an `NKF` of the card's own, leakage currents as multiples of
`IS`, the transit time's rise without and with each of `VTF` and `ITF`,
-40, 85 and 125 C with `EG`, `XTI` and `XTB` of the card's own, a `TNOM` of
50 C, `MJE`, `MJC` and `FC` above their limits, and an area of four. At
each bias the two currents, `gm`, `go`, `gpi`, `gmu` and the base
resistance's conductance from an operating point, and the charges and
capacitances from the end of a run in time, are compared at the junction
voltages ngspice holds the device at. All agree to 1e-9 of the value, with
1e-22 (A, S, C or F) besides. The largest differences measured at an area
of one, relative to the value: currents 3.4e-15, conductances 1.3e-14,
charges 1.1e-15, capacitances 1.0e-15.

ngspice reports no voltage for the outer share of the collector junction's
charge. With a base resistance that voltage is taken from the capacitance
ngspice reports for the share and held within 0.1 mV of the base
resistance's drop, so the share's charge is compared at ngspice's own
capacitance: within 2.7e-9 of 1e-18 C at a bias where the charge is nothing,
and within 1e-9 of the value elsewhere.

Not compared: `limit()` and the emitter junction's charge by `vbc`, which
ngspice does not report and the unit tests hold to their formulas and to
the charge's own differences; and any voltage that takes an exponent above 80.

**Where it differs from ngspice's device.**

- Above an exponent of 80 (2.07 V across a junction of `N` = 1 at 27 C) an
  exponential is continued along its tangent, where ngspice evaluates the
  exponential itself.
- The collector junction's ideal current scales with the area once. ngspice
  42 scales it by the emitter's area and by the base's, which is the
  emitter's again unless the instance gives `AREAB`: at an area of four its
  collector junction carries four times the model's ideal current
  (`CollectorJunctionAreaIsCountedOnce` measures exactly that factor,
  reverse active). The two agree at an area of one. Well forward at an area
  of four the rest agrees: currents within 5.3e-11, conductances 4.8e-12
  (`gmu`, which is gmin and the collector junction's own slope, within
  1e-5), charges 4.7e-10, capacitances 2.0e-12.
- ngspice keeps a conductance `gmin` from the inner collector (for a PNP,
  by its default, from the inner base) to a substrate node, grounded when
  the instance names none. The model has no substrate and stamps nothing to
  ground.
- `prepare()` refuses a card or an instance that ngspice's device takes: a
  temperature not above zero; `IS`, `BF`, `BR`, an emission coefficient, a
  junction potential or the area not above zero; a negative current,
  resistance, capacitance, transit time, `XTF` or `FC`; a negative `VAF`,
  `VAR`, `IKF`, `IKR`, `RBM` or `VTF`; an `NKF` not above zero; `RBM` above
  `RB`; `XCJC` outside [0, 1]; a value that is not a number; and knee
  currents so near the saturation current that `1 + 4 q2` could reach zero
  (four times `IS` at temperature, over `IKF` and over `IKR`, summing to
  one or more). What ngspice computes from those was not compared.
- ngspice warns when it holds `MJE`, `MJC` or `FC` to its limit.
  `prepare()` makes the same choices and reports nothing.

### Junction helpers

**Header:** `Junction.hpp`
**Purpose:** Numerical helpers shared by the junction models.

```cpp
[[nodiscard]] static double criticalVoltage(double is, double nVt) noexcept;
[[nodiscard]] static double limitVoltage(double vNew, double vOld,
                                         double nVt, double vCrit) noexcept;

// SPICE's junction: what DiodeSpice, BjtSpice and JfetSpice share.
[[nodiscard]] static Exponential exponential(double x) noexcept;
[[nodiscard]] static double limitStep(double vNew, double vOld, double vt,
                                      double vCritical, bool& limited) noexcept;
[[nodiscard]] static JunctionStored depletion(double v, const JunctionDepletion& shape) noexcept;
[[nodiscard]] static Branch branch(double v, double saturation, double nVt) noexcept;
```

A Newton-Raphson loop over a circuit with a junction passes each junction
voltage through `limitVoltage` between iterations. Without it the first
step puts most of the supply across the junction and the iteration comes
back down one thermal voltage at a time.

`exponential()` is an exponential and its slope from one call of `exp`,
continued along its tangent above an exponent of 80. `limitStep()` is
SPICE's limiting of a junction's step, which also holds a step into reverse
to twice the previous voltage less a volt; it sets its flag where the
result is not the proposal. `depletion()` is a graded junction's depletion
charge and capacitance per farad of zero-bias capacitance, straight above
`FC` times the potential. `branch()` is a junction's current and its slope
as SPICE's transistors have them: the exponential down to three thermal
voltages into reverse and a cubic in one over the voltage below, which
keeps a slope there. `MosfetSpicePhysics::junctionAtTemperature()`
(`MosfetOperatingPoint.hpp`) moves a junction's potential and capacitance
from a card's nominal temperature to a device's, for `BjtSpice` and
`JfetSpice`.

---

## 5. Common Patterns

### Linearized Newton-Raphson Stamp

```cpp
for (int iter = 0; iter < maxIter; ++iter) {
  mna.clear();
  DiodeShockley::stamp(mna, anode, cathode, vDiode, diodeParams);
  MosfetLevel1::stamp(mna, drain, gate, source, vgs, vds, mosfetParams);
  const auto RESULT = mna.solve();
  vDiode = RESULT.nodeVoltages[anode] - RESULT.nodeVoltages[cathode];
  vgs    = RESULT.nodeVoltages[gate]  - RESULT.nodeVoltages[source];
  vds    = RESULT.nodeVoltages[drain] - RESULT.nodeVoltages[source];
}
```

### MOSFET Operating-Point Probe

```cpp
const double VGS = 1.5;
const double VDS = 2.0;
MosfetLevel1Params PARAMS{.Kp = 100e-6, .Vth = 0.7, .lambda = 0.02};

const double ID  = MosfetLevel1::current(VGS, VDS, PARAMS);
const double GM  = MosfetLevel1::transconductance(VGS, VDS, PARAMS);
const double GDS = MosfetLevel1::outputConductance(VGS, VDS, PARAMS);
```

### Zener Regulator

```cpp
ZenerDiodeParams params{.Vz = 5.1, .Ibv = 1e-3, .Vbv = 0.1};
ZenerDiode::stamp(mna, anode, cathode, /*vDiode=*/-5.5, params);
```

---

## 6. Real-Time Considerations

### RT-Safe Functions

- Every `current`, `conductance`, `transconductance`, `outputConductance`,
  and `stamp` entry point. All take POD parameter structs and do no
  allocation.
- `prepare()`, `evaluate()`, `charge()`, `limit()` and `stamp()` of
  `DiodeSpice`. `prepare()` runs at most 25 passes of a fixed-point loop for
  a card with a breakdown voltage.
- `prepare()`, `evaluate()`, `charge()`, `limit()` and `stamp()` of
  `BjtSpice` and of `JfetSpice`, `Junction::exponential()`, `limitStep()`,
  `depletion()` and `branch()`, and
  `MosfetSpicePhysics::junctionAtTemperature()`. None loops.
- `prepare()`, `channel()`, `evaluate()` and `stamp()` of `MosfetLevel2`,
  `MosfetLevel3` and `MosfetBsim3`, and `MosfetBsim3::body()`,
  `channelCharge()` and `stored()`.
- `stampMosfetOperatingPoint` in its forms, and `stampMosfetFolded`, through
  entries declared beforehand.
- `prepareMosfetCharge`, `meyerCapacitances`, `gateCapacitancesAt`,
  `depletionCharge`, `mosfetChargeStateAt`, `mosfetChargeStep` and
  `stampMosfetCharge`.
- `mosfetBsim3ChargeHistory`, `mosfetBsim3ChargeStep`,
  `mosfetBsim3StoredAlong`, `mosfetBsim3ChargeCarryOn` and
  `stampMosfetBsim3Charge`.

### NOT RT-Safe Functions

- `declareMosfetEntries` and `declareMosfetGateEntries` declare matrix
  entries, which may allocate and changes the system's pattern.
- `spiceCardText`, `spiceChargeText` and `spiceNumber` build strings.
- The CUDA batch path (`MosfetLevel1BatchCuda`) performs device allocation
  and host-device transfers.

### Evaluation Cost

One evaluation is one device at one bias. For `MosfetLevel2`,
`MosfetLevel3` and `MosfetBsim3` it is `channel()`: the drain current and its
derivatives with the three voltages. The `stored()` rows are the three
terminal charges and their capacitances at four terminal voltages. Figures
are for one performance core of an Intel Core Ultra 7 165H, x86-64 release
build, biases spread at random from cutoff to saturation. Each is the median
of five runs of `Nonlinear_PTEST`. In every row four of the five lie within
2.6 % of the median; the fifth, taken with other work on the machine, reads
up to 20 % above it. The two `DiodeSpice` rows are a card with a breakdown
voltage and both knee currents, at junction voltages from -1 to 0.8 V.
They are the median of ten runs of their own: seven lie within 4 % of the
median, and the three taken with other work on the machine read up to 86 %
above it. The two `BjtSpice` rows are a card with every part of the
model, at emitter junction voltages from -0.5 to 0.8 V and collector
junction voltages from -5 to 0.6 V. They are the median of eight runs of
their own: six lie within 4 % of the median, and the two taken with other
work on the machine read up to 101 % above it. The two `JfetSpice` rows are
a small-signal card with every part of the model, at gate-source voltages
from -2.5 to 0.6 V and drain-source voltages from -1 to 6 V. They are the
median of eight runs of their own: seven lie within 4 % of the median, and
one, interrupted by a suspend of the machine, reads up to 69 % above it.

The `MosfetLevel3` row with electrical parameters only follows where a
build places `channel()`: the same source and the same instructions read
11.9 ns with the function starting 48 bytes into a 64-byte line and 13.1 ns
with it starting at 0 or at 32.

| Model           | Card or call                     | Time per evaluation | Evaluations per second |
| --------------- | -------------------------------- | ------------------- | ---------------------- |
| `MosfetLevel1`  | `current()`                      | 0.77 ns             | 1310 M                 |
| `MosfetLevel1`  | `stampValues()`                  | 1.41 ns             | 710 M                  |
| `MosfetLevel2`  | Electrical parameters only       | 21.7 ns             | 46 M                   |
| `MosfetLevel2`  | Every effect of the model        | 123 ns              | 8.1 M                  |
| `MosfetLevel3`  | Electrical parameters only       | 12.2 ns             | 82 M                   |
| `MosfetLevel3`  | Every effect of the model        | 50.8 ns             | 19.7 M                 |
| `MosfetBsim3`   | Default card                     | 122 ns              | 8.2 M                  |
| `MosfetBsim3`   | Every effect, reverse body bias  | 142 ns              | 7.0 M                  |
| `MosfetBsim3`   | Every effect, bulk at the source | 102 ns              | 9.8 M                  |
| `MosfetBsim3`   | `stored()`, default card         | 199 ns              | 5.0 M                  |
| `MosfetBsim3`   | `stored()`, every effect         | 190 ns              | 5.3 M                  |
| `DiodeShockley` | `current()`                      | 3.75 ns             | 266 M                  |
| `DiodeSpice`    | `evaluate()`                     | 8.28 ns             | 121 M                  |
| `DiodeSpice`    | `evaluate()` and `charge()`      | 16.2 ns             | 61.9 M                 |
| `BjtEbersMoll`  | `collectorCurrent()`             | 8.02 ns             | 125 M                  |
| `BjtSpice`      | `evaluate()`                     | 23.8 ns             | 42.0 M                 |
| `BjtSpice`      | `evaluate()` and `charge()`      | 56.7 ns             | 17.7 M                 |
| `JfetSpice`     | `evaluate()`                     | 7.51 ns             | 133 M                  |
| `JfetSpice`     | `evaluate()` and `charge()`      | 10.9 ns             | 91.7 M                 |

The cost of `channel()` follows the effects a card turns on. `MosfetBsim3`
with the bulk at the source's voltage reuses the body state `prepare()`
computed.

### Recommended Configuration

- Build parameter structs once during configuration and pass them by
  const reference through the RT loop. For `MosfetLevel2`, `MosfetLevel3`
  and `MosfetBsim3`, call `prepare()` there, once for each transistor and
  again when its temperature changes.
- For circuits that depend on conduction below the threshold (dynamic logic,
  a latch near its trip point), use a model with weak inversion:
  `MosfetBsim3`, or `MosfetLevel2` or `MosfetLevel3` with `NFS`.

---

## 7. CLI Tools

None.

---

## 8. Example: Diode Forward Bias

```cpp
#include "src/sim/electronics/algorithms/mna/inc/MnaSystem.hpp"
#include "src/sim/electronics/devices/nonlinear/inc/DiodeShockley.hpp"

#include <fmt/core.h>

int main() {
  using namespace sim::electronics;

  const algorithms::mna::NetID ANODE = 1, CATHODE = 0;

  algorithms::mna::MnaSystem mna(/*nodeCount=*/2);
  devices::nonlinear::DiodeShockleyParams params{
      .Is = 1e-14, .n = 1.0, .Vt = 0.026};

  double vDiode = 0.7;
  for (int iter = 0; iter < 20; ++iter) {
    mna.clear();
    devices::nonlinear::DiodeShockley::stamp(mna, ANODE, CATHODE, vDiode, params);
    mna.addCurrent(ANODE, CATHODE, /*Is=*/1e-3);
    const auto RESULT = mna.solve();
    vDiode = RESULT.nodeVoltages[ANODE] - RESULT.nodeVoltages[CATHODE];
  }

  fmt::print("v(diode) = {:.6f} V\n", vDiode);
  return 0;
}
```

---

## 9. See Also

- [Linear devices](../linear/README.md) - R / L / C primitives
- [Composite devices](../composite/README.md) - CMOS gates built from MOSFETs
- [Descriptors](../descriptors/README.md) - Topology-only device descriptions
- [Nonlinear solver](../../algorithms/nonlinear/README.md) - Newton-Raphson driver
- [MNA library](../../algorithms/mna/README.md) - Linear system
