# Internal-memory load backend design

Status: design audit only. No runtime backend is enabled by this document.

## 1. Purpose and non-goals

Define the boundary for a future resumable CPU load path for PS1 main RAM and
scratchpad. The existing external-device transaction path remains separate.
The synchronous interpreter remains the production path and differential
oracle until every implementation gate is satisfied.

This document does not select new RAM latency values, define DMA visibility of
pending W-buffer entries, change MMIO behavior, or authorize live interpreter
integration.

## 2. Source facts verified in the current branch

### 2.1 Guest-memory address translation

`GuestMemory::translate()` in
`engine/include/nemesis/mips/guest_memory.hpp` is the current memory-map
authority for the RAM/scratchpad implementation:

- KUSEG physical addresses in the range accepted by `physical_address()`
  are accepted.
- KSEG0 and KSEG1 addresses are translated through
  `address & 0x1FFFFFFF`.
- Main RAM occupies the 8 MiB physical window below `0x00800000`, mirrored
  into the 2 MiB backing store with `physical & 0x001FFFFF`.
- Scratchpad occupies physical `0x1F800000..0x1F8003FF`.
- Scratchpad is accepted through KUSEG and KSEG0, but explicitly rejected
  through KSEG1.
- BIOS, MMIO and other unmapped regions are not part of `GuestMemory`.

Any internal-memory request classifier must match this translation exactly.
It must not classify an address as a valid scratchpad transaction merely
because its masked physical address falls inside the scratchpad range.

### 2.2 Existing interpreter arbitration

`CpuBusMemory` in `engine/src/mips/interpreter.cpp` currently:

1. applies W-buffer ordering before a read;
2. drains the whole W-buffer for KSEG1 reads, otherwise drains through the
   newest queued store in the same 64-byte region;
3. uses `GuestMemory::is_scratchpad_address()` for CPU-private read
   readiness, so only mappings accepted by the data-memory map bypass DMA
   arbitration;
4. asks `PsxBus::cpu_bus_available_for(address, true)` for other reads;
5. advances one shared clock cycle at a time while the read bus is unavailable;
6. samples data synchronously through `PsxBus::read8/read16/read32`.

The live DMA controller remains the authority for CPU bus availability.
The new backend must query that policy; it must not create a second arbiter.
The separate `is_scratchpad_instruction_address()` helper remains in the
instruction-fetch path: scratchpad is data-only, so instruction fetches from
its KUSEG/KSEG0/KSEG1 aliases are rejected as instruction bus errors. That
instruction-fetch classification must not be reused for data-memory grants.

### 2.3 Address-classification discrepancy — resolved for the synchronous path

The data-memory classifier is now `GuestMemory::is_scratchpad_address()`,
which follows the same mapping rule as `GuestMemory::translate()`:
KUSEG and KSEG0 scratchpad addresses are accepted, while KSEG1 scratchpad
aliases are rejected. `CpuBusMemory::read_bus_available()` and the generic
CPU bus-wait bypass both use this mapping-accurate classifier.

The branch also contains focused classifier assertions in
`tests/test_mips_bus_execution.cpp` and a DMA4 regression for a cached KSEG0
scratchpad alias. The latest regression commit is
`9b28158663291dae3fc21bfdd880b0598627849c`; its Linux/GCC, Linux/Clang and
Windows/MSVC build and test jobs all passed in workflow `51032599142`.

This closes the previously documented classification discrepancy in the
current synchronous interpreter. It does not create the internal transaction
backend, and it does not yet prove that an invalid KSEG1 scratchpad load has
the correct exception/arbitration behavior under active DMA. Keep that case
in the backend's negative-path test matrix.

### 2.4 Timing is not yet a transaction schedule

`PsxBus::cpu_load_cycles()` currently returns fixed instruction-level
baselines: 1 cycle for scratchpad, 7 for main RAM, 5 for on-die I/O, and 1
for other regions. Its own comment marks RAM refresh stalls, load-shadow
overlap and per-width differences as unmodeled.

