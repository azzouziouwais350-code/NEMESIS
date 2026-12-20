# Persistent CPU Instruction Continuation

Status: data-only continuation state implemented and stored in CpuState; live interpreter suspension/resumption is not enabled.

## Implemented

`engine/include/nemesis/mips/cpu_instruction_continuation.hpp` defines a
persistent instruction context with explicit phases:

- idle
- captured
- suspended
- ready_to_resume

Capture stores the decoded instruction, instruction PC, next PC, delay-slot
flag, and snapshots of RS/RT values. For load instructions it also retains the
destination register and its pre-load RT value, which is required for LWL/LWR
merge semantics.

A memory operation can then record its effective address and enter suspended
state. Loads accept one sampled value only. A result can be prepared for
resumption only after the load sample exists; stores do not require a read
sample. A successful consume or explicit cancellation returns the context to
idle.

`CpuState` owns this continuation, so it survives temporary adapter
construction and is cleared by CPU reset.

## Regression coverage

`tests/test_mips_interpreter.cpp` checks:

- PC and next-PC preservation;
- delay-slot preservation;
- RS/RT snapshots and old destination preservation;
- effective-address capture;
- exactly-once load sampling;
- resume preparation and one-time consumption;
- rejection of suspension for non-memory instructions;
- cancellation and reset cleanup.

## Deliberate limitations

This type does not execute or re-decode instructions, access memory, choose a
bus sampling edge, apply architectural register writes, advance PC, schedule
the architectural one-instruction load delay, arbitrate DMA, or advance
peripheral clocks. It currently stores the state needed for the next
implementation stage without changing the existing synchronous interpreter.

The interpreter still executes the decoded instruction to completion in one
call. Runtime suspension must remain disabled until a separate execution
continuation can preserve all pending side effects and exception semantics,
and until the bus executor guarantees exactly-once memory/MMIO access.


## Staged architectural effects

The continuation now also contains a small, explicit effect record. Once the
instruction result is ready, the caller may stage at most one GPR write and
one PC/next-PC/delay-slot update. A GPR destination must be a nonzero register
that the decoded instruction is permitted to write. Duplicate staging is
rejected.

The effect record can be taken exactly once. Taking it requires the PC update
to be present and, when the instruction's decoded write mask is nonzero, a
GPR write to have been staged. The continuation is then retired and the
effect record is returned to the caller.

This is a hand-off boundary, not a live architectural commit: the helper does
not mutate CpuState registers or PC. The caller must apply the returned record
as one controlled commit point and must not retry after taking it. Exception
rollback, branch target calculation, load-delay scheduling, and interaction
with existing interpreter retirement remain outside this helper.


Load-result staging intentionally accepts a transformed architectural value
rather than requiring it to equal the raw sampled bus word. This is necessary
for LB/LH sign extension and LWL/LWR merge operations. The regression suite
covers a transformed LWL result. Store continuations are also checked to retire
without a read sample or a GPR write.


## Non-memory architectural effects

The same staged-retirement record also supports non-memory instructions. `prepare_cpu_non_memory_instruction_resume()` moves a captured non-memory instruction directly to the ready phase without inventing an effective address or bus sample. Dedicated staging functions cover HI/LO writes for MTHI, MTLO, MULT, MULTU, DIV and DIVU, plus MTC0 writes to the decoded COP0 register. The one-shot take operation verifies that the effects required by those decoded operations are present before retiring the context.

Regression tests exercise a MULT HI/LO result and an MTC0 Status-register write. This remains a data/hand-off model: it does not yet calculate multiply or divide results, wait for HI/LO interlocks, apply COP0 side effects such as interrupt masking, or execute RFE.


## Deferred store intent

Store continuations now stage the memory transaction separately from register effects: effective virtual address, lane-positioned bus value, and four-bit byte-enable mask. The one-shot take operation rejects a store unless this write intent has been staged. This avoids treating a store as a completed instruction merely because it has no GPR result. The helper does not perform the write; the eventual executor must apply it exactly once under bus arbitration, including the existing MMIO-specific write semantics for SWL/SWR.


RFE is represented as an explicit COP0 Status-register effect (register 12), using the already calculated restored status value. This captures the architectural write intent but does not itself enforce privileged-mode checks or execute exception-return sequencing.


Store staging also validates the operation-specific alignment, aligned bus address where required, and exact lane mask for SB, SH, SW, SWL and SWR. The effect record retains the decoded store operation so the future bus executor can preserve width- and MMIO-specific behavior. Regression coverage includes rejection of an incorrect SWL mask and acceptance of its correct partial-word mask.


