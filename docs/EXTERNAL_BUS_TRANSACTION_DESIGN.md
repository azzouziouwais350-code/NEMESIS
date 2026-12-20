# External Bus Transaction Design

Status: transaction-shape foundation and pure approximate read estimator implemented; cycle-stepped execution remains design-gated.

## Purpose

Define the transaction boundary needed before CPU accesses to BIOS ROM and other external devices can consume DEVn_DELAY and COM_DELAY. The existing `PsxBus::cpu_load_cycles()` values remain provisional fixed baselines. This document does not claim cycle accuracy and does not change runtime behavior.

## Verified hardware constraints

- DEVn_DELAY registers describe write/read access delays, optional COM0–COM3 phases, bus width, auto-increment and region size. DEV2 at the BIOS-normal value `0x0013243F` selects a 512 KiB, 8-bit region.
- On an 8-bit region, an LW is four byte strobes under one chip-select transaction; a 16-bit region uses two halfword strobes. The strobe count is therefore a function of access width and configured device width, not a constant per instruction.
- COM0 is recovery, COM1 hold, COM2 floating release and COM3 pre-strobe. Their effects are not interchangeable: hold applies to writes, floating release to reads, and pre-strobe changes strobe placement.
- The published 1ST/SEQ expression is explicitly approximate. Its first-access COM0 term is qualified as imperfect, and uncached-RAM execution can add 0–4 cycles. Do not treat the expression as a complete universal timing oracle.
- BIOS LW reference points include 27 cycles with DEV2 `0x0013243F` and COM_DELAY `0x00031125`, and 33 cycles with COM_DELAY `0x0000132C`. These are calibration vectors, not constants to hard-code for every BIOS access or width.
- Direct hardware write/readback measurements show `0xFFFF1125` written to COM_DELAY reads as `0x00031125`. The current model therefore preserves bits 0–17 and reads bits 18–31 as zero. Some reference summary tables describe the upper bits as unused; the measured readback is the stronger evidence for bits 16–17.
- The BIOS changes memory timing during startup. The faster profile is not guaranteed to affect the immediately following fetch; profile activation needs an explicit pipeline/bus boundary rather than an instantaneous mutation of an in-flight transaction.

References:
- https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/
- https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
- https://psx.wiki/hardware/memory-control/
- https://psx.wiki/tests/memctl/

## Transaction contract

The implementation should introduce a bus transaction abstraction shared by CPU data accesses, uncached instruction fetches and cache refills. It must not be a CPU-local delay counter.

### Request

A request must carry, at minimum:

- Bus master (CPU or DMA channel).
- Access intent (instruction fetch, data read, data write, cache refill, or DMA transfer).
- Virtual address and resolved physical address.
- Transfer width (8, 16 or 32 bits) and direction.
- Access region and the relevant DEVn_DELAY/COM_DELAY/DRAM_CTRL profile snapshot.
- Whether the request is a first access or a sequential part of an already granted burst.

Address translation and region selection must happen before timing is calculated. Invalid windows must preserve the correct bus-error/exception behavior; they must not silently fall back to a one-cycle access.

### Grant and ownership

1. A request is issued by the CPU/device.
2. The shared arbiter grants the external bus.
3. The transaction holds or releases ownership according to the device protocol and burst boundary.
4. DMA priority and documented CPU yield windows remain authoritative. A CPU transaction cannot progress while another master owns the bus.
5. Scratchpad and instruction-cache hits are internal paths and must not consume an external-bus grant.

A grant must identify the transaction owner so that CPU writes, DMA, cache refills and device transactions cannot overlap as independent owners.

### Device timing plan

For external devices, derive a sequence of bus strobes from the configured device width:

- 8-bit device: byte strobes.
- 16-bit device: halfword strobes.
- 32-bit wide-DMA mode is a separate DMA configuration and must not be inferred from CPU data width.

Keep first-strobe and sequential-strobe timing separate. Apply only the enabled COM phases and honor their direction-specific effects. The transaction planner should expose its calculated phases for deterministic unit tests; the executor should consume that plan one clock at a time under arbiter ownership.

DEVn_DELAY must be snapshotted for the transaction. A register write during an in-flight access must not retroactively alter already scheduled strobes. The activation boundary for a newly written timing profile must be established from the BIOS timing observation and dedicated tests.

### Sampling and side effects

Separate the following events:

- Request issue.
- Bus grant.
- Chip-select assertion.
- Each read/write strobe.
- Read data sampling or write commit.
- Bus release.
- Transaction completion and CPU result availability.