In `step_instruction_impl()`, the load executes synchronously before the
instruction-cycle budget is advanced by the outer PS1 bus stepper. Therefore
these values do not define a qualified per-cycle sample edge or a resumable
memory transaction. Do not turn them into a fabricated grant/sample waveform.

## 3. Backend boundary

Use two distinct transaction backends under one architectural load
continuation:

| Backend | Initial scope | Ownership/timing |
|---|---|---|
| Internal memory | Main RAM and valid scratchpad mappings | RAM observes the existing DMA CPU-availability policy; scratchpad is CPU-private only for addresses accepted by the memory map. No DEVn/COM waveform. |
| External device | BIOS and expansion regions | Existing external transaction plan/session, subject to its own timing and strobe qualification. |
| Synchronous-only | MMIO and unqualified regions | Existing synchronous path until access width and read-side-effect semantics are characterized. |

The common architectural continuation may own decoded instruction identity,
PC/next-PC, delay-slot metadata, source snapshots, destination pre-value,
merge semantics, sampled value and retirement state. It must not require an
`ExternalBusTransactionSession` for every backend.

Do not force RAM/scratchpad into `ExternalBusRegion` or construct
`ExternalBusTransactionPlan` values for them.

## 4. Proposed internal request contract

The internal backend request should be a data-only descriptor with at least:

- original virtual address;
- translated physical address and canonical RAM offset where applicable;
- memory class (main RAM or scratchpad);
- transfer width (8, 16 or 32 bits);
- read direction for the first implementation;
- instruction identity and destination/merge context through the common
  `CpuMemoryLoadRequest`.

Address classification must be a pure operation and must fail closed for
unmapped addresses. It must preserve the distinction between the virtual
address used for architectural fault reporting and the translated address
used for backing storage.

The transaction lifecycle should expose separate, testable boundaries:
issued, waiting for eligibility, eligible to sample, sampled exactly once,
completed, and faulted. It must not contain a cycle count unless a hardware-
qualified source defines the meaning of that count. The coordinator must not
read memory, advance peripherals, or grant the bus.

## 5. Cycle-driver responsibilities

A future live driver, not the data-only transaction state, must:

1. apply W-buffer ordering before the transaction becomes eligible;
2. ask the existing bus/DMA controller whether main RAM is available;
3. treat only valid scratchpad mappings as CPU-private;
4. advance exactly one shared clock cycle when blocked;
5. re-evaluate bus eligibility at the existing arbitration boundaries;
6. perform exactly one backing-memory read at the selected sample boundary;
7. preserve the sampled value across suspension and resume;
8. complete the architectural load and commit PC/load-delay effects exactly once.

The shared clock order remains bus/peripherals, HI/LO, then IRQ synchronization.
No subsystem may be advanced twice by both the new driver and the outer
`step_instruction(PsxBus&)` wrapper.

## 6. W-buffer and DMA invariants

Preserve the verified 64-byte CPU read hazard and KSEG1 drain behavior.
Preserve FIFO retirement and the existing rule that CPU stores preceding a
DMA-start register write are committed before DMA starts.

Do not assume that DMA reads see CPU W-buffer stores enqueued after DMA has
started. The current hardware evidence review did not establish that
cross-master visibility contract. Do not add a speculative flush, snoop, or
forwarding rule.

## 7. Required test sequence before live integration

1. **Address classification:** KUSEG/KSEG0/KSEG1 main-RAM mirrors, 2 MiB RAM
   mirroring, valid scratchpad mappings, KSEG1 scratchpad rejection, MMIO and
   unmapped addresses.
2. **Issue purity:** issuing a load does not call `PsxBus::read*`, mutate RAM,
   or advance the shared clock.
3. **Scratchpad access:** valid scratchpad reads complete while DMA owns the
   external bus; invalid aliases do not receive the private-memory bypass.
4. **RAM arbitration:** RAM reads remain pending while the DMA controller
   denies CPU access and become eligible only at a controller-approved
   boundary.