The staged store payload is checked against the captured RT snapshot and the decoded store operation, including the shifts required by SWL/SWR. A mismatched payload is rejected before the effect can be taken.


The legacy `consume_cpu_instruction_continuation()` path no longer resets any ready continuation unconditionally. It delegates to the same one-shot effect validation as `take_cpu_instruction_continuation_effects()` and therefore rejects missing required GPR, HI/LO, COP0, store, or PC effects. A regression verifies that a store cannot be discarded before its memory intent and PC update are staged.


## Exception-entry regression boundary

The existing R3000A exception-entry helper is now covered by direct regressions for a load address error in a branch delay slot and a BEV-selected boot exception vector. Tests verify EPC/BD, exception code, preservation of pending interrupt bits in Cause, Status mode-stack shifting, BadVAddr update rules, pending-load cancellation, and PC/next-PC vector setup. These tests validate the current synchronous exception helper; they do not yet stage exceptions inside the resumable continuation or prove precise restart after a suspended bus transaction.


## Exclusive staged exception outcomes

The continuation now has an `exception_pending` terminal phase and a separate
`CpuInstructionException` record. An exception can supersede a captured,
suspended, or ready instruction. Staging it clears all normal staged effects,
so a store write intent or GPR/HI/LO/COP0 result cannot be published afterward.
The exception outcome is taken once and retires the continuation.

The staged record contains the exception code and interrupt identity, EPC,
branch-delay indication, optional BadVAddr update, preserved Cause interrupt
pending bits, stacked Status value, and BEV-selected vector PC/next-PC. EPC is
derived from the captured instruction PC; a delay-slot exception records the
preceding branch address and sets BD. Only address-error codes 4 and 5 may
request a BadVAddr update. Interrupt identity must correspond to exception
code 0; unsupported code values and mismatched interrupt metadata are rejected.

Regressions cover a store interrupted by a delay-slot address exception,
one-shot exception publication, suppression of the normal store effect,
invalid exception metadata, and an asynchronous interrupt selecting the BEV
boot vector. The record is still data-only: no COP0 registers or PC are changed
until a future executor applies it. Precise asynchronous interrupt sampling,
instruction-boundary selection, bus transaction rollback, and integration with
the live interpreter remain unimplemented and are explicit prerequisites for
enabling runtime suspension.


A staged exception is terminal: the generic cancellation helper refuses to
discard `exception_pending`. The caller must take the exception outcome, or
reset the owning CPU state as part of an explicit reset path. This prevents a
generic transaction-cancellation path from silently losing an already selected
architectural exception.

Interrupt staging additionally requires Status.IE to be set and at least one
interrupt-pending bit to be enabled in both Status and Cause. The regression
suite rejects disabled interrupts and empty enabled-pending intersections;
the positive case uses a matching pending source. This checks eligibility
metadata only; the precise CPU boundary at which the interrupt is sampled
remains the responsibility of the future execution scheduler.

## Applying staged exception outcomes

`apply_cpu_instruction_exception()` now provides the architectural apply
boundary in `exception.hpp`. It validates the complete staged record before
the first state mutation, then updates EPC, Cause, optional BadVAddr, Status,
the exception vector PC pair, delay-slot state, and the architectural pending
load. A malformed record is an atomic no-op. Regression coverage stages a
delay-slot address exception, consumes it, applies it, and checks all resulting
architectural fields plus pending-load cancellation. A deliberately malformed
vector record verifies rejection without partial state changes.

This apply helper does not cancel or rewind an external bus transaction,
write-queue entry, DMA operation, or an already-visible MMIO side effect.
Those require transaction-specific commit/rollback rules before the helper can
be wired into live suspended execution.

## Exception retirement and CPU load-transaction cleanup

The exception apply boundary now has an overload that accepts the paired
`CpuMemoryLoadState` and `CpuLoadTransactionState`. It only permits three
safe lifecycle combinations: both idle, both completed, or a pre-sample
bus-faulted memory request with an idle bus request. In those cases the
CPU-side pair is discarded together with architectural exception entry.

An issued, pending, granted, or sampled request is not silently discarded:
it may still be associated with an external bus waveform or an already
sampled device read. The overload rejects these states without changing the
CPU or transaction records. The bus executor must first reach a defined
completion or pre-sample fault boundary. A completed MMIO read is never
reissued by this cleanup path; its already-visible read side effect cannot be
rolled back.