A read must sample its data and trigger any MMIO read side effect exactly once. A write must become visible at its documented commit point. The result may be retained while the CPU overlaps eligible instructions, but the model must not repeat the underlying bus read when the CPU later retires the pending load.

Sampling time is access-class-specific and remains uncalibrated. Do not assume every read samples at issue or only at final completion.

### Isolated external-bus arbitration foundation

A pure `ExternalBusArbiterState` has been added alongside the waveform
sequencer. It latches one CPU request and up to seven DMA-channel requests,
selects the ready DMA request with the lowest numeric priority (higher channel
number breaks equal-priority ties), and grants the CPU only when no DMA request
is pending. The selected owner remains exclusive until an explicit
transaction-boundary release. A newly arriving higher-priority DMA request
cannot preempt an owner already holding the bus.

This helper is deliberately separate from the live DMA scheduler: it does not
determine device DREQ/readiness, transfer progress, chopping windows, DMA
channel register state, waveform timing, memory effects, or peripheral clocks.
It is an arbitration policy primitive for isolated tests, not yet the single
runtime arbiter for the emulator.


### Grant-to-waveform transaction session

A pure `ExternalBusTransactionSession` now couples an existing arbiter grant
to the one-clock waveform sequencer. A session can begin only when the arbiter
already has a CPU or DMA owner and the transaction plan's master/intent agrees
with that owner. The session snapshots the owner and DMA channel, advances only
while that exact owner still holds the bus, and releases ownership automatically
after the final waveform phase. A request arriving mid-transaction remains
pending and is considered only after the release boundary.

The waveform state also snapshots the complete transaction request identity
(master, intent, direction, region, virtual/physical addresses, width and burst
continuation) plus all four strobe descriptors (byte offset, payload width and
strobe kind), in addition to the complete timing-fragment snapshot. Every
clock-step validates these snapshots before advancing. Mutating any request,
strobe or timing field mid-session is rejected atomically: no clock is consumed,
no waveform progress is changed, and the current owner is retained. The test
suite includes a mid-session strobe-payload mutation regression.

This closes the isolated grant → waveform → release loop for deterministic
tests. It still does not select device readiness, perform memory sampling or
write commits, advance peripherals, model CPU issue/retirement, or replace the
live DMA scheduler. The primitive arbiter uses strict priority and has no
round-robin fairness or starvation bound; callers must not treat it as a
complete hardware arbitration policy.

### CPU load-result lifecycle foundation

A new pure helper, `engine/include/nemesis/mips/cpu_load_transaction.hpp`,
models the CPU-side lifetime of a load result independently from the existing
architectural one-instruction load delay. Its explicit states are
`idle → issued → granted → sampled → completed`. It captures the virtual and
physical address, destination GPR, transfer width, and old destination value
needed by merge loads such as LWL/LWR. The caller supplies the sampled value
only after grant; the helper accepts that sample exactly once and exposes it
only after completion. Consuming the result resets the lifecycle state, while
the caller remains responsible for applying the R3000A architectural load
delay and any LWL/LWR merge operation.

Regression coverage checks invalid destination/width, illegal transition
ordering, duplicate issue, pre-grant and duplicate sampling, premature
completion/consumption, exactly-once result consumption, and preservation of
the old destination value for merge loads.

A pure orchestration helper now binds an issued CPU load to an already
granted CPU external-bus waveform session. It validates master, read intent,
direction, virtual/physical address and transfer width before changing state.
The paired one-cycle advance helper drives only the waveform session. When
the waveform releases the arbiter, the CPU load remains in `granted` with no
sampled value. This is deliberate: the helper does not read memory, trigger
MMIO side effects, select a sampling edge, or claim that waveform completion
is the hardware sampling point. Tests also prove that a mismatched address
cannot acquire the session or mutate either state.

The lifecycle state is now owned by `CpuState` through
`cpu_load_transaction()`, rather than existing only as a temporary local
object. It therefore survives construction/destruction of the
`CpuBusMemory` adapter and can be explicitly cancelled with
`CpuState::cancel_cpu_load()`. A full CPU reset clears it. Regression coverage
checks that the external transaction can be in the granted phase while the
architectural `pending_load` slot remains empty, and that reset returns the
external lifecycle to idle.