5. **Exactly-once sample:** pause/resume cannot repeat a read or lose a sampled
   value.
6. **W-buffer:** same-64-byte conflicts, unrelated regions, KSEG1 drain and
   queue-full backpressure preserve existing ordering.
7. **Clock ownership:** each elapsed cycle advances bus/peripherals, HI/LO and
   IRQ synchronization exactly once.
8. **Architectural retirement:** load delay, LWL/LWR merge, branch-delay
   metadata, exceptions and interrupt boundaries match the synchronous oracle.
9. **Differential suite:** compare architectural CPU state, RAM, DMA registers,
   timers, IRQ and relevant peripherals across contention scenarios.

### 7.1 Live PSX-bus adapter regression (test-only)

A test-only adapter exercises the generic cycle driver against a real
`PsxBus`, `CpuState`, `CpuSharedClockScheduler` and the same W-buffer
retirement helper used by the production synchronous interpreter:

- The RAM grant callback delegates to
  `PsxBus::cpu_bus_available_for(address, true)`; the test does not implement a
  second DMA arbiter.
- The read-preparation callback delegates to
  `CpuWriteBuffer::prepare_read_ordering()` in
  `cpu_write_buffer.hpp`. The synchronous `CpuBusMemory` adapter now uses
  this same helper for read ordering, KSEG1 full drains, DMA-start ordering,
  and queue-full retirement.
- The reader delegates 8/16/32-bit sampling to the corresponding
  `PsxBus::read8/read16/read32` method.
- During DMA6 OTC, four stores fill the CPU W-buffer. A RAM read whose
  64-byte region contains two of those stores retires the FIFO through the
  newest conflict: the interleaved older store in another region is also
  committed, while the later unrelated store remains queued. The test checks
  the resulting RAM values and shared-clock accounting.
- A subsequent KSEG1 RAM read drains the entire remaining queue, including
  older unrelated entries, and verifies all committed values.
- A valid KSEG0 scratchpad read completes without a DMA grant query or
  shared-clock advancement.

This validates the actual CPU W-buffer ordering algorithm and its integration
with the generic cycle driver against a live `PsxBus`; it does not claim that
DMA observes CPU stores queued after DMA has started. It is still not
production interpreter integration and does not yet exercise a persistent
suspended instruction or synchronous-vs-deferred architectural differential
equivalence.

Validation: workflow `51037855632` passed build and test jobs on Ubuntu/GCC,
Ubuntu/Clang and Windows/MSVC. macOS is intentionally outside the current
validation matrix.

## 7.2 Persistent internal-memory instruction continuation (test-only)

A separate data-only coordinator now composes
`CpuInternalMemoryState` with `CpuInstructionContinuation` in
`cpu_internal_memory_load_execution.hpp`. It is deliberately separate from
`CpuLoadExecutionState`: that existing composite remains the external-bus
load owner and must not be made to pretend that RAM uses DEVn/COM timing.

The coordinator captures and validates:

- decoded load identity and raw instruction word;
- instruction PC, next PC and branch-delay-slot metadata;
- source-register snapshot, old destination value and destination register;
- the pending architectural load value/register carried into the resumed step;
- the original effective address, internal-memory region and transfer width.

Each call to `step_cpu_internal_memory_load_execution()` performs at most one
cycle-driver step. A blocked RAM request returns with the instruction still
suspended; the caller can yield and resume later using the same state object.
After a successful memory sample, the raw value is copied into the instruction
continuation exactly once. Completion uses the existing pure
`transform_cpu_memory_load()` function for sign extension, zero extension and
LWL/LWR merge semantics. The resulting instruction context becomes
`ready_to_resume`; consumption is one-shot and retirement is an explicit
caller acknowledgement after architectural effects have been committed.

The coordinator does not mutate `CpuState`, commit GPR/PC/pending-load effects,
fetch/decode instructions, or decide exception/interrupt boundaries. Its state
is not yet owned by the production interpreter. It is a tested suspend/resume
primitive, not live interpreter integration.

