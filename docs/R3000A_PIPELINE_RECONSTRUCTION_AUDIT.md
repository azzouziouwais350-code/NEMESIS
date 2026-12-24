# R3000A Pipeline Reconstruction Architecture Audit

## Status

This is an architecture audit and migration plan. It does not claim that the
current interpreter is a cycle-accurate five-stage pipeline, and it makes no
production-code changes.

## Verified current architecture

[V] The current CPU execution path is instruction-at-a-time:

- `step_instruction_impl` reads the architectural `CpuState::pc()`.
- It validates the fetch address, fetches one word through the instruction
  cache, checks pending interrupts, decodes the word, evaluates COP0 debug
  events, and then executes the decoded instruction.
- `execute_instruction_impl` computes instruction effects and publishes
  architectural state at the end of the instruction.
- Branches update `pc`, `next_pc`, and delay-slot metadata at retirement.
- `CpuState` stores architectural PC/next-PC and one branch-delay context;
  it does not store independent IF, RD, ALU, MEM, or WB latches.
- The deferred-load continuation captures one decoded instruction, its
  operands, address, sampled value, staged effects, and exception state. It is
  a resumable transaction boundary, not a general five-stage pipeline.
- The shared clock scheduler advances bus/peripheral and HI/LO time after the
  eager instruction path or during deferred work. It does not itself represent
  pipeline occupancy or forwarding.

## Consequences

[V] The current representation can model architectural delay slots, load
interlocks, bus stalls, instruction-cache refill timing, and selected
instruction latencies. It cannot directly answer questions that require
simultaneous in-flight instruction identities or operand snapshots.

In particular, deriving the next three dynamic instruction addresses by
adding four to a PC is not sufficient when a branch or jump is already in an
unretired fetch/decode/execute stage. Fetching future words speculatively from
the interpreter would also be unsafe: instruction fetch may touch the bus,
incur cache/refill latency, or fault, and decoding a future branch without its
correct operand snapshot cannot determine its eventual target.

## Proposed pipeline model

[R] Introduce an explicit, fixed-size pipeline state owned by `CpuState`,
separate from architectural registers and from the existing deferred bus
transaction:

- IF: fetch request/address and fetch result state.
- RD: instruction word, decoded operation, PC, and captured source-register
  values.
- ALU: operation and operand snapshot, computed result/address, branch
  decision, and target.
- MEM: memory request/result state, byte enables, and bus ownership/stall
  metadata.
- WB: staged architectural effects awaiting retirement.

Each latch must have an explicit valid bit and instruction PC. A bubble is an
invalid latch, not a fabricated NOP. A stalled stage must retain its complete
latch unchanged until its downstream resource is available.

The pipeline must distinguish:
- instruction identity and age;
- architectural retirement from speculative/intermediate work;
- synchronous exception detection from exception publication;
- bus request ownership from pipeline-stage occupancy;
- branch resolution from delay-slot execution;
- a completed memory sample from a memory request that is merely pending.

## Migration sequence

1. **State-only foundation.** Add a data-only pipeline-latch type and
   invariants. Do not route execution through it yet. Test reset, bubble,
   valid-latch movement, and stable hold under stall. The first state model
   now exists in `cpu_pipeline_state.hpp`, is owned by `CpuState`, and exposes
   explicit stage latches, `advance_one_cycle`, `hold_one_cycle`,
   `clear_stage`, and `reset`. `hold_one_cycle` preserves every latch exactly;
   the caller remains responsible for advancing the external clock and bus.
   The model does not yet schedule or resolve stalls itself.
2. **Shadow tracing.** Populate pipeline metadata alongside the existing
   interpreter for a restricted instruction subset. Compare the shadow
   retirement stream with the existing architectural result. No second fetch,
   memory access, or side-effecting decode is permitted.
3. **Fetch/decode boundary.** Move instruction fetch and decode into explicit
   IF/RD progression while preserving the existing interpreter as the
   reference backend. Validate cache refill, fetch faults, and interrupts.
4. **Execute/branch boundary.** Introduce operand snapshots, forwarding and
   branch resolution with delay-slot tests. Preserve exact load-delay and
   exception metadata.
5. **Memory-stage integration.** Attach the existing resumable load and bus
   transaction owners to MEM. A stall must not duplicate a bus access or
   publish a load/store early.
6. **Retirement and exceptions.** Publish GPR, HI/LO, COP0, PC, and memory
   effects only at the validated retirement boundary. Flush younger work on
   exceptions using explicit instruction age and branch-delay metadata.
7. **Differential qualification.** Run the same instruction traces through
   the legacy interpreter and the pipeline backend; compare architectural
   state, memory, exceptions, bus transactions, and cycle ledgers.
8. **Backend promotion.** Only after broad differential and hardware-backed
   timing coverage should the pipeline backend replace the instruction-at-a-
   time path.

## Non-negotiable invariants

- No speculative MMIO, DMA-register, BIOS, or external-bus reads.
- No duplicated memory sample when a stage resumes after a stall.
- No store becomes externally visible before its defined commit point.
- No GPR/COP0/HI/LO result is published twice.
- Exceptions preserve EPC, Cause.BD/BT, BadVAddr, Status stack, and debug
  metadata for the correct in-flight instruction.
- A branch's delay slot and its dynamic successor remain distinct.
- Existing production behavior remains available until differential evidence
  justifies changing it.

## First implementation boundary

[V] The state-only pipeline foundation is implemented on the working branch:

- `CpuPipelineLatch` carries an explicit valid bit, instruction identity,
  operand snapshots, ALU/memory/branch metadata, and a staged writeback value.
- `CpuPipelineState` owns five fixed stage latches, supports reset and explicit
  bubble insertion, advances latches one stage per requested modeled cycle,
  and preserves all latches during an explicit hold cycle.
- `CpuState` owns the pipeline state and clears it during reset.
- State tests cover the initial bubbles, stage isolation, one-cycle movement,
  explicit stage clearing, and reset.

The first non-invasive shadow-observer slice is now present in
`step_instruction_impl`: immediately after the interpreter's existing
instruction fetch and decode, it records the current instruction in the RD
latch, including its PC, raw word, operation-derived GPR read/write masks,
source register identifiers, and pre-execution source snapshots. This uses
the already-fetched word and existing `CpuState` register reads; it performs
no second fetch, memory access, speculative decode, or architectural write.
The observer clears the other four latches so the state cannot be mistaken
for five simultaneously occupied pipeline stages.