This is a lifecycle primitive only. It does not call PsxBus, choose the
hardware sampling edge, perform an MMIO read, arbitrate or release the bus,
advance clocks, model cancellation/exception behavior, or integrate with the
interpreter. In particular, exactly-once state capture is not itself proof
that the underlying MMIO side effect occurs exactly once; the future executor
must call the real read at one qualified sampling edge and retain its result.
The CPU load-result lifecycle also exposes an explicit cancellation
operation for exception/reset paths. It can discard an in-flight result from
any non-idle phase and returns the state to idle. Cancellation is strictly
CPU-side: if an MMIO read has already reached its sampling edge, its peripheral
side effect cannot be rolled back. The future executor must therefore define
the sampling edge and exception boundary together, and must never retry a
sampled MMIO transaction merely because its destination load was cancelled.
Tests cover cancellation from issued, granted, sampled, and completed phases.

Runtime load-shadow remains disabled.

## CPU pipeline integration

The architectural R3000A load delay remains distinct from bus-transfer occupancy:

- The instruction immediately following a load must observe the old destination GPR.
- The loaded value becomes architecturally available according to the existing pending-load rule.
- Independent cached instructions may overlap a slow transfer only when their actual source dependencies permit it and no new external-bus access is required.
- A dependent consumer, another load/store, an uncached fetch or an instruction-cache refill must interlock according to the transaction's remaining bus requirements.
- LWL/LWR read the previous destination value as part of the merge and must retain that dependency.

Use the operation-aware GPR masks already present in `instruction.hpp`; do not infer dependencies from opcode fields alone.

## Interaction with existing subsystems

- **DMA:** one arbiter and one owner at a time. Test DMA already active, becoming eligible mid-transaction, and yielding at supported boundaries.
- **CPU write queue:** queued stores are not yet visible to DMA or CPU reads until their defined retirement point. A same-address read must preserve FIFO ordering. KSEG1 accesses continue to drain the queue as currently modeled.
- **Instruction cache:** cache hits are internal; misses/refills issue external transactions. KSEG1 instruction fetches always require external-bus service.
- **MMIO:** preserve width-specific device semantics and exactly-once read/write side effects.
- **Interrupts/exceptions:** define whether an in-flight transaction completes, is held, or is canceled for each exception boundary. Never resample a side-effecting MMIO register or leave the arbiter locked.
- **Peripherals:** advance clocks from transaction/arbitration time, not by adding an unrelated delay after the instruction. Tests must compare CPU elapsed cycles and peripheral time separately.

## Implementation sequence

1. Add pure region/decode helpers and a transaction-plan type; no runtime behavior change. (Transfer shape, phase selection and per-strobe signal fragments implemented.)
2. Add table-driven tests for DEV2 8/16-bit width, LB/LH/LW strobe counts, read/write direction, COM phase enables, region-size boundaries and first-versus-sequential access. (Shape, phase, waveform-fragment tests, region-size validation, explicit-window decoding, memory-control register integration, CPU address translation and CPU transaction-plan resolution are implemented; cycle-stepped execution remains open.)
3. Add a cycle-stepped waveform sequencer behind a test-only harness. (Implemented for the already-derived strobe fragment; it is not yet a shared-bus executor and has no memory/peripheral side effects.)
4. Validate BIOS reference vectors and uncached-RAM variation without hard-coding the reference totals.
5. Integrate CPU data accesses and instruction fetch/refill paths, preserving architectural load delay and MMIO exactly-once semantics.
6. Add DMA, write-queue, exception and peripheral-clock interaction tests.
7. Enable the path only after the acceptance matrix passes on GCC, Clang, AppleClang and MSVC.

## Implemented transaction-shape foundation

The first non-runtime foundation now lives in
`engine/include/nemesis/mips/external_bus_transaction.hpp`:

- `decode_external_bus_timing_profile()` snapshots the raw DEVn_DELAY and
  COM_DELAY values and extracts the read/write delay fields, COM0–COM3 enable
  mask, individual COM0–COM3 delay nibbles, device-width bit and region-size
  field.
- `make_external_bus_transaction_plan()` validates the request metadata and
  expands an 8/16/32-bit CPU or DMA request into 8- or 16-bit device beats.
- Each beat records its byte offset, payload width and first/sequential
  classification. A request can explicitly continue an existing sequential
  burst.
- The complete raw timing-register values are copied into the plan so a later
  executor can use a stable transaction snapshot.

The planner also exposes a direction-specific COM phase selection: COM0
recovery and COM3 pre-strobe are retained for either direction, COM1 hold is
selected only for writes, and COM2 floating release only for reads. The
selected nibble values are retained individually. This follows the documented
read/write asymmetry of the device strobes.

The planner now also builds a per-strobe waveform fragment with separate
chip-select setup, pre-strobe offset, active strobe width, read floating-release
or write hold interval, inter-unit gap, and post-write recovery. The pulse
width is shortened by COM3 but clamped to at least one cycle. The inter-unit
gap keeps the default one-cycle recovery when COM0 is disabled; when COM0 is
enabled, its programmed recovery is combined with the direction-specific
COM1/COM2 interval and the additional strobe-setup cycle. COM3 contributes its
own inter-unit setup cycle. This preserves the distinct BIOS-read and SPU-read
reference cases rather than treating all COM fields as interchangeable.