The dedicated test
`tests/test_cpu_internal_memory_load_execution.cpp` covers:
- RAM wait, caller suspension, later grant and single sample;
- retained PC/next-PC and delay-slot metadata;
- prior pending-load metadata and destination snapshot;
- signed-byte transformation and LWR merge transformation;
- one-shot result consumption and explicit retirement;
- cancellation before sampling;
- rejection of misaligned `LH`/`LW` requests before transaction issue, leaving
  the internal transaction and continuation idle with no sample;
- a real `PsxBus` DMA6 OTC contention case with six waiting cycles, seven
  grant checks, one read and exact shared-clock ledger accounting.

Validation: workflow `51039458230` passed build and test jobs on Ubuntu/GCC,
Ubuntu/Clang and Windows/MSVC. macOS remains outside the current matrix.

## 7.3 Synchronous-vs-deferred architectural differential tests

The dedicated internal-load test now also compares the deferred continuation
against the production synchronous `execute_instruction()` path for all seven
implemented load operations:

- `LB`, `LBU`, `LH`, `LHU`, `LW`, `LWL` and `LWR`;
- representative byte offsets, including both unaligned merge directions;
- an existing delayed load in the CPU pipeline;
- both ordinary instruction execution and a load in a branch delay slot.

Each case uses independently initialized `PsxBus` instances with identical
RAM contents. The synchronous path executes the decoded instruction directly.
The deferred path issues the captured request, samples once through the
internal-memory driver, transforms the sample, consumes the staged result and
applies the currently specified retirement contract. The test compares all 32
GPR values, PC, next PC, delay-slot state and pending-load validity/register/
value between the two resulting CPU states.

This is architectural-state differential coverage for the load retirement
contract. It is not yet a cycle-by-cycle equivalence proof: the synchronous
`execute_instruction()` overload is an already-fetched instruction path, and
the deferred harness does not yet compare fetch timing, RAM sample edges,
exception/interrupt arbitration during suspension, or full DMA/peripheral
traces. Those remain separate integration gates.

Validation workflow `51041240089`: Ubuntu/GCC and Ubuntu/Clang build+test
jobs passed. Windows/MSVC was still building at the time this note was added.
macOS remains outside the current matrix.

## 7.4 Guarded architectural commit for completed internal loads

The coordinator now provides
`commit_cpu_internal_memory_load_execution()`, which publishes a ready load
into a live `CpuState` only if the captured execution context still matches:

- current instruction PC, sequential/branch next PC and delay-slot flag;
- source GPR and old destination GPR snapshots;
- prior delayed-load validity, register and value.

A mismatch returns without consuming the continuation or mutating the CPU.
On a match, the helper follows the synchronous interpreter's delayed-load
ordering: advance PC/next-PC, publish the previous pending load, clear the old
pipeline entry, then schedule the newly completed load for the next instruction
boundary. The result is transferred once and the continuation is retired.

The differential harness now exercises this commit helper for all seven load
operations. It also supplies a deliberately modified CPU snapshot and verifies
that the commit is rejected while the continuation remains ready and
unconsumed. The same test then commits against the matching CPU state and
compares the complete GPR/PC/delay-slot/pending-load state against the
synchronous interpreter.

This helper is still a bounded load-retirement primitive, not production
interpreter integration. It does not yet own interrupt/exception boundary
selection or arbitrate whether an interrupt became architecturally serviceable
during the suspended transaction.

### 7.6 Timer 0 interrupt arrival during a suspended internal load (test-only)

A second live-bus regression configures Timer 0 to reset at target 3 and
request its repeat IRQ on each target event. DMA6 OTC holds the main-RAM load
for six shared CPU cycles. The timer therefore reaches its target twice while
the load is suspended; the test checks IRQ4 in I_STAT, the synchronized
COP0 Cause.IP2 state, and the timer counter after the six cycles.

A separate reference PsxBus is configured with the same Timer 0 registers and
advanced by the same six system cycles without the deferred-load coordinator.
The test compares its timer IRQ status/pending state and counter against the
live DMA-contended bus. It then verifies that the load retires once and that
the timer interrupt is recognized at the following ordinary instruction
boundary, with EPC and exception state checked.