The observer now also records the outcome of that same authoritative
execution in the RD record: successful execution, the resolved branch-taken
flag/target, and the GPR writeback value. Delayed loads are explicitly marked
as pending writeback and their sampled value is recorded without committing
the destination GPR early. The observation occurs only after the interpreter
has completed the operation; it does not reevaluate branches, repeat memory
accesses, or publish architectural state.

Tests cover an ALU result, a pending LW result (including the unchanged
architectural destination register), and a taken branch target. This remains
a **single-instruction shadow trace**, not a cycle-stepped pipeline: it does
not yet model IF/RD overlap, stage occupancy across cycles, forwarding,
independent ALU/MEM/WB progression, retirement queues, or pipeline stalls.
The interpreter remains authoritative and its instruction ordering and
timing are unchanged. The other four stage latches remain bubbles.

## Decision

Do not replace the interpreter in one step. Build a shadow pipeline in small,
testable slices, retain the current interpreter as the reference, and promote
the new backend only when equivalence and timing evidence are available.

## Adjacent RAW dependency observation

[V] The interpreter shadow observer now retains metadata for the immediately
preceding instruction that completed successfully. It records that instruction's
resolved successor PC, GPR write mask, destination register and whether its
result was still pending load writeback.

[V] When the next fetched instruction is exactly that resolved successor, the
observer intersects the previous write mask with the current decoded read mask.
The resulting register mask identifies an adjacent read-after-write (RAW)
relationship. Register zero is excluded. A separate flag identifies a RAW edge
whose producer was a pending load; the current instruction's captured source
snapshot therefore remains the architecturally visible pre-load value, while
the interpreter commits the older load at its normal boundary.

[V] Regression coverage includes ALU-to-ALU dependency, an independent
instruction, load-to-use with the normal delayed-load behavior, and exclusion
of writes to r0. The observer uses the existing decoded metadata and architectural
state only; it performs no additional fetch, memory access, register write,
forwarding, or stall insertion.

[H] This adjacent-instruction relation is useful input for a later pipeline
model, but it does not establish cycle-level RAW hazard timing. It does not
identify forwarding paths, interlock duration, or dependencies between
simultaneously resident pipeline stages. Those require the staged R3000A
pipeline and hardware-qualified timing tests.

### Control-flow-aware adjacent RAW coverage

[V] A JAL regression now exercises two consecutive RAW relationships across
control flow. The first is the JAL link-register write to an instruction in
its delay slot. The second is the delay-slot instruction's result consumed at
the resolved jump target. The test verifies the architectural link value,
the dependency register masks, source snapshots, and the actual target PC.

[V] This confirms that the observer uses the interpreter's resolved successor
address rather than assuming every instruction is followed by PC+4. It does
not independently decode or predict the jump, and it does not add a fetch.

[H] This is still an adjacent architectural-step trace, not evidence of
cycle-level bypass timing. JAL/JALR link forwarding, branch operand timing,and the exact R3000A interlock schedule remain separate hardware-qualification
items. Conditional taken/not-taken branch paths and exception-boundary
history invalidation also remain to be covered before promoting the observer
to a pipeline timing model.

### Conditional branch successor coverage

[V] Added paired BEQ cases for both outcomes. Each case writes a GPR in the
delay slot and immediately consumes that value at the interpreter-resolved
successor: the branch target when taken, or the fall-through address when not
taken. The test checks the actual PC, result value, RAW register mask and
source snapshot.

[V] Together with the JAL case, the shadow observer is now tested across
conditional taken/fall-through paths and an unconditional linked jump. It
follows the interpreter's resolved control flow without speculative fetches.

[H] This does not yet test every control-transfer class or exception entry
boundary. In particular, JALR, JR, BC0F/BC0T and exceptions between a producer
and its expected successor still need explicit history-continuity tests.


### Indirect control-transfer successor coverage

[V] Added execution-level shadow-observer regressions for both JR and JALR.
The JALR case verifies the link-register dependency in its delay slot and a
second RAW edge from the delay-slot result at the resolved indirect target.
The JR case verifies that the delay-slot producer remains adjacent to the
instruction at the resolved register target.

[V] Both fixtures use the interpreter's actual resolved target and assert the
architectural destination values. No target prediction, speculative fetch,
additional memory access, or pipeline timing behavior is introduced.

[H] This expands control-flow continuity coverage, but does not qualify
cycle-level indirect-branch operand timing, target-generation latency, or
forwarding/interlock behavior.

### COP0 conditional branch successor coverage

[V] Added execution-level observer regressions for the PlayStation COP0
condition branch pair. With CU0 enabled, BC0F follows its taken target and
BC0T follows its fall-through successor; both execute the delay-slot producer,
and the resolved successor consumes that result. The tests assert the actual
successor PC, architectural result, RAW mask, and source snapshot.

[V] This is consistent with the interpreter's existing PS1 COP0 condition
input model (hardwired false). It does not claim general R3000A COP0 condition
behavior or qualify branch resolution timing.

[H] No independent hardware trace is available here to establish cycle-level
BC0 branch operand timing or forwarding/interlock behavior.

### Exception-boundary RAW history invalidation

[V] Successful general and debug exception entry now flushes all shadow
pipeline stage latches and invalidates the retained adjacent-instruction
history. These are observer-only records: clearing them does not alter
architectural registers, exception vectors, pending bus ownership, or
instruction timing. A handler instruction therefore cannot inherit stale
decode/fetch observations or be misclassified as the sequential successor of
the interrupted instruction, even if its address happens to match that
successor.

[V] A regression seeds a pending producer record, enters a delay-slot address
exception, and verifies that the normal EPC/Cause/Status/BadVAddr behavior is
preserved while the shadow history is invalidated.

[H] This closes the exception-entry stale-history case for the current
instruction-at-a-time observer. It does not model flushing younger in-flight
instructions because the current shadow state still has no overlapping
pipeline occupancy.

### Interrupt and deferred-load continuation boundaries

[V] The ordinary instruction path checks the pending COP0 interrupt after
instruction fetch and before decode. Interrupt entry uses the common
`raise_exception` path, which clears the retained adjacent-instruction
history. General and debug exception entry likewise clear that history.