This remains a signal-fragment model, not an aggregate CPU access latency.

A separate `ExternalBusWaveformState` clock-stepper now consumes that
fragment one clock at a time. `begin_external_bus_waveform()` validates the
plan/timing direction and strobe sequence, then initializes a private progress
state. `advance_external_bus_waveform_one_cycle()` consumes exactly one clock
per successful call, skips zero-length optional phases without consuming a
clock, advances across the planned device-width strobes, and marks completion
only after the final read release or write recovery phase. Tests cover a
four-byte BIOS read, a four-byte BIOS write, sequential-burst continuation,
invalid direction, and the one-clock-per-call invariant.

This is deliberately a **waveform sequencer**, not the shared-bus executor:
it does not arbitrate CPU/DMA ownership, read or write memory, sample data,
trigger MMIO side effects, advance peripherals, model refresh, or account for
CPU issue/retirement. Its cycle count is only the sum of the supplied waveform
fragment fields and must not be interpreted as measured PS1 access latency.
The live interpreter and `PsxBus` access paths remain unchanged.

The companion `external_bus_region_size_bytes()` helper converts the
DEVn_DELAY address-line field to a byte size and rejects values beyond the
hardware-documented maxima: DEV0 17h, DEV8 0Dh, DEV1 15h and BIOS 16h.
A separate pure helper, `decode_external_bus_region()`, classifies a
physical address against four caller-supplied active windows. It requires
power-of-two sizes, naturally aligned bases, and exactly one matching window;
misses, invalid windows and overlaps fail closed without modifying the output.
`PsxBus` exposes `external_bus_region_for_address()`, which translates a
CPU-visible KUSEG/KSEG0/KSEG1 address, takes a fresh window snapshot, and
classifies the physical address through the pure decoder. It is a classification
helper only: it does not grant bus ownership, calculate wait states, sample
data, or alter live memory access behavior. Tests cover region boundaries,
KSEG aliases, unmapped addresses, and addresses outside the supported CPU
segments. `PsxBus` also exposes `make_external_bus_transaction_plan_for_address()`.
That method resolves the address and active window, selects the corresponding
DEV0/DEV8/DEV1/BIOS timing profile, and constructs a CPU transaction plan with
an immutable copy of the raw DEVn_DELAY and COM_DELAY values. It rejects DMA
intent and invalid intent/direction pairs, and leaves the caller's output
unchanged on failure. The resulting plan contains the physical address,
region, transfer width, first/sequential beat shape, and timing-register
snapshot. This remains planning only: it does not grant bus ownership,
calculate aggregate wait states, sample data, or alter live memory access.

`PsxBus` exposes DEV0_BASE, DEV8_BASE, DEV0_DELAY, DEV1_DELAY, DEV2_DELAY and
DEV8_DELAY registers with BIOS defaults and reset behavior. Its
`external_bus_region_windows()` method takes the current register values and
COM_DELAY, then calls the pure `make_external_bus_region_windows()` helper to
derive a four-window snapshot from DEV0_BASE, DEV8_BASE and the
DEV0/DEV1/BIOS/DEV8 timing profiles. It size-aligns DEV0_BASE, keeps DEV8 at
its observed fixed 1F802000h decode (any other programmed low-24-bit value
disables that window), and uses the fixed 1FA00000h DEV1 and 1FC00000h BIOS
bases. Invalid region-size profiles fail without modifying the caller's
previous snapshot.

The planner deliberately does **not** infer CPU issue/retirement overhead,
uncached-code overhead, refresh stalls, DMA override timing, or the full
ordering/overlap of all bus events. It also does not select byte lanes for
transfers narrower than the device bus, acquire the shared bus, sample data,
commit writes or advance peripherals. The new `PsxBus` resolver performs CPU
address translation and selects the current window/profile, but it does not
turn the plan into a runtime bus transaction. In particular, the BIOS
27/33-cycle observations are not used as constants or as a formula.

