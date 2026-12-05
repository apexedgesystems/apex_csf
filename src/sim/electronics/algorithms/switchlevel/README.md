# Switch Level Module

**Namespace:** `sim::electronics::algorithms::switchlevel`
**Platform:** Cross-platform
**C++ Standard:** C++23

Event-driven evaluation of a network of on/off transistors: every node is
high or low, and there is no matrix and no time step.

---

## Table of Contents

1. [Overview](#1-overview)
2. [Quick Reference](#2-quick-reference)
3. [Design Principles](#3-design-principles)
4. [Module Reference](#4-module-reference)
   - [SwitchNetwork](#switchnetwork) - The network and its evaluation
5. [Common Patterns](#5-common-patterns)
6. [Real-Time Considerations](#6-real-time-considerations)
7. [CLI Tools](#7-cli-tools)
8. [Example: A Ratioed Inverter](#8-example-a-ratioed-inverter)
9. [See Also](#9-see-also)

---

## 1. Overview

| Question                                | API of `SwitchNetwork`               |
| --------------------------------------- | ------------------------------------ |
| How do I add a transistor?              | `addSwitch(gate, a, b)`              |
| How do I add a P-channel transistor?    | `addSwitch(gate, a, b, true)`        |
| How do I weight a node's charge?        | `setCapacitance(node, value)`        |
| How do I say the network is complete?   | `finish()`                           |
| How do I drive a node from outside?     | `hold(node, level)` / `release`      |
| How do I let the network respond?       | `settle()`                           |
| How do I read a node?                   | `level(node)`                        |
| How do I know it did not keep changing? | `settle()` result, `everUnsettled()` |
| How much work was it?                   | `eventCount()`                       |

---

## 2. Quick Reference

**Header:** `src/sim/electronics/algorithms/switchlevel/inc/SwitchNetwork.hpp`

```cpp
using sim::electronics::algorithms::switchlevel::SwitchNetwork;

// Nodes: 0 is ground, 1 the supply, 2 the input, 3 the output.
SwitchNetwork net(4, /*supply=*/1);
net.addSwitch(/*gate=*/1, 1, 3); // a load: the supply to the output
net.addSwitch(/*gate=*/2, 3, 0); // a driver: the output to ground
net.finish();

net.hold(2, true);
net.settle();
bool out = net.level(3); // false: a path to ground beats the load
```

---

## 3. Design Principles

### Events, not time

A transistor joins its two channel ends while its gate is high, or, for a
P-channel transistor, while its gate is low. When a node changes, the
transistors it gates open or close, and only the nodes they touch are
looked at again, until nothing changes. The work of a change follows what
it reaches, not the size of the network: one evaluation for each node that
is looked at, and each evaluation walks the group that node is joined to.

### How a level is decided

A node's level is that of its group, the nodes joined to it through closed
transistors, decided in this order:

1. low, if any node of the group is held low or has a closed transistor to
   ground;
2. high, if any node of the group is held high;
3. high, if any node of the group has a closed transistor to the supply (a
   load or a switched pull-up; either loses to a path to ground, as in
   ratioed logic);
4. otherwise the group is floating and keeps its charge: high if the
   capacitance of its high nodes exceeds that of its low nodes.

A held node shows the level it is held at, whatever its group does. Rule 4
is what lets a storage node outweigh the node between two series
transistors when they are joined. One node is settled at a time, so a
cross-coupled pair takes one of its two states by itself.

### What the model leaves out

This is a two-valued simplification. A fuller switch-level model of MOS
circuits has three node states (low, high and unknown), ordered
transistor strengths and ordered node sizes. Here:

- There is no unknown state. Every node starts low, and a node that
  nothing has driven reads low, not unknown.
- Transistors have no strengths. Any closed path to ground beats a held
  high node and any path to the supply. That is the result of ratioed
  nMOS logic whose pull-ups are loads; a fight between a pull-up and a
  pull-down of like strength is decided low and is not flagged.
- Charge sharing weighs capacitance: the group is high if the capacitance
  of its high nodes exceeds that of its low nodes, and low on a tie. In
  the fuller model node sizes are classes, and the states of the nodes of
  the largest class in the group decide, whatever the smaller ones add up
  to.
- Nodes are settled one at a time, each seeing what the one before it
  changed. The fuller model moves every node together, one step at a time,
  from the states of the step before. With feedback the two can differ: a
  cross-coupled pair that starts with both sides low takes one of its two
  states here, and alternates there.

So this is a model of its own, and its levels are the fuller model's only
under conditions. For logic without feedback whose inputs are all driven
and whose pull-ups never fight a pull-down of like strength, the levels it
settles at are the same: ratioed nMOS gates with load pull-ups, and
complementary gates. For shared charge they are the same where the
group's largest nodes are all at one level and the nodes at that level
outweigh all the others of the group together. How a circuit with
feedback gets to its state, and what an undriven or fought node reads,
are not the same. Where those matter a circuit solver gives the answer
this model cannot.

---

## 4. Module Reference

### SwitchNetwork

**Header:** `SwitchNetwork.hpp`
**Purpose:** A network of on/off transistors and its evaluation by events.

#### Key Types

```cpp
using Node = std::uint32_t;         // a node's number; 0 is ground
static constexpr Node GROUND = 0;
```

#### API

```cpp
SwitchNetwork(std::size_t nodeCount, Node supply);                    // NOT RT-safe: allocates
void addSwitch(Node gate, Node a, Node b, bool closesOnLow = false);  // NOT RT-safe; before finish()
void setCapacitance(Node node, double capacitance) noexcept;         // 0 to MAX_CAPACITANCE
void finish();                                                        // NOT RT-safe; once

void hold(Node node, bool level) noexcept;   // RT-safe; call settle() afterwards
void release(Node node) noexcept;            // RT-safe
bool settle() noexcept;                      // RT-safe after finish(); false if nodes still wait
bool settle(std::size_t evaluations) noexcept; // the same, with the caller's limit

[[nodiscard]] bool level(Node node) const noexcept;
[[nodiscard]] std::size_t eventCount() const noexcept;
[[nodiscard]] bool everUnsettled() const noexcept;
```

Node numbers are those of the network, the supply is a node other than
ground, a capacitance is from 0 to `MAX_CAPACITANCE`, and `finish()` is
called once, after the last `addSwitch()`. These are preconditions,
checked by assertion in a debug build. `MAX_CAPACITANCE` is the largest
double divided by 2^33, so that the capacitances of a group, however
many nodes it has, add up to a finite number.

`settle()` makes at most `EVALUATIONS_PER_NODE` (200) evaluations for each
node of the network and `settle(evaluations)` at most the number it is
given. Either returns true if nothing is left waiting, also when its last
evaluation was the last one needed, and false otherwise: a network that
oscillates does not hang the caller. The nodes still waiting stay queued,
and the next call goes on from them.

A network is moved, not copied: `finish()` sets aside the room an
evaluation works in, and a copy would come without it. A network that has
been moved from is only assigned to or destroyed.

#### Tests

| Target                                              | What it covers                                                                                                         |
| --------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------- |
| `TestSimElectronicsAlgorithmsSwitchlevel`           | Ratioed and complementary gates, storage and shared charge, held nodes, cross-coupled pairs                            |
| `TestSimElectronicsAlgorithmsSwitchlevelAllocation` | Driving and settling allocate nothing: a network that settles, one that does not, a first large group, a moved network |
| `SwitchNetwork_PTEST`                               | The cost of an event: a change down a chain of inverters, a bus joined to 64 cells                                     |

---

## 5. Common Patterns

### A clocked circuit

Hold the clock and the inputs, settle, read, and repeat for each phase:

```cpp
net.hold(clock, true);
net.hold(data, bit);
if (!net.settle()) {
  // the circuit is still changing: an oscillation, or a race the model cannot decide
}
bool q = net.level(output);
```

### A pin that is driven and then left to the circuit

```cpp
net.hold(pin, true);
net.settle();
net.release(pin); // the pin keeps its level until the circuit drives it
net.settle();
```

---

## 6. Real-Time Considerations

Construction, `addSwitch` and `finish` allocate. `hold`, `release`,
`level` and `settle` do not: the event queue has more slots than there are
nodes and holds a node at most once, so it never grows, in a network that
keeps changing as in one that settles, and the room a group is collected
in is set aside by `finish()` for a group of every node.

One call of `settle` makes at most 200 evaluations for each node of the
network, or the number the caller gives it. `eventCount()` counts
evaluations. An evaluation is not a fixed amount of work: it walks the
group the node is joined to and the transistors at that group's nodes, so
its cost grows with both, up to the whole network for a group of every
node. The limit bounds how many evaluations a call makes; the time of a
call follows from the network's size as well, and is for the user to
measure on the target.

---

## 7. CLI Tools

None.

---

## 8. Example: A Ratioed Inverter

```cpp
#include "src/sim/electronics/algorithms/switchlevel/inc/SwitchNetwork.hpp"

#include <cstdio>

using sim::electronics::algorithms::switchlevel::SwitchNetwork;

int main() {
  constexpr SwitchNetwork::Node SUPPLY = 1;
  constexpr SwitchNetwork::Node IN = 2;
  constexpr SwitchNetwork::Node OUT = 3;

  SwitchNetwork net(4, SUPPLY);
  net.addSwitch(SUPPLY, SUPPLY, OUT);            // the load, always on
  net.addSwitch(IN, OUT, SwitchNetwork::GROUND); // the driver
  net.finish();

  for (const bool in : {false, true}) {
    net.hold(IN, in);
    net.settle();
    std::printf("in=%d out=%d\n", in, net.level(OUT));
  }
  return 0;
}
```

---

## 9. See Also

- [MNA library](../mna/README.md) - the circuit solver's linear systems
- [Transient solver](../transient/README.md) - time stepping of the solved circuit