[V] The bus-backed internal-load continuation is resumed outside
`step_instruction_impl`. Its successful guarded commit now publishes the
original instruction's decoded GPR write mask, destination register, resolved
successor PC, and pending-load status into `last_completed_instruction`.
Publication occurs after architectural commit, not while the transaction is
waiting or while a failed guarded commit is being retried.

[V] The continuation regression checks the resumed load's producer metadata,
including the pending writeback, and verifies that a second commit attempt is
rejected without changing the recorded history. The existing live-bus tests
also exercise delayed completion and an interrupt becoming pending while the
load is suspended.

[V] An end-to-end adjacent-consumer regression now resumes a bus-backed
load, executes its actual successor through the live PsxBus path, and verifies
that the successor's shadow decode records the RAW edge from the pending-load
producer. The fixture checks the dependency mask, the pending-load marker, and
the source snapshot: the consumer observes the architecturally required old
GPR value, while the delayed load's new value is committed at its normal
boundary. The resumed continuation's guarded commit remains exactly-once.

[H] This validates observer continuity across this specific bus-backed load
continuation and its immediate successor. It does not qualify cycle-level
forwarding, stall duration, all interrupt interleavings, or every continuation
backend. Those remain separate test targets before any pipeline execution
semantics are introduced.

[V] The architectural interrupt boundary is now covered on both sides of a
conditional branch outcome. The taken-branch fixture verifies `Cause.BD` and
`Cause.BT`, with `TAR` identifying the taken target context; the untaken-branch
fixture verifies `Cause.BD` remains set while `Cause.BT` stays clear and the
pre-existing `TAR` value is preserved. Both tests recognize the enabled PS1
interrupt before executing the delay-slot instruction, verify that its GPR
side effect has not occurred, and check exception entry clears the shadow
pipeline state and completed-instruction history.

[H] These are interpreter-level architectural boundary regressions. They do
not establish the exact interrupt sampling cycle of physical R3000A hardware,
nor do they qualify interrupt arrival at every internal-memory continuation
phase.

### IF/RD boundary audit — current interpreter observer

[V] The current `step_instruction_impl` path has one authoritative instruction
fetch. It first validates privilege, alignment, and the PS1 scratchpad fetch
restriction, then calls `InstructionCache::fetch` once with the current
architectural PC. The fetched `word` is passed directly to `decode(word)`.
The shadow RD record stores that same PC and raw word. There is no second
instruction-memory read or shadow-only decode.

[V] The ordering is significant: fetch faults are raised before decode;
pending interrupts are checked after the fetch has completed but before
decode; and the RD observer is populated only after the interrupt check and
decode. Consequently, a fetch fault or interrupt does not leave a newly
observed RD instruction. The common exception-entry path clears observer
stages/history. A debug breakpoint detected after RD observation enters the
debug exception path, which also clears the observer state.

[V] The observer captures the decoded GPR read/write masks and source-register
snapshots from the existing `CpuState`. The interpreter then executes that
same `DecodedInstruction`. The shadow path does not re-fetch, re-decode,
perform a speculative next-PC read, or alter the architectural PC. The
existing instruction cache remains responsible for fetch hits, refill work,
and fetch-side faults.

[V] This remains a synchronous interpreter boundary, not a cycle-stepped
IF/RD pipeline. Fetch and decode occur in one interpreter step. The five-latch
`advance_one_cycle` API is not connected to this execution path, and the
deferred memory continuation resumes through its own lifecycle rather than
through an independently stalled RD stage.

[V] A dedicated `CpuInstructionFetchResult` now records the one successful
authoritative cache fetch. The decoder and RD observer consume that same
PC/word pair. The record is a diagnostic snapshot of the current instruction,
not an IF request queue and not an additional instruction source.

[H] A future IF/RD split may need to model cache-refill completion and
interrupt sampling as separate cycle boundaries. The current source ordering
does not by itself establish the hardware sampling cycle for interrupts
relative to instruction-cache refill or decode. No cycle-accurate claim is
made here.


### IF/RD failure-boundary regression coverage

[V] The interpreter regression suite now seeds all five shadow stage latches
and a prior completed-instruction record before exercising an unmapped
physical instruction fetch. The fixture uses KSEG0 address `0x80800000`,
which maps to physical `0x00800000` outside the PS1 main-RAM window; the
previous candidate address `0x80013C00` was unsuitable because it aliases
valid main RAM. The test verifies an instruction-bus exception, exception
vector entry, invalidated completed-instruction history, and cleared stage
latches.

[V] The interrupt-boundary fixture likewise seeds every stage and adjacent
history, asserts a pending enabled interrupt, and verifies exception entry
clears the shadow observer before a new decode is published.

[V] These tests cover the two failure boundaries identified by the IF/RD
audit: fetch failure and interrupt recognition after fetch but before decode.
They complement the existing successful instruction/decode observer tests.

[H] They do not prove a single underlying memory callback per architectural
fetch: a cached instruction miss legitimately invokes the reader for multiple
words during line refill. They also do not yet expose an independently
counted `InstructionCache::fetch` invocation through the interpreter. Any
future count-based contract must instrument that boundary itself, or use an
uncached KSEG1 fetch with a controlled bus observer; counting backing-memory
reads on a cached miss would measure refill traffic rather than fetch calls.

[V] The fetch-result record has since been implemented from the one
existing cache fetch. No predicted sequential PC is read and no second fetch
is issued. The decoder consumes the frozen word, and RD copies the same PC
and word.

[R] Keep any future fetch instrumentation at this authoritative boundary.
A backing-memory read counter alone is insufficient on cache misses because
one cache fetch may legitimately refill multiple words. Do not introduce a
second fetch path or predicted PC+4 access.

### Explicit authoritative fetch-result record

[V] The interpreter now freezes the result of its single successful
`InstructionCache::fetch` call into `CpuInstructionFetchResult`: validity,
architectural instruction PC, exact fetched word, and fetch elapsed cycles.
The existing decoder consumes the word from this record, and the RD observer
copies its PC/word from the same record. No additional cache lookup, bus read,
or speculative next-PC access is introduced.

[V] The record is retained beside the current shadow observer snapshot. It is
cleared by `CpuPipelineState::clear_stages`, so normal exception entry and
observer reset invalidate it together with the stage latches. Regression
coverage checks exact PC/word identity and the cold instruction-cache miss
latency, and seeds stale records to verify clearing on both instruction-fetch
fault and interrupt-before-decode paths.