`tests/test_external_bus_transaction.cpp` also covers default DEV0/DEV8/DEV1/BIOS
window derivation, DEV0 size-aligned remapping, the fixed DEV8 decode/disable
behavior, and failure atomicity for invalid profiles. `PsxBus` now exposes
DEV0_BASE, DEV8_BASE, DEV0_DELAY, DEV1_DELAY and DEV8_DELAY alongside the
existing DEV2_DELAY register; the four windows are derived from a copied live
register snapshot through `external_bus_region_windows()`. Tests cover KUSEG/
KSEG1 register aliases, fixed high-byte readback, reset values, remapping,
invalid BIOS size rejection, and preservation of an earlier window snapshot. It covers the BIOS-normal 8-bit DEV2
profile, the 16-bit width setting, LB/LH/LW beat shapes, first versus sequential
beats, COM enable and nibble extraction, direction-specific COM1/COM2
selection, strobe pulse width, pre-strobe minimum, read release, write hold,
inter-unit gaps, and invalid metadata. These tests validate deterministic
signal-fragment construction, not a complete cycle-accurate bus.

## Explicit non-goals

- No claim that all DEV0/DEV1/DEV2/DEV4/DEV5/DEV8 devices are fully modeled.
- No universal COM_DELAY formula for every region.
- No hard-coded 27/33-cycle BIOS loads.
- No load-shadow implementation in this design-only change.
- No full PS1 bus-cycle accuracy claim.

## Current implementation status

- DEV2, DEV4, DEV5 and COM_DELAY register state is exposed in `PsxBus`.
- The pure transaction-shape planner, register-profile decoder, direction-specific COM phase selection, per-strobe waveform-fragment builder, isolated one-clock waveform sequencer, DEVn_DELAY region-size validation, explicit-window physical region decoder, pure DEV0/DEV8/DEV1/BIOS window snapshot derivation, PsxBus memory-control register exposure, translated CPU-address-to-region classification, and CPU address-to-transaction-plan resolver are implemented and covered by tests; they do not alter runtime bus behavior.
- COM_DELAY retains bits 0–17 based on direct hardware readback evidence.
- `cpu_load_cycles()` still uses provisional fixed classes for scratchpad, on-die I/O and main RAM; BIOS timing remains a one-cycle fallback.
- The interpreter performs synchronous memory reads and advances bus/peripherals after instruction execution. This is not yet a safe transaction executor.
- Load-shadow remains gated by `docs/CPU_BUS_TIMING_AUDIT.md`.


## Published 1ST/SEQ read estimator (approximation only)

The pure helper `make_external_bus_read_timing_estimate()` evaluates the
published PSX-SPX first-access and sequential-access approximation for reads.
It calculates the number of device-width accesses, exposes 1ST and SEQ
separately, and accepts uncached-execution overhead only as an explicit
0..4-cycle input. It does not silently choose that overhead.

Regression vectors:
- DEV2 `0013243Fh`, COM_DELAY `00031125h`, 8-bit BIOS LW: 1ST=7,
  SEQ=6, base bus estimate=25; an explicitly supplied +2 execution overhead
  yields 27.
- Same DEV2 with COM_DELAY `0000132Ch`: 1ST=9, SEQ=8, total=33.
- 16-bit device word access: two device accesses, not four.

The reference calls its equation approximate and specifically warns that the
COM0 contribution to 1ST does not hold as written in all measured cases.
Therefore this helper is a **read-side estimate**, not a cycle-accurate bus
executor. COM1 write timing, sampling/commit edges, refresh, DMA overrides,
profile activation delay, and arbitration are deliberately excluded. It does
not modify the live interpreter or `PsxBus::cpu_load_cycles()`.

Source: https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/
and https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/.

### Timing-fragment evidence

The isolated waveform state captures the strobe count, direction, and complete
per-strobe timing fragment when a transaction begins. Every clock-step call
checks that the caller still supplies the same transaction shape and timing;
a mid-flight change is rejected without consuming a cycle or mutating state.
This prevents a live memory-control register update from silently changing
the duration of an already-started transaction. It remains a pure sequencer:
there is no arbitration, memory sampling, write commit, or peripheral update.

The waveform fragment follows the signal descriptions and measured examples in
[PSX-SPX Memory Control](https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/):
/CS setup precedes /RD or /WR; the active pulse begins after COM3 and is
shortened by the same amount (minimum one cycle); COM1 holds writes; COM2
extends reads; COM0 contributes to inter-unit recovery; and COM3 contributes
the documented extra inter-unit setup cycle. The builder intentionally exposes
these components instead of presenting their sum as a universal CPU latency.


## Live interpreter integration audit

The current `CpuBusMemory` adapter in `engine/src/mips/interpreter.cpp` was inspected before enabling the transaction lifecycle in the interpreter. The audit confirms the following live behavior:

- `read8`, `read16` and `read32` synchronously call `prepare_read()` and then `PsxBus::read*()`. The memory/MMIO value and any read-side effect therefore occur during instruction execution, not at a later waveform sample edge.
- `step_instruction(PsxBus&)` advances peripheral/bus clocks after `step_instruction_impl()` has executed the instruction. A fixed `cpu_load_cycles()` estimate is currently used to account for load latency; it is not driven by `ExternalBusTransactionSession`.
- Instruction fetches may be satisfied by the instruction cache. Cache misses/refills and KSEG1 fetches use the memory adapter, so a future pending data transfer must distinguish internal cache hits from external instruction-bus requests.
- The architectural one-instruction load delay is committed separately at the end of instruction execution. Any transaction executor must preserve that ordering and must not schedule a second read when the retained bus result becomes architecturally available.
- `LWL`/`LWR` need the old destination GPR for merge semantics; a deferred result must retain that old value from issue through completion.

This audit identifies a concrete integration blocker: the existing memory interface returns the loaded value synchronously, while the proposed external-bus session is clock-stepped and has no sampling callback. Calling the current `PsxBus::read*()` at issue and later replaying it at sample would duplicate side effects; calling it only after the waveform would require restructuring instruction execution so the load can suspend and resume without losing the decoded instruction, exception context, or pending architectural load state.

**Gate:** do not connect `CpuLoadTransactionState` to live `CpuBusMemory::read*()` yet. First introduce a resumable CPU memory-operation result (success / pending / fault), define how the instruction remains suspended across cycles, and qualify a single read-sampling callback per access class. Then test MMIO side effects exactly once, instruction-fetch/cache interactions, load-delay consumers, LWL/LWR merge, DMA ownership, W-buffer ordering, interrupts and exceptions. Until that gate is satisfied, the existing synchronous path remains authoritative and load shadow remains disabled.

### Resumable CPU memory-load operation contract

A pure continuation-state contract now exists in `engine/include/nemesis/mips/cpu_memory_operation.hpp`. It captures the issuing instruction PC and word, effective virtual address, destination GPR, old destination value, access width, merge-load flag, sequential PC, branch-delay-slot state, and any prior architectural pending-load latch (valid bit, destination, and value). Its explicit phases are `idle → issued → pending → completed`, with a separate `faulted` terminal path.

The interface separates:
- issue-time capture of instruction identity and merge context;
- transition to a pending memory service;
- exactly-once delivery of a sampled value by the future executor;
- separate completion-result and fault consumption;
- cancellation of CPU-side continuation state.

Loads targeting `$zero` remain valid requests because the memory access itself can have observable behavior. Width validation accepts byte, halfword, or word operations. The helper is deliberately independent of `CpuLoadTransactionState`: the latter models the external bus grant/sample lifecycle, while this new state preserves the suspended instruction's architectural continuation. Neither helper currently drives the live interpreter or calls `PsxBus`.

Tests cover pending/resume, duplicate transitions, exactly-once result delivery, preservation of LWL/LWR merge context, separate bus-fault consumption, invalid widths, duplicate issue, and cancellation. This is a state-contract milestone, not proof of resumable interpreter execution. The next integration still requires a dispatcher that can suspend before architectural retirement, retain exception/branch-delay context, and resume without decoding or issuing the memory side effect twice.

### Persistent CPU continuation state

The resumable `CpuMemoryLoadState` is now owned by `CpuState`, alongside (but separate from) `CpuLoadTransactionState`, the architectural pending-load latch, the instruction cache, and the W-buffer. It survives adapter lifetimes and is cleared by CPU reset. Accessors expose the state and explicit cancellation without coupling it to `PsxBus`.

A CPU-state regression starts a load continuation, moves it to `pending`, verifies it remains pending while the separate external bus transaction is granted, and verifies reset clears both state machines. This establishes ownership/lifetime only. It does not yet suspend `step_instruction_impl()`, preserve an in-flight decoded instruction in the dispatcher, or make the live interpreter return a pending result.


The continuation contract now carries the dispatcher context needed to resume the same instruction: `next_pc`, `in_delay_slot`, and the prior architectural pending-load latch. Its regression verifies these fields survive issue → pending → sampled completion → consume. The issue helper also rejects an out-of-range saved GPR or a supposedly valid prior pending load targeting `$zero`. This is still a data contract; the interpreter does not yet expose a `pending` step result or retain a decoded instruction in a live dispatcher.


### Dispatcher suspension and retirement protocol

The next interpreter integration is constrained to the following split-phase protocol. This is a design contract, not enabled runtime behavior.

