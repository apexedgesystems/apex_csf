# Executive Module

The executive is the central coordinator for Apex systems. POSIX-tier executives (`ApexExecutive` and derived) own the scheduler, filesystem, and component registry. MCU-tier executives (`McuExecutive`) own a static scheduler and tick source.

## Directory Tiers

| Tier     | Contents                                                             | Instantiable? |
| -------- | -------------------------------------------------------------------- | ------------- |
| `base/`  | Pure virtual `IExecutive` interface                                  | No            |
| `core/`  | `ExecutiveCore` shared base: identity constants, IExecutive contract | No            |
| `posix/` | `PosixExecutiveBase` + `ApexExecutive` (POSIX tier)                  | Yes           |
| `mcu/`   | `McuExecutive` (MCU tier)                                            | Yes           |

## Class Overview

| Class                | Tier  | Purpose                                                                      |
| -------------------- | ----- | ---------------------------------------------------------------------------- |
| `IExecutive`         | base  | Pure interface (run, shutdown, isShutdownRequested, cycleCount)              |
| `ExecutiveCore`      | core  | Shared base: COMPONENT_ID=0, COMPONENT_NAME="Executive", IExecutive contract |
| `PosixExecutiveBase` | posix | POSIX executive base (mixes SystemComponentBase + ExecutiveCore)             |
| `ApexExecutive`      | posix | Full POSIX executive with multi-threaded run loop, TPRM, logs, C2            |
| `McuExecutive`       | mcu   | Single-threaded MCU executive on `McuComponentBase` + ExecutiveCore          |

## Component Identity System

Every component the executive can register implements `IComponent` through `ComponentCore`. The shared concrete base owns the identity / lifecycle / registration state:

```cpp
class ComponentCore : public IComponent {
public:
  // Required overrides (pure virtual on ComponentCore)
  [[nodiscard]] virtual std::uint16_t componentId() const noexcept = 0;
  [[nodiscard]] virtual const char* componentName() const noexcept = 0;

  // Concrete: auto-assigned during registration
  [[nodiscard]] std::uint8_t instanceIndex() const noexcept;
  [[nodiscard]] std::uint32_t fullUid() const noexcept;  // (componentId << 8) | instanceIndex
};
```

Both `SystemComponentBase` (POSIX tier) and `McuComponentBase` (MCU tier) inherit `ComponentCore`. `ComponentRegistry` accepts `ComponentCore*`, so either tier can register through the same code path.

### fullUid Composition

```
fullUid = (componentId << 8) | instanceIndex

Example:
  componentId = 102, instanceIndex = 1
  fullUid = (102 << 8) | 1 = 0x6601
```

### Multi-Instance Support

Components with the same `componentId` AND `componentName` can have multiple instances:

```cpp
PolynomialModel poly1, poly2;
exec.registerComponent(&poly1);  // instanceIndex=0, fullUid=0x6600
exec.registerComponent(&poly2);  // instanceIndex=1, fullUid=0x6601
```

### Collision Detection

| Same componentId | Same componentName | Result                    |
| ---------------- | ------------------ | ------------------------- |
| Yes              | Yes                | OK (multi-instance)       |
| Yes              | No                 | ERROR_COMPONENT_COLLISION |

## Component ID Registry

| Range | Purpose                                       |
| ----- | --------------------------------------------- |
| 0     | Executive (reserved)                          |
| 1-100 | System components (Scheduler=1, FileSystem=2) |
| 101+  | Simulation models                             |

### Assigned IDs

| ID  | Component          |
| --- | ------------------ |
| 0   | Executive          |
| 1   | Scheduler          |
| 2   | FileSystem         |
| 101 | SequencedDemoModel |
| 102 | PolynomialModel    |
| 103 | GravityDemoModel   |

## TPRM Loading

The executive loads a packed tprm file containing configuration for all components:

```
master.tprm
    |
    +-> UID 0: Executive tunables (48 bytes)
    +-> UID 1: Scheduler task config (variable)
    \-> UID 101+: Model tunables (variable)
```

Individual tprms are extracted to `.apex_fs/tprm/` during init.

## Ingest Policy

Every component reports its boot ingest as one of four states — NONE
(no TPRM surface), LOADED, DEFAULTS (no file, built-in defaults),
REJECTED (file present but refused) — and the executive judges them
together at a post-registration barrier. `--ingest-policy
strict|lenient` selects the posture; **STRICT is the default**:

| State                               | STRICT | LENIENT    |
| ----------------------------------- | ------ | ---------- |
| REJECTED                            | fatal  | fatal      |
| DEFAULTS, params not optional       | fatal  | warn + run |
| DEFAULTS, `paramsOptional()`        | run    | run        |
| NONE with registered TUNABLE_PARAMs | fatal  | warn + run |

A rejected payload is fatal under every policy: a present-but-refused
file is never intentional. Components whose defaults are a designed
configuration override `paramsOptional()`. The executive's own
payload follows the same chain: a rejected executive TPRM joins the
barrier (compiled defaults never RUN -- the fallback bank heals it,
or the SAFE hold keeps the vehicle reachable on defaults that stay
inert because nothing dispatches). A master packed without an
executive entry remains the designed explicitly-no-config state.

## Boot Recovery and SAFE

A failed ingest triggers one bounded A/B recovery: if the other bank
holds staged payloads, the executive flips `active_bank` and re-execs;
the fallback boot skips master extraction (the master is what failed)
and announces RUNNING ON FALLBACK BANK at ERROR level.

When no bank passes, the executive enters **SAFE/HOLD**. SAFE's
invariant, application-wide: **the command path survives
configuration failure** — any bad load short of a crashed binary
stays reachable and repairable over the wire. Three SAFE levels share
that invariant, ordered by how much of the vehicle still moves:

| Level         | What runs                                           | Status      |
| ------------- | --------------------------------------------------- | ----------- |
| SAFE/HOLD     | nothing cycles; wire alive                          | implemented |
| SAFE/IDLE     | core + support tier tasks (watchable); no app tasks | future      |
| SAFE/DEGRADED | all but the failed component's dependency cone      | future      |

HOLD is the only honest answer for a misconfigured core component or
an undeclared dependency graph; IDLE's skip set falls out of the
component taxonomy's tier axis; DEGRADED needs declared dependencies
(see the SAFE-orchestration backlog ticket). HOLD is parked-at-boot:

| Thread        | In SAFE hold                          |
| ------------- | ------------------------------------- |
| Clock         | parked (no cycles advance)            |
| TaskExecution | waiting (no task ever dispatches)     |
| ExternalIO    | serving (full command/telemetry path) |
| Watchdog      | running                               |

RESUME and WAKE are refused with INGEST_HELD; the repair loop is the
standard surface — READBACK_TPRM to inspect the staged banks, file
upload to place a corrected set, VERIFY_TPRM to check it, and
RELOAD_EXECUTIVE to reboot onto the fix. `--shutdown-after` still
applies, so automated runs exit rather than hang.

## Library Reload

RELOAD*LIBRARY replaces a locked component with one loaded from
`<name>*<instance>.so` in the inactive library bank. It runs in five
steps, on the threads that own what each step touches:

| Step    | Thread                                  | Work                                                                                                                       |
| ------- | --------------------------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| Prepare | ExternalIO                              | load the library, create the instance, give it its log, load its parameters, initialize it, archive the old instance's log |
| Hold    | TaskExecution                           | confirm the component is still locked and the new instance can take every binding; hold actions and queued commands        |
| Ready   | ExternalIO                              | tell the new instance the bus is ready (`onBusReady()`)                                                                    |
| Publish | TaskExecution                           | bind the scheduler's entries, the registry's entries and the component list to the new instance                            |
| Reclaim | ExternalIO, at the top of its next loop | destroy the plugin the swap replaced and close its library                                                                 |