This is a focused differential check of the existing Timer 0 system-clock
model under a known six-cycle interval. It does not qualify timer hardware
frequency, dot-clock/HBlank source timing, synchronization modes, every timer
IRQ mode, or every exception boundary. It is not a full peripheral trace
comparison and does not authorize production interpreter integration.

### 7.5 DMA interrupt arrival during a suspended internal load (test-only)

The live PsxBus regression now enables the DMA6 DICR channel interrupt,
DICR master interrupt, the PSX IRQ3 mask and the CPU COP0 IE/IM2 bits before
starting the DMA6 OTC transfer. The internal RAM load is then held across the
controller's six blocked CPU cycles.

The shared-cycle callback synchronizes the live interrupt-controller output
to COP0 Cause.IP2 on every blocked cycle. Once DMA releases the bus, the
deferred load samples exactly once and its guarded commit publishes the
architectural delayed-load/PC effects. The test then calls the ordinary
step_instruction() entry point for the following instruction and verifies
that the pending interrupt is taken there, with EPC equal to that next
instruction address, ExcCode=interrupt, BD clear and the expected exception
vector/status stack.

This establishes a narrow boundary rule for the prototype: an interrupt that
becomes pending while the current load is suspended is reflected in Cause.IP2
but does not discard or restart that in-flight instruction. It is recognized
at the next normal instruction boundary after the load retires.

The regression also builds a synchronous reference CPU and PsxBus. The
reference executes the same delay-slot load through `execute_instruction()`,
then receives the DMA IRQ through its real interrupt controller before
`step_instruction()`. The test compares the post-exception GPR file, PC,
next-PC, delay-slot state and COP0 Status/Cause/EPC against the deferred path.
This validates the narrow architectural boundary outcome; it does not claim
identical DMA/peripheral traces during the load wait.

### 7.7 Internal-load cancellation boundary checks (test-only)

The coordinator regression checks both sides of the sample boundary:

- While a RAM request is still waiting and has not sampled memory, a copied
  continuation can be cancelled cleanly. The original continuation remains
  coherent and can still resume, demonstrating that cancellation itself does
  not fabricate a sample or mutate another owner.
- After the live DMA-contended request has sampled memory, cancellation is
  rejected and the sampled continuation remains coherent. It must proceed
  through transformation and one-shot architectural retirement; an interrupt
  is then recognized at the next ordinary instruction boundary.

These checks define only the load coordinator's local cancellation contract.
They do not yet implement a general exception arbiter for every synchronous
exception class, nor do they permit discarding an already sampled load as if
the memory access had never happened.

Timer 0 has a separate live-bus test: it reaches target while DMA holds the
load, and its IRQ is taken at the next instruction boundary. This covers one
system-clock timer case, not every timer mode or interrupt source.

Remaining gates include synchronous exceptions before a memory sample,
interrupt/exception priority across all instruction classes, full DMA and
peripheral differential traces, and a hardware-qualified RAM sample edge.

## 8. Implementation gates and current decision

- Do not change `CpuLoadExecutionState` to pretend the external dispatcher is
  backend-neutral.
- Mapping-accurate scratchpad data classification is implemented in
  the synchronous path and covered by classifier assertions plus the KSEG0
  alias/DMA regression; keep invalid KSEG1 access as a negative-path test.
- A distinct `CpuInternalMemoryState` lifecycle is now implemented in
  `cpu_internal_memory_transaction.hpp`, with explicit RAM/scratchpad region
  identity, issued/waiting/granted/sampled/completed phases, a one-shot sample
  callback and pre-sample cancellation only.
- Pure lifecycle tests cover exactly-once sampling, retained result delivery,
  retry after a side-effect-free reader failure, cancellation boundaries and
  invalid transitions. The test is registered in the main test executable.