1. **Preflight without side effects.** Decode once; validate privilege, alignment, effective address, access width, and destination. Capture the old rt value for merge loads, the current/next PC pair, delay-slot flag, and prior architectural pending-load latch. A preflight fault enters the existing exception path before any bus request.
2. **Issue exactly once.** Create the CpuMemoryLoadRequest and external-bus request from the same captured effective address and access class. Do not call PsxBus::read* at this stage. The dispatcher records the decoded instruction and continuation in persistent CPU state.
3. **Wait without retirement.** While the bus waveform is active or arbitration is unavailable, the step result is pending. The instruction must not advance PC, commit the previous delayed load, schedule a new delayed load, update GPRs, or execute its MMIO read again. Peripheral clocks advance from the shared scheduler.
4. **Sample once.** A region-specific sampling callback performs the one real memory/MMIO read at its qualified sample point and stores the returned value in the continuation. A bus fault stores a fault result instead. No later phase may call the read callback again.
5. **Resume and retire once.** Resume the saved decoded instruction with the captured sample injected as its load operand; do not re-decode mutable memory and do not route the load back through CpuBusMemory::read*. Execute the normal architectural load-delay ordering: source operands see pre-instruction GPR state, the previous pending load commits at the existing retirement point, and the newly loaded value becomes the next pending load. For LWL/LWR, merge against the saved pre-issue destination value.
6. **Exception and interrupt boundary.** A sampled bus fault is converted to the corresponding exception once, with the original instruction PC and delay-slot context. Interrupts arriving during a pending transfer must be latched and handled only at a hardware-validated architectural boundary; they must not discard a granted transaction or cause its read side effect to repeat. The exact interrupt-vs-delay-slot boundary remains an explicit hardware-validation item.
7. **Cancellation/reset.** Reset may discard CPU continuation state only while also resetting/cancelling the associated bus session consistently. A normal exception must not silently cancel a sampled MMIO operation or replay it after vectoring.

**Required implementation seam:** split the current instruction executor into (a) an operand/preflight stage, (b) a side-effect-free execution/retirement stage that accepts a supplied load value, and (c) a dispatcher-owned pending result. Keep the existing synchronous path as the reference path until both paths pass differential tests. Do not introduce a public StepResult::pending until a caller can safely preserve and resume the operation.

**Differential regression gate:** for every load opcode and each relevant region, compare synchronous and resumed execution for final GPRs, pending-load latch, PC/next-PC/delay-slot state, COP0 exception state, bus/MMIO read count, and elapsed CPU/peripheral cycles. Include load→dependent ALU, load→independent ALU, load→branch delay slot, load→store, LWL/LWR, $zero destination, interrupt arrival during wait, bus fault, I-cache hit/refill, DMA ownership handoff, and W-buffer same-address ordering. The MMIO read counter must be exactly one on both successful and faulting paths where hardware performs a read.


### Pure load-result transformation seam

The interpreter now uses `cpu_memory_load_transform.hpp` to separate the pure MIPS load-result transformation from the memory read itself. The helper accepts an operation, original effective address, already-sampled value, and pre-issue destination value. It handles LB/LBU sign/zero extension, LH/LHU alignment and extension, LW alignment, and LWL/LWR merge masks. It performs no memory access, CPU mutation, bus arbitration, or cycle advancement.

The synchronous interpreter remains the only execution path: it performs the existing read once, then calls the pure transform helper and schedules the architectural delayed load as before. Regression vectors cover all seven load forms, four merge offsets, sign extension, alignment rejection, and rejection of non-load opcodes. This is a safe factoring seam for a future resumed path, not yet a live suspension implementation.


### Load destination `$zero` semantics

A CPU load whose destination is GPR `$zero` still performs its memory transaction and any read-side device effect. The transaction lifecycle therefore accepts destination register 0 and returns the sampled value tagged with destination 0; architectural retirement discards the GPR write. Rejecting register 0 at issue would incorrectly suppress MMIO reads and other bus-visible effects. Regression coverage now verifies issue, grant, sample, completion, and consumption for a `$zero` destination.


### Side-effect-free load preflight capture

A pure preflight helper now exists in `cpu_memory_load_preflight.hpp`. Given the current CPU state and one already-decoded instruction, it computes the effective address and captures the instruction PC/word, destination GPR and its old value, transfer width, LWL/LWR merge flag, next PC, delay-slot flag, and prior architectural pending-load latch. LH/LHU and LW alignment faults are identified before output is modified; non-load instructions are reported separately.

The helper does not mutate CPU state, read memory, issue a bus request, or advance clocks. Tests verify complete context capture, LWL unaligned acceptance, halfword/word alignment rejection with output preservation, and non-load rejection. This establishes the preflight half of the dispatcher seam; the existing interpreter still uses its synchronous execution path.