[H] This is an explicit data boundary, not a decoupled IF queue: fetch and
decode still occur synchronously in one interpreter call. The record cannot
wait independently behind a stalled RD stage, and no claim of overlapping
IF/RD execution or hardware-accurate cycle boundaries is made.

### Fetch-result snapshot lifetime contract

[V] The lifetime regressions now cover the key non-retiring and exceptional
boundaries:

- An instruction-fetch fault and an interrupt recognized after fetch both
  enter the ordinary exception path and clear the record before RD publication.
- A trapping PC breakpoint occurs after fetch/RD observation; debug exception
  entry clears both the fetch record and RD latch before the opcode executes.
- A reserved opcode is fetched and decoded, then its reserved-instruction
  exception clears the fetch record and RD latch.
- A bus-backed LW suspended by DMA retains the same valid fetch record
  (instruction PC and raw word) during each wait return and after continuation
  resume reaches architectural retirement. The load is not refetched merely
  because the bus grant was unavailable.

[V] The observed lifecycle is therefore a snapshot lifecycle, not a consumable
queue protocol: a successful fetch replaces the previous per-step snapshot;
exception entry/reset clears it; a suspended continuation preserves it until
that instruction resumes. A normal completed instruction leaves the snapshot
available for diagnostics until the next step replaces it. No independent
"consume" event exists in the current interpreter.

[R] Preserve this contract when designing a future cycle driver. A future
IF/RD queue will need explicit ownership and valid/ready transfer semantics,
but those semantics must be introduced as a separate execution model and
qualified against the interpreter. Do not retrofit queue consumption onto this
diagnostic snapshot, and do not connect `advance_one_cycle` to architectural
execution until stalls, exceptions, delay slots, cache refill and continuation
resume have a defined cycle model.

## IF-to-RD valid/ready transfer contract

[V] The shadow state now exposes one explicit, isolated IF-to-RD transfer
operation: `transfer_fetch_to_decode(decode_ready)`.

- If RD is not ready, the operation returns `false` and preserves both IF
  and RD latches exactly. The IF entry remains available for retry.
- If RD is ready and IF is valid, the complete IF latch (including PC and
  instruction word) is copied to RD, IF is cleared, and the operation returns
  `true`.
- If RD is ready and IF is invalid, RD is cleared to an explicit bubble, IF
  remains clear, and the operation returns `false`.
- The return value means an instruction was transferred; it is not a generic
  indication that RD accepted a cycle.
- The operation does not fetch, decode, execute, advance a clock, arbitrate the
  bus, or shift EX/MEM/WB. Those responsibilities remain separate.

[V] Runtime regressions in `tests/test_cpu_state.cpp` exercise backpressure
preservation, exact instruction identity transfer, and bubble acceptance. The transition remains
a state-only primitive and is not connected to `step_instruction_impl`.

[H] This establishes the minimum one-entry handshake semantics, but it does
not yet prove a complete elastic pipeline. Before integrating a cycle driver,
the next qualification work must define same-cycle RD retirement and IF refill,
branch/delay-slot flush priority, interrupt/debug cancellation, and how the
existing deferred-load continuation blocks or resumes transfer. Until those
rules are independently tested, no architectural pipeline overlap is enabled.

### Delay-slot-preserving younger-fetch flush

[V] The shadow pipeline now has an explicit `flush_fetch_preserving_delay_slot()`
primitive. It clears only IF while leaving RD and all older stages unchanged.
Its documented precondition is important: the caller must already have
established that RD contains the architectural delay-slot instruction for a
branch resolving in an older stage.

[V] A regression seeds a taken-branch record in EX, a delay-slot instruction
in RD, and a younger sequential instruction in IF. It verifies that the IF
record is cleared while the exact RD and EX records are preserved.

[H] This tests the required state mutation, not the complete branch protocol.
The future cycle driver must prove when the delay-slot instruction has entered
RD, prevent target fetch from overtaking it, and define exception/debug flush
priority. The primitive is not wired into architectural branch execution.


### Flush-event priority contract

[V] The shadow pipeline now exposes a pure flush-arbitration decision:
`arbitrate_cpu_pipeline_flush(exception_or_interrupt_pending,
branch_redirect_pending)`. Its complete truth table is covered by runtime tests:

- Neither request: no flush action.
- Branch redirect only: select the delay-slot-preserving younger-fetch flush.
- Exception/interrupt only: select exception/interrupt cancellation.
- Both requests: exception/interrupt cancellation wins.

[V] Arbitration is a decision-only helper. It does not mutate latches, sample
hardware signals, enter an exception, or advance the interpreter. The caller
must apply the selected action using the appropriate state transition.

[H] This establishes deterministic software priority for the future shadow
cycle driver, not hardware timing for simultaneous branch and interrupt events.
The architectural sampling boundary and exception-versus-debug corner cases
still require separate qualification before integration.


### Applying the selected shadow flush action

[V] The pipeline state now applies the result of the pure flush arbiter
through `apply_flush_action(action)`:

- `none` leaves all state untouched.
- `branch_preserving_delay_slot` clears IF only, preserving RD and older
  stages.
- `exception_or_interrupt` clears all five stage latches, the authoritative
  fetch snapshot, and adjacent RAW history.

[V] Runtime tests seed occupied latches and diagnostic history, then verify
both branch preservation and full observer invalidation. The operation has no
architectural side effects and does not invoke exception entry or advance time.

[H] This applies shadow-state policy only. The real interpreter continues to
own exception entry and instruction timing; no cycle-stepped pipeline has
been enabled. Debug-event ordering and the interaction with suspended DMA
continuations remain separate integration constraints.

### Suspended DMA load and interrupt-retirement boundary

[V] The live PsxBus regression in `test_cpu_internal_memory_load_execution.cpp`
starts a bus-backed LW while DMA owns the RAM bus. The continuation remains
suspended while the shared scheduler advances; the test verifies that the
shadow stage snapshot and previous completed-instruction history remain
unchanged throughout the waits. The RAM read is prepared once, granted after
the modeled wait interval, and sampled exactly once.

[V] The same fixture enables the CPU interrupt input and allows the DMA IRQ
to become pending during the suspended load. Once the memory sample exists,
the continuation cannot be cancelled as an unstarted request. It completes
its guarded architectural commit exactly once, publishes its adjacent RAW
producer history only after that commit, and leaves the interrupt pending.
The following ordinary `step_instruction` recognizes the IRQ before the
successor executes. Because the suspended LW was modeled in a branch delay
slot, the test verifies that the resolved branch target is the interrupt EPC
and that exception entry clears the pending delayed load.