- A shared W-buffer retirement helper is implemented in
  `cpu_write_buffer.hpp`. The synchronous interpreter delegates its existing
  read-ordering, KSEG1 full-drain, DMA-start drain and queue-full retirement
  operations to this helper, preserving the original FIFO retirement and
  write-visible-before-retirement-cycle ordering.
- A resumable internal-memory cycle driver is implemented in
  `cpu_internal_memory_cycle_driver.hpp`. Each transaction has an explicit
  `read_ordering_prepared` state. The driver invokes the caller-supplied
  `CpuInternalMemoryReadPrepare` callback once before its first arbitration
  check; the test adapter delegates that callback to the shared
  `CpuWriteBuffer::prepare_read_ordering()` implementation. Successful
  preparation is retained across waits and sample retries. A failed
  preparation leaves the flag clear so the callback can resume FIFO draining.
  Each blocked RAM step then advances exactly one shared cycle and the next
  call re-queries the grant policy.
- The driver requires an explicit grant callback for RAM and never invents a
  grant. Valid scratchpad requests bypass DMA only after every transferred
  byte passes the data-memory mapping check. KSEG1 scratchpad aliases and
  accesses crossing a mapped-region boundary are rejected.
- Sampling occurs only after grant, exactly once on success. A reader failure
  leaves the transaction granted so a retry does not repeat arbitration or
  advance time; this retry contract is safe only for the side-effect-free
  internal-memory reader.
- Synthetic tests cover blocked-cycle ordering (bus/peripherals, HI/LO, IRQ),
  one-cycle-at-a-time suspension, grant re-evaluation, exactly-once ordering
  preparation, preparation failure followed by retry before arbitration or
  sampling, exactly-once sampling, retry after reader failure, scratchpad
  DMA bypass, and invalid mappings.
  These synthetic tests alone do not prove live DMA behavior or differential equivalence.
- A test-only adapter exercises the driver with a real `PsxBus`,
  `CpuState` and shared scheduler. It delegates RAM grants to
  `PsxBus::cpu_bus_available_for()` and samples through `PsxBus::read*()`;
  the DMA6 OTC regression verifies six blocked cycles, seven grant checks,
  one read, DMA progress, and a valid KSEG0 scratchpad bypass.
- A separate data-only internal-load coordinator now composes the internal
  transaction with the captured MIPS instruction continuation. Synthetic
  tests and a live `PsxBus` DMA6 regression verify suspension across caller
  returns, retained instruction/delay-slot/pending-load metadata, exactly-once
  sampling, shared load transformation semantics, one-shot result delivery
  and explicit retirement.
- The coordinator now has a guarded architectural commit helper for
  completed loads. It validates the captured PC, source/destination snapshots,
  delay-slot state and prior delayed-load entry before publishing the old
  pending load, new pending load and sequential PC updates. Differential tests
  cover all seven load operations and reject a mismatched live CPU snapshot
  without consuming the continuation. Exception staging now rejects a
  load continuation once it has entered the suspended/in-flight phase,
  including before the RAM sample. This prevents an interrupt or later
  exception from replacing an issued load. After sampling, the same rule
  preserves the irreversible read and its result until normal retirement;
  the interrupt is taken at the next instruction boundary. Store exception
  handling remains unchanged. Tests cover unsampled suspended, sampled
  suspended and ready-to-resume load states.
  It also has a test-only live DMA-IRQ boundary regression, but it does not
  own production exception/interrupt dispatch or interpreter integration.
- Only after W-buffer ordering and the remaining differential gates pass
  should the interpreter gain an explicit suspend/resume path.
- Keep MMIO, BIOS/expansion timing and DMA/W-buffer cross-master visibility
  outside the first implementation slice.