### Prepared-load to bus-transaction binding

`begin_cpu_load_transaction_from_memory_request()` now connects the side-effect-free architectural preflight request to a resolved external-bus plan. It verifies CPU ownership class, data-read intent, read direction, exact virtual address, and width compatibility before creating the bus-side load transaction. The physical address is taken from the resolved plan rather than recomputed independently, preventing virtual/physical translation drift between the CPU continuation and bus request.

The helper only creates an `issued` transaction state. It does not request or grant the bus, start a waveform, sample memory, or change CPU architectural state. Regression coverage verifies a BIOS word-load binding, physical address propagation, preservation of destination merge context, and atomic rejection of mismatched addresses and invalid widths. The next step is a dispatcher that owns both persistent states and can suspend/resume an instruction; live interpreter integration remains disabled.


### Atomic CPU load pipeline issue

The helper `begin_cpu_memory_load_pipeline()` now creates the architectural continuation and corresponding bus-side load transaction as one atomic operation. It validates both destination states are idle, builds temporary states, validates the preflight request against the resolved bus plan, and publishes both states only after both preparations succeed. A mismatched address or invalid request therefore cannot leave the CPU continuation issued while the bus transaction remains idle (or vice versa).

Tests verify both states enter `issued` together and that a rejected address mismatch leaves both untouched. This is still a pure issue-time state transition: arbitration, waveform start, memory sampling, instruction suspension, and runtime interpreter behavior are not connected.


### Paired load-pipeline progression

The CPU continuation and bus transaction now have explicit paired transition helpers. After a CPU bus grant, `mark_cpu_memory_load_pipeline_pending()` moves the architectural continuation to pending only when both sides agree on virtual address, destination register, old destination value, and LWL/LWR merge mode. `sample_cpu_memory_load_pipeline()` accepts exactly one caller-supplied bus sample and rejects duplicate samples. Once the waveform lifecycle reaches completed, `complete_cpu_memory_load_pipeline()` accepts the operation-specific transformed value. Finally, `consume_cpu_memory_load_pipeline()` atomically returns both the transformed architectural result and the original raw bus sample, resetting both states together.

The paired API performs no memory access, waveform stepping, bus arbitration, transform selection, CPU register write, PC update, or architectural load-delay retirement. It establishes ordering and correlation contracts for a future dispatcher. Tests cover the full state progression, raw-versus-transformed value separation, exactly-once sampling, paired consumption, and mismatch rejection without partial state advancement.


The paired lifecycle also exposes `cancel_cpu_memory_load_pipeline()` for exception/reset cleanup. It clears both CPU-side halves together and refuses an already-idle pair. It explicitly does not roll back a read-side MMIO effect after sampling and does not release an external arbiter/session owner; those remain the responsibility of the future dispatcher. A regression cancels after a sample and verifies both states return to idle without implying the peripheral read was undone.


A pre-sample failure path is now explicit through `fault_cpu_memory_load_pipeline()`. It requires matching issued/pending CPU and issued/granted bus states, rejects a fault after a sample has been captured, moves the architectural continuation to `faulted`, and discards the bus-side request atomically. The fault is consumed separately for exception dispatch. This helper does not decide the architectural exception vector or COP0 updates; it only prevents a failed transfer from producing a fabricated load value. Tests cover a granted but not-yet-sampled request and verify the fault survives while the bus state returns to idle.


### Persistent CPU load dispatcher seam

`engine/include/nemesis/mips/cpu_load_dispatcher.hpp` now composes the architectural continuation, bus-side load state, and external-bus waveform session into one `CpuLoadDispatcherState`. Its issue operation publishes both load states atomically. Session start requires an already-granted CPU arbiter owner and moves both halves to pending/granted together. The dispatcher can capture one assembled read value only while the final active read strobe is in progress; the caller still supplies the hardware-qualified edge and value. The waveform continues after sampling and releases ownership only at its legal completion boundary. The architectural transform and paired result consumption are permitted only after the waveform has completed and the sample is valid.

The dispatcher is intentionally not connected to `step_instruction_impl()` or `CpuBusMemory`. It performs no memory/MMIO read, no CPU register/PC mutation, no instruction decode, no peripheral advancement, and no timing-profile calibration. It also refuses to cancel an active waveform: active ownership must reach a legal bus boundary first. Tests cover issue, CPU grant, session start, final-strobe sample exactly once, waveform completion, ownership release, separate transformed/raw results, paired consume, and pre-grant cancellation. This is the first composed dispatcher seam, not yet a runtime interpreter replacement.