[V] A paired synchronous reference path checks the same architectural
interrupt boundary. The test also executes the actual successor on an
interrupt-masked snapshot and verifies that it observes the old GPR value
while the delayed load's new value is committed at the normal boundary.

[R] Preserve this ordering when introducing a cycle driver: DMA wait cycles
may advance peripherals and synchronize Cause.IP2, but they must not publish
instruction retirement, discard the captured fetch snapshot, replay a sampled
read, or inject an interrupt between the atomic continuation's sample and
its guarded commit. Interrupt recognition belongs to the next architecturally
permitted instruction boundary in the current interpreter model.

[H] This regression establishes the current software contract for this
bus-backed LW / DMA / delay-slot interleaving. It does not independently
qualify every load width, every DMA channel, all debug-event combinations,
or hardware-exact interrupt sampling cycles.

### Combined arbitration and shadow flush application

[V] The shadow pipeline now provides `apply_arbitrated_flush(exception_pending,
branch_redirect_pending)`. It computes the established priority decision and
applies the selected shadow action in one call, returning the selected action
for diagnostics. This removes a caller-side gap in which a future cycle driver
could compute exception priority correctly but accidentally apply a different
action.

[V] Runtime coverage exercises the simultaneous exception/interrupt plus
branch-redirect case through the combined operation. It verifies that the
exception action wins and clears all stage latches, the authoritative fetch
snapshot, and adjacent completed-instruction history. The lower-level
truth-table and individual action tests remain in place.

[R] Keep this helper shadow-only until the cycle driver has explicit ownership
of branch resolution, delay-slot admission, and exception cancellation. The
helper does not enter COP0 exceptions, alter architectural PC/GPR state, or
advance clocks; callers remain responsible for supplying correctly qualified
pending-event signals.


### IF-to-RD handshake boundary and cycle-driver gate
[V] The current `transfer_fetch_to_decode(decode_ready)` operation implements
one bounded state transition. When RD is not ready, it preserves both IF and
RD exactly. When RD is ready, it transfers the complete IF record and clears
IF; if IF is invalid, it clears RD to an explicit bubble. Its boolean result
reports whether an instruction record moved, not whether RD accepted a cycle.

[V] The caller-provided `decode_ready` value is an admission decision. The
helper does not calculate RD readiness, retire RD, or prove that replacing an
occupied RD latch is safe. A future driver must derive readiness from its
own retirement/hold decision and must not pass `true` while RD contents still
belong to an instruction that has not been consumed or intentionally flushed.

[H] This helper is not a complete ready/valid channel implementation. It has
no same-cycle consume-and-replace semantics, no simultaneous IF refill, no
branch-target injection, and no global stall propagation. In particular,
calling it and then `advance_one_cycle()` in the same modeled cycle has no
defined architectural contract yet; the order of those independent state
mutations must not be treated as a cycle schedule.

[R] Before adding a cycle driver, specify and test a single atomic cycle
transition with explicit inputs for RD retirement/readiness, IF validity,
branch redirect, exception/interrupt cancellation, debug cancellation, and
continuation suspension. Define priority and state ownership for every
combination, including whether a newly accepted IF record may replace RD in
the same cycle that RD retires. Keep the interpreter authoritative until
those transitions pass differential tests against it and bus/cache side
effects are proven not to duplicate.


### Proposed atomic cycle-transition contract (design only)

[H] The following is a conservative software design proposal, not a claim about
hardware-exact R3000A timing. It is intentionally not implemented or connected
to the interpreter. Its purpose is to make ownership and event precedence
reviewable before a cycle driver is written.

#### Inputs sampled for one transition

A future transition should consume one immutable input snapshot containing:
RD retirement/acceptance eligibility, IF validity and payload, branch redirect
and its delay-slot qualification, synchronous exception or interrupt
cancellation, debug cancellation, and instruction-continuation suspension.
The transition should produce a complete next-state snapshot; it must not
mutate live latches incrementally while deciding later priorities.

#### Conservative event policy

| Condition | Proposed pipeline action | Architectural owner |
|---|---|---|
| Exception/interrupt cancellation | Clear all in-flight stage records and fetch observation; invalidate adjacent RAW history | Existing interpreter exception path |
| Debug cancellation | Freeze admission and request a separately qualified debug flush policy; do not infer exception equivalence | Existing COP0/debug path |
| Suspended instruction continuation | Hold CPU instruction latches and fetch observation; allow only the existing scheduler/bus continuation to progress | Existing continuation and shared scheduler |
| Qualified branch redirect with delay slot already admitted to RD | Preserve RD and older stages; discard younger IF | Existing branch/delay-slot interpreter semantics |
| RD cannot accept a new record | Hold RD and prevent upstream overwrite; propagate backpressure only after a complete stall policy is defined | Future cycle driver |
| RD retires and no higher-priority event applies | Permit one next-state transfer into RD; compute all stage movement from the same pre-cycle snapshot | Future cycle driver |

The table is a priority-oriented design aid, not a complete hardware truth
table. In particular, debug breakpoints can have distinct before-fetch,
after-fetch, and before-execute boundaries; those cases must be classified
from the existing interpreter behavior rather than collapsed into one
universal debug flush.

#### Required atomicity invariants

1. Every next-state latch is derived from the same pre-cycle snapshot. No
   helper may observe a partially updated state from the current transition.
2. A valid RD record is never overwritten unless the transition explicitly
   retires it or a higher-priority cancellation invalidates it.
3. A branch redirect may discard younger sequential fetch state only after
   the architectural delay-slot record is proven to reside in RD.
4. Exception/interrupt cancellation cannot leave a younger IF/RD record or
   stale adjacent RAW observation available to a later cycle.
5. A suspended continuation cannot replay a completed bus sample or publish
   instruction retirement early. Scheduler progress during DMA wait is not
   equivalent to CPU pipeline advancement.
6. IF refill, RD replacement, and downstream stage movement must be committed
   together. Calling `transfer_fetch_to_decode()` and
   `advance_one_cycle()` sequentially is not an atomic substitute.
7. Debug cancellation remains a distinct input until each breakpoint class
   has an explicit, tested cancellation boundary.

#### Qualification gates before implementation