**Current verdict:** the internal transaction lifecycle primitive, one-step
cycle driver, persistent instruction continuation and guarded load-retirement
helper are implemented and tested. Differential coverage compares all seven
load operations with the synchronous interpreter, including delayed-load and
delay-slot state, and verifies that a stale CPU snapshot cannot commit. Live
bus tests cover DMA contention and W-buffer ordering. This is not yet
cycle-by-cycle equivalence or production interpreter integration: other timer clock domains/modes, all exception classes, full DMA/peripheral
differential traces and a hardware-qualified RAM sample edge remain open. Phase D remains open.
Linux/GCC, Linux/Clang and Windows/MSVC are the required validation matrix;
macOS remains deferred without removing future portability.

## 9. Phase E production-interpreter integration checkpoint

The active branch now contains two additional production foundations:

- `CpuState` owns a persistent `CpuInternalMemoryLoadExecutionState` that
  is distinct from the external-bus `CpuLoadExecutionState`. Reset clears
  this internal continuation.
- `CpuState` owns a persistent `CpuSharedClockScheduler`, and
  `step_instruction(CpuState&, PsxBus&)` now uses that scheduler rather than
  constructing a fresh scheduler for each instruction call.

A focused CPU-state regression checks that the internal and external load
owners are distinct, that the internal continuation can retain an issued RAM
load, and that reset clears the internal state and scheduler ledger. A
production-entry-point smoke regression executes an ADDIU instruction through
`step_instruction(CpuState&, PsxBus&)` and verifies that the persistent
scheduler ledger advances.

The latest foundation commit at this checkpoint is
`02dcd1bd8d1240e3038e7057fd5ebd520ce3c2ef`. GitHub Actions workflow
`51124867944` completed successfully for Ubuntu/GCC, Ubuntu/Clang and
Windows/MSVC. These tests validate persistent ownership and scheduler reuse;
they do not validate deferred loads through the production interpreter.

### Remaining implementation boundary

The production interpreter still calls the synchronous
`execute_instruction_impl()` load path. `CpuBusMemory::wait_for_read_bus()`
continues to block in a loop, and `step_instruction_impl()` fetches and
decodes from the live PC on each invocation. The internal cycle driver and
load coordinator are not called by that production path.

The next code change must therefore be a single coherent interpreter state
transition, not an isolated `StepResult::waiting` enum addition:

1. At the start of the PS1 bus step, detect a non-idle internal-load
   continuation and resume it without instruction fetch or decode.
2. On a fresh decoded LB/LBU/LH/LHU/LW/LWL/LWR, validate alignment and map
   the complete access to main RAM or valid scratchpad before starting the
   internal transaction. Keep MMIO, BIOS and expansion accesses on the
   synchronous path.
3. Capture the decoded instruction, PC/next-PC, delay-slot flag, source and
   destination snapshots, and prior pending-load pipeline entry exactly once.
4. Apply W-buffer read ordering once, query the existing DMA grant policy for
   RAM, and advance exactly one persistent shared-clock cycle per denied
   grant. Return a waiting result without committing PC or pending-load state.
5. On grant, read the internal RAM/scratchpad value once, retain it across
   calls, transform it with `transform_cpu_memory_load()`, and invoke the
   guarded architectural commit only after the continuation is ready.
6. Retire the continuation and return executed only after the pending-load
   pipeline and PC/delay-slot effects have been published exactly once.
7. Keep exception/interrupt handling at the documented post-retirement
   boundary for an in-flight load. Preserve the existing synchronous exception
   behavior for faults detected before transaction issue.

The implementation must also account for instruction-fetch cycles and
load-cycle baselines: the new transaction driver must own only the cycles it
actually advances, and the outer stepper must not advance those cycles again.
The current fixed `cpu_load_cycles()` values are not a qualified RAM sample
waveform and must not be used to invent one.

### Phase E status at this checkpoint

- Persistent internal-load owner in `CpuState`: implemented.
- Persistent shared scheduler in `CpuState` and production bus-step reuse:
  implemented.
- Production resumable RAM/scratchpad load dispatch and resume: not yet
  implemented.
- Non-blocking `StepResult` contract and no-refetch resume path: not yet
  implemented.
- Full production-path differential tests and CI: pending.

Do not mark Phase E complete until the last four runtime/test gates are
implemented and validated on the required Linux/Windows matrix.