The hold and the publication each happen only while the scheduler
reports every dispatched task settled (no task queued or running, no
worker still filing a task's completion) and ExternalIO is waiting for
it. TaskExecution is the thread that drains commands to components,
dispatches tasks and runs the action phase, so at those points nothing
resolves the component. The hold changes no binding. Between the two
the scheduler and the registry both name the old instance, which is
locked and at rest: nothing dispatches a task of the new instance or
hands out anything of it until its `onBusReady()` has returned and it
is published. The new instance is dispatched from the cycle after it is
published and unlocked; the old one stays locked.

- **What is bound.** In the scheduler, each entry's task and, for a
  sequenced task, its group's counter; the scheduler keeps its own copy
  of component names. In the registry, the component entry, each
  registered data block and each registered task. INSPECT, action data
  access, telemetry and the shared-memory bridge read the new instance's
  blocks from the first lookup after the publication. Until then every
  registry query for the component (`getComponent()`, `getData()`,
  `getAllData()`, `getDataForComponent()`) gives the old instance and
  its blocks. Data consumers resolve per use: a block pointer kept
  across the publication names the replaced instance.
- **Which library.** Each reload loads the file that is in the inactive
  bank when the command runs. The file name stays the same from one
  reload of a component to the next, and the plugin a reload replaces is
  still loaded while the next one is prepared; the loader opens each
  file under a spelling of its path that no earlier load used, so a
  second reload runs the library uploaded for it.
- **Log.** The new instance has its log before it loads parameters and
  initializes. One that keeps the component's name and type takes the
  log the old instance has open: both write through one queue to one
  file, in the order the lines were offered, and ExternalIO builds no
  queue. One whose name or type selects another file opens its own log
  there, which costs ExternalIO the construction of that log's queue.
  `RELOAD_LIBRARY_LOG_ATTACHED` in the swap log names the file and which
  of the two it was (`from=replaced_instance` or `from=open`).
- **Compatibility.** The replacement must provide every registered data
  block (same category, name and size) and every scheduled task,
  sequenced in a group at the same phase, with the tasks of one sequence
  in one group again. Otherwise the reply is
  `REGISTRY_FAILED` or `TASK_MISMATCH` and nothing was bound. Both are
  asked at the hold, before the new instance is told the bus is ready,
  and again at the publication. Data
  blocks beyond the registered ones are not added: the registry is frozen.
- **Wait.** ExternalIO hands each of the two steps to TaskExecution and
  blocks until it is carried out, two seconds pass (four clock periods
  when that is longer) or TaskExecution ends. Command and telemetry I/O wait with it. TaskExecution takes
  the swap after a cycle whose tasks finished within their frame,
  between cycles, or while paused.
- **Refusal.** If the tasks do not settle within the wait, the reply is
  `NOT_QUIESCENT`. A task that overruns every frame keeps a reload out
  until it returns. After any refusal the new instance is destroyed, the
  old one is unlocked, and the scheduler and the registry name it as
  before. That holds after the hook too:
  if the tasks do not settle within the wait then, or the new instance
  no longer offers a registered data block or a scheduled task once it
  has been told the bus is ready, the reply is `NOT_QUIESCENT`,
  `REGISTRY_FAILED` or `TASK_MISMATCH` (`reason=at_publish_...` in the
  swap log) and nothing was bound. The new instance's hook has run by
  then, and what it did outside the instance is not undone: commands it
  posted stay queued. A component found unlocked at the hold, because an
  unlock or a parameter reload reached it while the new instance was
  being loaded and initialized, is refused with `NOT_SWAPPABLE`
  (`reason=unlocked_in_preparation`).
- **Bus.** A schedulable replacement is attached to the internal bus
  after it initializes and is told the bus is ready (`onBusReady()`) on
  ExternalIO, between the hold and the publication. Over that span the
  scheduler and the registry name the old instance, which is locked. No
  task of either instance is dispatched, and a task of another component
  that reads the component's data, by any registry query, reads the old
  instance's blocks on every run, as it did before the swap. Nothing can
  run a task of the new instance or reach what its hook writes. The
  publication follows the hook's return through the hand-over's mutex
  and comes before the next dispatch, so the first task that runs in the
  new instance or reads its blocks sees what the hook wrote.
  TaskExecution also runs no action phase and delivers no queued command
  over that span: one could unlock the component, whose old instance's
  tasks would then run beside the hook, or be meant for the new
  instance. The cycles go on meanwhile and their tasks run. Once the
  swap is published or refused both resume, each where TaskExecution
  next comes to it: the action phase after a cycle's tasks, queued
  commands at a cycle's command drain, which comes before that cycle's
  tasks and so can fall in the cycle after the one that published. They
  reach the new instance, or after a refusal the old one, where the
  system runs on; one that is shutting down promises no further
  delivery. A hook that takes long holds every action and every queued
  command that long, not only those for the component; a publication
  still waiting for the tasks to settle when the reload's wait runs out
  is refused. A hook that looks its own component up in the registry
  finds the instance it replaces.
- **Hardware models.** A reload whose old or new instance is a hardware
  model is refused with `NOT_SWAPPABLE` (`reason=hw_model_transport` in
  the swap log), for a registered hardware model before a library is
  looked for and for a replacement before it is initialized: the far end of
  the model's transport link is in a driver's hands and is not carried
  to a new instance.
- **From an action.** A RELOAD_LIBRARY an action sends reaches the
  handler on TaskExecution. It is recorded (`RELOAD_LIBRARY_DEFERRED` in
  the swap log) and run by ExternalIO at the top of its next loop, so no
  library is loaded and no component initialized inside a cycle. The
  action's command returns once recorded; the outcome is in the system
  log and the swap log. One request can wait at a time; a second is
  refused with `NOT_SWAPPABLE`.
- **Cost when no reload is in hand.** TaskExecution loads one flag on
  each wake (an exchange follows only when it is set) and one after each
  cycle whose tasks finished; its tick and pause wait predicates load
  the first flag when evaluated. It loads the hold's flag before each
  cycle's command drain and before each action phase. ExternalIO checks
  an empty list and loads one word per loop.

The swap log times the steps apart: `RELOAD_LIBRARY_HELD` carries the
wait for the hold (`wait_us`), `RELOAD_LIBRARY_PUBLISHED` the wait for
the publication after the hook (`wait_us`), `RELOAD_LIBRARY_READY` the
replacement's `onBusReady()` (`hook_us`) and the cycles whose action
phase was held from the hold to the publication (`cycles_held`),
`RELOAD_LIBRARY_OK` the whole command from its start (`total_us`), and
`RELOAD_LIBRARY_RECLAIMED` the destruction of the replaced plugin (`us`).

The clock thread names the tasks in flight when it logs a frame loss.
It reads the scheduler's table for that under the scheduler's
`TableRead`, which a reload's change to the table waits out and which
never makes the clock wait: a frame loss logged while the table is
being changed reads `in-flight: unavailable (task table changing)`.

A component lock stops new dispatches of the component's tasks. It does
not wait for a task already running; the reload does.

**Parameter reload.** `RELOAD_TPRM` goes through the same hand-over.
ExternalIO verifies the staged payload, then TaskExecution calls the
component's `loadTprm()` between cycles, with every dispatched task
settled and none dispatched meanwhile: the load cannot meet a run of
the component's tasks, the dispatch that reads the scheduler's tables
(the scheduler's own reload rebuilds them) or the action phase. The
payload file is read on TaskExecution in that call. If the tasks do
not settle within the wait the reply is `NOT_QUIESCENT` and nothing is
loaded. A `RELOAD_TPRM` an action sends reaches the handler on
TaskExecution in its action phase, which runs only once the cycle's
tasks have finished, and loads there.

At shutdown the scheduler is stopped by `run()` after its threads have
been joined: TaskExecution, which alone dispatches and alone publishes a
swap, has ended, and the components and loaded plugins are still alive.
When TaskExecution ends, a reload still waiting for its hold or its
publication is refused with `NOT_QUIESCENT` at once, with nothing bound.

## Usage

```bash
./ApexDemo \
  --config build/hosted-x86_64-debug/demos/apex_ops_demo/exec/tprm/master.tprm \
  --archive-path /path/to/output \
  --shutdown-after 5
```

## Init Sequence

The executive init phase performs several steps after component registration
and TPRM loading:

- **Build identity**: The `=== System Configuration ===` block opens with
  `Build: <summary>`, the source state and configuration the binaries came
  from (`git describe`, branch, tree state, build type, compiler, target;
  see `src/utilities/build_info/README.md`), so a run log names its build.

- **Core component queue allocation**: Allocates command queues for all core
  components (scheduler, filesystem, registry, action) so they can receive
  internal bus commands from support components during init.

- **Catalog scan**: Calls `scanCatalog()` on the ActionComponent to populate
  the sequence catalog with all RTS and ATS files found in the filesystem.

- **onBusReady lifecycle**: After all components are configured and the
  internal bus is wired, the executive calls `onBusReady()` on every
  registered component. Components override this hook to issue startup
  commands to other components (e.g., a support component loading a sequence
  into the action engine). All queued commands are drained before runtime
  starts.

## Clock Cadence

The clock thread sleeps to an absolute deadline grid and signals the
task-execution thread on every wake. Tick `n` is due at the anchor plus
`n / Hz` whole seconds plus the `(n mod Hz)`-th share of a second
(`ClockGrid.hpp`), so every rate in [1, 1000] Hz is honoured: a rate
that does not divide a second into whole nanoseconds (600 Hz is
1,666,666.67 ns) keeps every second boundary exact and is never more
than a nanosecond off inside one. The wait is one absolute-deadline
sleep on the monotonic clock (`clock_nanosleep` with `TIMER_ABSTIME`),
and the clock thread runs with one nanosecond of timer slack, so an
ordinary-policy boot is not subject to the kernel's default 50 us of
wake coalescing. The 1000 Hz ceiling is a stated limit of the POSIX
executive, not a property of the arithmetic.

Each wake is recorded against the deadline it slept to, with no
allocation on the tick path, and the distribution is summarised when
the clock stops:

```text
Tick lateness: 3000 wakes, p50 <= 61 us, p99 <= 143 us, max 7212.3 us, mean 58.4 us, 1 ms or later: 2, early: 0
```

Read it as "that share of wakes were no later than this": the
percentiles are bucket upper edges at one-microsecond resolution. The
figures are the host's timer resolution, timer slack and scheduler
latency as the clock experiences them, so they are the first thing to
look at when a run reports frame overruns or lag. In-process callers get
the same record from `clockLateness()` once `run()` has returned.

`--clock-hz N` overrides the configured fundamental for a run, within the
validator's [1, 1000] Hz; the cadence benchmark uses it to boot at the
rate under test.

## Testing

| Dir           | Contents                                                         | In CI suite? |
| ------------- | ---------------------------------------------------------------- | ------------ |
| `posix/utst/` | Struct/config unit tests; RELOAD_LIBRARY on a live executive     | Yes          |
| `base/utst/`  | IExecutive contract tests                                        | Yes          |
| `core/utst/`  | ExecutiveCore identity/contract tests                            | Yes          |
| `mcu/utst/`   | MCU executive unit tests                                         | Yes          |
| `posix/dtst/` | Full-boot timing-integrity component tests (clock grid repayment | No (manual)  |
|               | across a real SIGSTOP stall, backlog drain to parity, counted    |              |
|               | >1 s resync, pause neither owed nor counted)                     |              |
| `posix/ptst/` | Delivered-cadence benchmark (period fidelity, jitter tail,       | No (manual)  |
|               | cumulative drift vs the deadline grid, wake lateness) at the     |              |
|               | rate `CADENCE_HZ` selects                                        |              |

`posix/ptst/` also holds `ExecutiveTaskLoop_PTEST`: the task thread's
own CPU time per cycle (`CLOCK_THREAD_CPUTIME_ID`, read once per cycle),
with nothing scheduled and with one registered component's no-work task
dispatched every cycle, and the task runs delivered in the measured
window. `TASKLOOP_CYCLES` (default 1000), `TASKLOOP_WARMUP` (100) and
`TASKLOOP_HZ` (100) size a run; `TASKLOOP_CSV` appends every sample.

The dtst and ptst tiers boot a real `ApexExecutive` (config-less CLI
boot, cycle-target shutdown) and assert wall-clock spans, so they run
manually on an otherwise-idle host.

## RT Safety

| Function              | RT-Safe | Notes                                                                                                                                                                          |
| --------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `init()`              | No      | Allocates, performs I/O                                                                                                                                                        |
| `run()`               | No      | Lifecycle orchestration: allocates, starts the primary threads, waits on them, joins them and flushes the logs. The task-execution loop it starts is described below the table |
| `shutdown()`          | No      | Takes the control mutex, sets the shutdown request and notifies the waiting threads. The joining and flushing happen in `run()`                                                |
| `registerComponent()` | No      | Modifies registry                                                                                                                                                              |

`run()` ends by joining the executive's threads and then waiting for
every task still running to return, with no bound on how long a task
body takes.

Each cycle of the task-execution loop that `run()` starts does more than
dispatch, so the scheduler's conditions are necessary and not sufficient
for it:

- waits for the clock tick on a condition variable, under the control
  mutex;
- drains pending commands to their components, whose handlers run on this
  thread;
- dispatches the tick's tasks, under the conditions in the
  [scheduler RT-safety summary](../components/scheduler/README.md#rt-safety-summary);
- waits for in-flight tasks up to the end of the cycle's wait, then runs
  the action engine, or skips it when a task is still running;
- formats a log message at debug verbosity 3, and on some of the cycles
  in which the action phase is skipped.

What a cycle costs therefore depends on the scheduler model, the tasks,
the command handlers, the configured actions and the logging verbosity.

This document claims no bound for a cycle; what a configuration
achieves is measured on its target. These run on the task-execution
thread (TaskExecution) as well:

- **`RELOAD_TPRM`.** The component's `loadTprm()` runs on TaskExecution
  between two cycles and reads the payload file there. The time depends
  on the file and the storage and is logged per reload (`load_us`).
- **`RELOAD_LIBRARY`.** The hold and the publication each run on
  TaskExecution between two cycles under the hand-over's mutex. From the
  one to the other, TaskExecution runs no action phase and delivers no
  queued command.
- **Events.** A warning logged from the cycle (a skipped action phase, a
  dropped or skipped dispatch) formats a string and allocates.
- **Pause and shutdown.** A paused TaskExecution parks, and at shutdown
  it leaves its loop; neither is part of a cycle's cost.

## See Also

- `demos/apex_ops_demo/README.md` - Reference demo application