[R] First, build a pure transition planner that accepts copied state plus
explicit event inputs and returns a proposed next state without touching
architectural registers, memory, cache, bus, COP0, or clocks. Unit-test every
priority pair and the invariants above. Then add focused interpreter-vs-planner
differential fixtures for ordinary sequential instructions, taken and
untaken branches with delay slots, synchronous exceptions, interrupt
boundaries, each debug breakpoint boundary, and suspended DMA continuations.
Only after those pass should a separate cycle executor be considered.

[H] A pure planner can validate state ownership and deterministic arbitration,
but cannot establish transistor- or cycle-accurate PS1 behavior. Hardware
documentation, trusted hardware tests, and trace comparison would still be
needed before promoting any timing claim or replacing interpreter semantics.

### Pure cycle-event decision planner

[V] A pure `plan_cpu_pipeline_cycle(inputs)` decision helper is now present
beside the shadow pipeline model. Its inputs explicitly distinguish
exception/interrupt cancellation, debug cancellation, suspended instruction
continuation, branch redirect, proof that the delay slot has entered RD, and
RD readiness. It returns one action without mutating any latch, fetch snapshot,
instruction history, architectural register, bus, cache, or clock.

[V] Runtime coverage checks normal advance, RD backpressure, an unqualified
branch waiting for delay-slot admission, a qualified branch flush decision,
continuation hold precedence, debug-boundary hold precedence, and
exception/interrupt priority over all simultaneous requests. A separate
immutability check snapshots the stage array, fetch result, and history
before planning and verifies they remain unchanged.

[H] This is an event-decision planner, not yet the complete atomic next-state
planner described above. In particular, it does not shift stages, transfer IF
to RD, retire WB, or apply the selected flush. Debug cancellation deliberately
maps to a hold rather than a universal flush because PC/data breakpoints have
different architectural boundaries. The action table is a conservative
software contract and is not hardware-qualified timing.

[R] The next gate is to define an immutable full next-state result for each
action, then add differential fixtures against interpreter boundaries before
any cycle executor is connected.

### Immutable full shadow-state transition planner

[V] Added `CpuPipelineCyclePlan` and
`plan_cpu_pipeline_transition(current, inputs)`. The planner copies the full
five-latch state, fetch observation, and adjacent instruction history, then
returns a proposed next snapshot. It never mutates the live
`CpuPipelineState`.

[V] Normal advance shifts the five stage records one position and inserts an
IF bubble. A qualified branch redirect advances the already-admitted RD delay
slot into EX, advances older records, and discards the younger IF record.
Exception/interrupt cancellation clears all latches, fetch observation, and
adjacent history. Backpressure, unqualified branch admission, suspended
continuation, and debug-boundary actions conservatively preserve the complete
snapshot.

[V] Tests cover normal movement, branch delay-slot preservation, continuation
hold, exception clearing, and source-state immutability.

[H] This remains a shadow-state proposal, not a connected cycle executor.
The global hold policy is deliberately conservative; independent downstream
retirement under upstream backpressure is not modeled yet. The fetch result is
preserved as an observation during normal/branch transitions and cleared only
by exception cancellation. These choices must be checked against interpreter
boundary fixtures before any live-state commit path is added.

[R] Next qualification gate: differential tests for the exact pipeline
snapshots at interpreter instruction boundaries, especially taken/untaken
branches, delay slots, debug breakpoints, and DMA continuations.


### Interpreter-boundary observer fixture and differential scope

[V] Added a deterministic two-instruction interpreter fixture using consecutive ADDIU operations. The second instruction consumes the first instruction's architectural result. The test verifies the exact authoritative fetch PC/word, the RD observer's PC/word and GPR read/write masks, the adjacent RAW dependency on register 8, the completed writeback value, the resolved successor PC, and that IF/EX/MEM/WB remain invalid in the current observer representation.

[V] This confirms an important representation boundary in the existing code: `step_instruction()` clears the stage snapshot at each ordinary fetch and publishes the just-fetched instruction into RD. It does not expose a live five-stage trace at each instruction boundary. The five-stage transition planner therefore cannot be compared directly to the interpreter's stage array without a separately specified projection/adapter.

[R] Keep this fixture as the interpreter-side reference point. The next differential work must compare architectural state and event outcomes (PC/next-PC, GPRs, pending-load state, exception/COP0 state, fetch identity, and bus/scheduler effects) while treating the current RD observer as a diagnostic projection. Do not claim cycle-by-cycle equivalence or connect the planner to `step_instruction()` based on this fixture alone.


### Synchronous exception in an architectural delay slot

[V] Added an interpreter-boundary regression fixture with a taken BEQ followed
by SYSCALL in its architectural delay slot. The test verifies that the branch
retires into the delay-slot boundary, then the SYSCALL raises an exception with
COP0.EPC pointing to the branch instruction and Cause.BD set. It also checks
the exception vector PC/next-PC, clears the delay-slot flag, and confirms that
the shadow IF/RD/EX/MEM/WB latches, fetch observation, and completed-instruction
history are invalidated on exception entry.

[V] The corrected test includes the COP0 exception definitions and passed the
GitHub Actions matrix on Ubuntu GCC, Ubuntu Clang, and Windows MSVC. Each job
completed build, test, and production-build steps successfully (run
51447252395).

[H] This qualifies the tested synchronous SYSCALL-in-delay-slot path only. It
does not establish behavior for every synchronous exception class, interrupt
sampling point, debug event, or hardware cycle timing.

[R] Keep exception entry as the highest-priority shadow cancellation event.
Expand differential coverage to other exception classes only where the
interpreter's architectural contract and an independent expected result are
clear; do not connect the shadow planner to live execution yet.


### Reserved instruction in an architectural delay slot

[V] Added a second synchronous-exception fixture: a taken BEQ followed by
reserved instruction word `0xFFFFFFFF` in its delay slot. The test verifies
`ExceptionCode::reserved_instruction`, EPC at the branch PC, Cause.BD and
Cause.BT, TAR at the expected branch target, exception-vector PC/next-PC,
and invalidation of delay-slot state, fetch observation, completed-instruction
history, and all five shadow stage latches.

[V] GitHub Actions run 51448682895 completed successfully on Ubuntu GCC,
Ubuntu Clang, and Windows MSVC. All three jobs passed configure, build, test,and production-build steps.

[H] This adds interpreter regression coverage for this reserved-instruction
encoding and branch-delay context only. It does not hardware-qualify Cause.BT,
TAR, exception timing, or other reserved encodings.