The apply path also rechecks interrupt eligibility from the stacked Status
snapshot (previous IEc now represented by IEp) and the enabled pending Cause
bits. Tests cover a pre-sample data-bus fault being retired and cleaned up,
an in-flight issued request being protected from premature cancellation,
and rejection of a malformed interrupt with no enabled pending source.

The external-session-aware overload additionally accepts the arbiter and
session snapshots. It rejects a still-active CPU-owned waveform and any
untracked or inconsistent arbiter owner. A matching active DMA-owned session
is allowed to continue while the CPU exception is applied: the helper does not
advance, release, or mutate the DMA session, its arbiter grant, or queued DMA
requests. A completed DMA waveform is also accepted once its arbiter grant has
been released. Tests verify rejection of a CPU-owned active waveform,
preservation of an independent active DMA session and pending request,
rejection of a mismatched arbiter/session DMA channel, and exception entry at
a completed DMA waveform boundary. The regression also verifies that a queued
CPU W-buffer store survives exception entry unchanged. Released arbiter
snapshots for completed DMA sessions must also carry the no-owner DMA-channel
sentinel; stale channel identity is rejected even after waveform completion.
Inconsistent idle snapshots are rejected. The W-buffer entry is retained for the bus executor
to retire under its normal ordering rules, not synchronously flushed here.

This is still not live interpreter integration. The caller must provide
coherent arbiter/session state; DMA device readiness and scheduling remain
owned by the DMA executor. CPU write-queue retirement and precise sampling of
asynchronous interrupts also remain separate executor responsibilities.

## CPU load sample-edge qualification

The CPU load transaction API now provides
`sample_cpu_load_transaction_at_active_strobe`. It accepts a sample only when
the arbiter and session agree on CPU ownership, the waveform is in an active
read strobe, the captured timing matches the supplied timing, and the plan's
request and active strobe still match the issued load. A stale or mutated plan,
a pre/post-strobe phase, a duplicate sample, or a DMA-owned session is rejected
without changing the captured result.

This helper qualifies the active-strobe window, not the exact silicon sampling
edge. The future live bus executor must invoke it on the hardware-calibrated
sampling edge. The lower-level `sample_cpu_load_transaction` and
`sample_cpu_memory_load_pipeline` remain executor primitives and do not
themselves establish waveform timing or perform a memory/MMIO read. The
`sample_cpu_memory_load_pipeline_at_active_strobe` variant additionally
requires the architectural continuation to be pending and correlated with the
bus request; it commits the bus sample only after all checks pass.
`read_cpu_memory_load_pipeline_at_active_strobe` performs those checks before
invoking a supplied read callback, so an invalid plan cannot trigger an MMIO
read. The callback's false return contract requires that it performed no
externally visible read-side effect. A successful callback is invoked once;
a later duplicate attempt is rejected before callback invocation. Cancelling
after a successful sample discards the CPU-side result but cannot undo a
read-side MMIO effect that already happened.

## Exception boundary after a sampled CPU load

A CPU load whose read callback has succeeded has crossed an irreversible
device-side boundary: a read-to-clear register, FIFO pop, or other MMIO side
effect cannot be rolled back by clearing CPU continuation state. Therefore
the paired exception API rejects the intermediate state where the bus load is
`sampled` but the architectural memory continuation is still `pending`.
The executor must not retry the read. It must finish the already-captured
transaction and architectural transformation, release the bus waveform, and
then dispatch an exception at a legal instruction boundary. The completed
memory/bus pair can then be cleaned atomically by exception entry.

This rule is intentionally conservative. It does not claim that every
asynchronous interrupt may be taken at an arbitrary point inside an MMIO
strobe; the CPU scheduler must defer exception dispatch until the sampled
instruction has reached the modeled completion boundary. A pre-sample bus
fault remains a separate fault path and must never manufacture a sample.

The persistent `CpuLoadDispatcherState` now also exposes
`read_cpu_load_dispatch_at_active_strobe`. This is the preferred dispatcher
entry point when the read itself can have MMIO side effects: it requires the
final active read strobe, then delegates to the lower-level preflight that
checks arbiter/session ownership, plan and timing snapshots, and architectural
continuation correlation before invoking the callback. A stale plan and a
duplicate read are rejected without a second callback. The older
`sample_cpu_load_dispatch` remains a value-injection primitive for tests or
callers that already captured a value; it does not perform device access and
must not be used as a substitute for the guarded callback path.