[R] Keep the test as an architectural interpreter contract. Next, cover an
interrupt becoming pending at a branch-delay boundary using the existing
scheduler/COP0 path, while preserving the distinction between an interrupt
recognized before a delay-slot instruction and a synchronous exception raised
by that instruction.


### Interrupt recognized after an untaken branch

[V] Added a complementary interpreter regression using BNE with equal source
registers, so the branch is not taken but its architectural delay slot still
exists. The test raises the same enabled PS1 controller interrupt after the
branch establishes that boundary and before the delay-slot ADDIU executes.
It checks that the destination GPR remains unchanged, EPC points to the
branch, Cause.BD is set while Cause.BT remains clear, the preloaded TAR
sentinel is preserved, and exception entry clears the delay-slot and shadow
pipeline diagnostic state.

[H] This covers the untaken conditional-branch variant in the current
interpreter implementation. It does not qualify every branch opcode, interrupt
line, exact hardware sampling cycle, or interactions with DMA/debug events.

### Interrupt recognized at a branch-delay boundary

[V] Added an interpreter integration regression with a taken BEQ whose delay
slot contains an ADDIU. After the branch establishes the delay-slot boundary,
the fixture enables the COP0 interrupt-enable and matching mask, then raises
the corresponding interrupt through the PS1 interrupt controller. The next
instruction step must take the interrupt before executing the delay-slot
ADDIU. Assertions cover the unchanged destination GPR, interrupt exception
code, EPC at the branch PC, Cause.BD/Cause.BT, TAR, exception-vector PC and
next-PC, delay-slot cancellation, and invalidation of the fetch observation,
completed-instruction history, and all five shadow latches.

[V] The first test version failed CI because it synthesized COP0.Cause.IP2
directly. The PsxBus instruction-step adapter refreshes the pending interrupt
bits from the interrupt controller, so that synthetic bit was overwritten.
The corrected fixture now raises and unmasks the interrupt through
`PsxBus::interrupts()`, matching the path consumed by the interpreter.
GitHub Actions run 51450746346 passed all three jobs: Ubuntu GCC, Ubuntu
Clang, and Windows MSVC. Each job completed build, test, and production-build
steps successfully.

[H] This qualifies the tested interrupt source, mask, and branch-delay
boundary in the current software implementation. It does not establish exact
hardware interrupt sampling cycles, every interrupt line, or all combinations
with DMA and debug events.

[R] Preserve this as a distinct asynchronous-event boundary from synchronous
exceptions generated by the delay-slot instruction. Next, inspect interrupt
sampling across the remaining delay-slot and continuation paths before
considering any connection between the shadow planner and live execution.

### Interrupt arriving after deferred-load sample and before retirement

[V] Added an interpreter-level differential regression for the boundary where a
bus-backed LW has completed its memory sample but has not yet published its
guarded architectural retirement. The fixture confirms the sampled value is
captured once, injects the enabled PS1 interrupt after sampling, and then
retires the deferred instruction through its guarded commit path.

[V] The deferred path and synchronous interpreter reference are then stepped
to the interrupt boundary and compared for PC/next-PC, COP0 Status/Cause/EPC,
and all GPRs. The test also checks the captured/result value and that the
continuation is idle after retirement. GitHub Actions run 51536000468 passed
Ubuntu GCC, Ubuntu Clang, and Windows MSVC (all three jobs successful,
including build, test, and production-build steps).

[H] This qualifies the ordering and exactly-once behavior of this software
continuation fixture. It does not establish the physical PS1 interrupt
sampling cycle or hardware timing during an internal memory transaction.

[R] Keep this boundary as a regression guard. Before introducing a live
cycle-stepped pipeline, continue auditing distinct continuation phases and
debug/interrupt arbitration without duplicating already-covered DMA wait,
sample, or commit cases.

### Deferred-load commit guard conflict under a pending interrupt

[V] Extended the post-sample/pre-retirement interrupt regression with an
intentional guarded-commit conflict. After the bus-backed LW has sampled its
value exactly once and the PS1 interrupt has been raised, the fixture changes
the captured source-address register so the continuation's commit guard
rejects the first retirement attempt.

[V] The failed attempt is checked for non-consumption: the continuation stays
in `ready_to_resume`, the sampled value remains valid and unchanged, the read
probe still reports exactly one access, the caller's result sentinel is
preserved, and architectural PC/next-PC remain unchanged. The fixture then
restores the original source register and retries the same continuation.
Retirement succeeds with the original sampled value, the continuation returns
to idle, and the memory read count remains one.

[V] GitHub Actions run 51537915499 passed Ubuntu GCC, Ubuntu Clang, and
Windows MSVC. Each job completed configure, build, test, and production-build
steps successfully.

[H] This verifies the current software commit-guard and sample-retention
contract for the tested LW continuation under a pending interrupt. It does
not establish physical PS1 interrupt sampling timing or hardware behavior.

[R] Preserve this regression as a guard against future continuation changes.
The next useful audit should inspect other guarded continuation failure paths
for the same no-consumption guarantee, without duplicating already-covered
DMA wait, post-sample interrupt, or successful retirement cases.

### Deferred-load snapshot guard matrix

[V] Extended the post-sample/pre-retirement continuation regression to exercise
each live snapshot guard independently: architectural PC, next-PC, delay-slot
state, destination GPR snapshot, and source-address GPR snapshot. For every
intentional mismatch, the guarded commit is rejected while the continuation
remains coherent and in `ready_to_resume`; the sampled value remains valid,
the memory probe remains at exactly one read, and the caller's output sentinel
is unchanged. The test restores the mismatched field before proceeding to the
next guard and ultimately retries the original continuation successfully.

[V] This matrix complements the earlier interrupt/commit-conflict case. It
checks that rejected retirement attempts neither consume the sampled
transaction nor overwrite caller output nor trigger a second memory access.
GitHub Actions run 51539073500 passed Ubuntu GCC, Ubuntu Clang, and Windows
MSVC. All three jobs completed build, test, and production-build steps.

[H] This is regression coverage for the current software continuation
snapshot contract. It does not qualify physical PS1 bus timing, hardware
interrupt sampling, or a cycle-stepped pipeline.

[R] Keep the interpreter and guarded continuation as the reference behavior.
Do not connect the shadow pipeline to live execution until the remaining
continuation invariants and differential boundaries are independently
specified and tested.


### Retry after read-ordering preparation failure

[V] Added a focused interpreter-continuation regression for a failed read-ordering
preparation attempt followed by a successful retry. The fixture uses an isolated
bus, CPU state, and shared clock scheduler so its cycle assertions are not
contaminated by earlier scenarios.

[V] On the first attempt, the preparation callback rejects the request. The test
checks that the continuation remains suspended and coherent, the memory
transaction remains issued, read ordering is not marked prepared, no bus grant
or memory read occurs, and no scheduler, bus, or CPU HI/LO cycle is consumed.
On retry, preparation succeeds; the transaction advances to waiting, records
read ordering as prepared, performs the expected grant, and advances exactly
one shared cycle without sampling memory. The pre-sample continuation is then
cancelled cleanly.

[V] GitHub Actions run 51540407982 passed Ubuntu GCC, Ubuntu Clang, and Windows
MSVC. All three jobs completed build, test, and production-build steps.

[H] This verifies the retry-state contract for the tested software callback and
scheduler path. It does not qualify partial side effects inside arbitrary
hardware-facing preparation callbacks or establish physical PS1 bus timing.

[R] Keep preparation callbacks retry-safe: if a callback can make partial
progress before returning failure, that progress must be idempotent or tracked
so a retry cannot duplicate externally visible effects. Continue by auditing
sample callback failure and retry semantics separately from successful
exactly-once sampling.

### Failed memory-sample callback with partial output

[V] Strengthened the internal-memory continuation regression so the read callback
writes a nonzero sentinel to its output parameter and then reports failure.
The transaction must remain in the granted phase with no valid sample, and its
stored sampled value must remain zero; the callback's partial output is not
published into transaction state.

[V] The same granted transaction is then retried successfully. The fixture
checks that read-ordering preparation and bus arbitration are not repeated, no
additional shared clock is advanced, and the successful sample is published
exactly once. GitHub Actions run 51540920629 passed Ubuntu GCC, Ubuntu Clang,
and Windows MSVC. All three jobs completed build, test, and production-build
steps successfully.

[H] This verifies that the current transaction wrapper discards a failed
callback's partial output parameter. It does not prove that arbitrary device
read callbacks are free of external side effects when they return failure;
retry remains safe only where the callback contract guarantees such effects
are absent, reversible, or explicitly tracked. It also does not qualify
physical PS1 bus timing.

[R] Preserve this distinction in future device-bus work: output publication
atomicity and callback side-effect idempotence are separate contracts. Keep
the interpreter and current continuation path as the reference; do not
connect the shadow pipeline to live execution based on this regression alone.


### Deferred-load consume and retirement lifecycle guards

[V] Added three focused lifecycle regressions around the boundary between a
completed memory transaction and architectural retirement. A consume attempt
while the continuation is still waiting for DMA is rejected without changing
the caller's sentinel output or the suspended transaction. A retirement
attempt before successful result consumption is also rejected and leaves the
continuation waiting and coherent.

[V] After a successful consume, a second consume attempt is rejected without
overwriting the caller's output sentinel; the continuation remains marked as
consumed and can still be retired exactly once. GitHub Actions run 51541488409
(premature consume), 51542244160 (duplicate consume), and 51542277475
(premature retirement) all passed Ubuntu GCC, Ubuntu Clang, and Windows MSVC.
Each matrix completed its build, test, and production-build steps.

[H] These tests verify the software state-machine contract for the exercised
waiting and consumed states. They do not establish physical PS1 memory timing,
bus behavior, or hardware retirement timing.

[R] Preserve the lifecycle ordering: complete the sampled load, consume its
result once, apply the guarded architectural commit, then acknowledge
retirement. Keep failure paths non-destructive so a caller can correct a
snapshot conflict and retry without rereading memory or losing the staged
sample. Continue auditing cancellation and reset boundaries separately.

### Deferred-load cancellation and active CPU reset boundaries

[V] Added a cancellation regression for a sampled internal-memory load. Once
the memory sample is valid, cancellation is rejected and the suspended
continuation remains coherent with its sampled value and completed memory
transaction intact. A second case checks the completed, ready-to-resume state:
cancellation is likewise rejected, preserving the valid sample and staged
result.

[V] Added an active-reset regression using an internal-memory LB continuation
that has begun but has not sampled memory. Resetting the owning CPU state
returns the continuation and memory transaction to their idle states, clears
sample/result-consumption metadata, resets the architectural PC, and resets
the shared CPU clock scheduler. GitHub Actions runs 51543788722 and
51543809840 both passed Ubuntu GCC, Ubuntu Clang, and Windows MSVC. All jobs
completed build, test, and production-build steps successfully.

[H] These tests verify the current software cancellation and reset contracts
for the covered continuation phases. They do not establish physical PS1 reset
timing, DMA cancellation timing, or hardware interrupt behavior during reset.

[R] Keep reset as an explicit owner-level lifecycle boundary and preserve
non-cancellable sampled work until its defined retirement path completes.
Next, audit reset interleavings with DMA ownership and pending interrupts,
checking that no stale continuation or bus ownership survives reset and that
the interpreter remains the reference execution path.


### PS1 device reset during active OTC DMA with a pending interrupt

[V] Added an isolated PS1 bus integration regression that starts OTC channel
6, advances the bus until the transfer is still active, and verifies the CPU
bus is denied while the channel CHCR busy bit remains set. The test then
enables the OTC DMA interrupt mask, requests that interrupt, and confirms it
is pending before invoking `PsxBus::reset_devices()`.

[V] After reset, the test verifies that DMA no longer owns the bus, CPU bus
access is restored, the interrupt controller has no pending request, I_STAT
and I_MASK both read as zero, the OTC CHCR busy bit is clear, and DICR is zero.
The test deliberately observes CPU bus denial rather than requiring a
continuous DMA arbiter owner: OTC releases the owner at each word boundary
while the transfer remains active. GitHub Actions run 51548572341 passed
Ubuntu GCC, Ubuntu Clang, and Windows MSVC, including the build, test, and
production-build steps.

[H] This regression establishes the current software-level reset contract
for the exercised OTC transfer and interrupt-controller state. It does not
qualify electrical PS1 reset timing, every DMA channel, or all possible
concurrent device/reset interleavings.

[R] Keep reset validation channel-specific and evidence-driven. Extend the
matrix to other DMA modes only when their ownership and completion semantics
are independently understood; do not infer a hardware timing guarantee from
this integration test.
