# Interrupt Boundary Audit for Deferred Internal Loads

## Scope

This audit covers the PS1 COP0 interrupt boundary when an instruction is suspended
by the bus-backed main-RAM/scratchpad load continuation. It does not claim
cycle-accurate interrupt latency beyond the scheduler behavior already modeled.

## Verified execution order

[V] The `step_instruction(CpuState&, PsxBus&)` entry point performs these
operations in order:

1. Synchronize the interrupt controller's pending output into COP0 Cause.IP2.
2. Construct the bus-memory adapter and its shared-clock interrupt synchronizer.
3. Call `resume_internal_memory_load` before entering
   `step_instruction_impl`.
4. If a continuation is present, advance it. A waiting continuation returns
   `StepResult::waiting`; a completed continuation commits its captured load
   and returns `StepResult::executed`.
5. Only when no continuation is active does execution proceed to
   `step_instruction_impl`, which fetches the next instruction and checks
   `interrupt_pending(state)` after the fetch and before decode.

[V] While the continuation is waiting, the shared-clock callback synchronizes
the interrupt-controller output into Cause.IP2. It does not call exception
entry or discard the in-flight load.

[V] The guarded continuation commit validates the captured instruction PC,
next PC, delay-slot state, source/destination snapshots, and prior pending-load
state. It commits the load transaction, advances PC, schedules the delayed GPR
write in CpuState, and publishes adjacent-instruction observer history exactly
once. The destination GPR is not updated immediately: the normal load-delay
slot remains pending.

## Boundary conclusion

[V] A maskable interrupt that becomes pending during a suspended internal load
is retained in Cause.IP2 while the current load remains active. The continuation
is resumed and its memory transaction is committed before the next instruction
fetch/interrupt check. The load result is then represented by CpuState's
ordinary delayed-load slot, not yet by the destination GPR.

[V] The interrupt check occurs after the next instruction fetch but before
decode/execution. The general exception-entry path calls `clear_pending_load()`.
Consequently, a pending load produced by the just-resumed continuation may be
cleared by interrupt entry before its value reaches the architectural GPR.
This is a concrete boundary interaction that the existing successful-load
path has not yet qualified; the fact that the bus transaction completed does
not prove that its delayed GPR write is preserved.

[V] The existing fault-injection regression proves that an IRQ raised while a
DMA-delayed load is suspended remains reflected in Cause.IP2 when the load
later takes a data-bus exception. It does not cover successful load retirement
followed by interrupt entry, nor does it establish what happens to the load's
pending GPR write.

## Coverage gap and next test

[H] A focused end-to-end regression should exercise the successful path:
raise a maskable IRQ while a bus-backed load is waiting on DMA, allow the DMA
owner to release the bus, resume and commit the load, then call the interpreter
again and verify that the pending interrupt is taken before the successor
instruction executes. It must explicitly determine whether the delayed load
value is required to reach its destination GPR before exception entry, and
compare that behavior with documented R3000A/PS1 exception semantics before
changing production code.

The regression should assert:

- The suspended instruction's PC and continuation identity remain stable
  throughout the wait.
- Cause.IP2 becomes set while the load is suspended.
- The memory sample occurs exactly once.
- The completed bus transaction is sampled and committed exactly once.
- The pending-load slot and destination GPR are captured immediately before
  interrupt entry and checked immediately afterward.
- The next instruction is not decoded or executed when the pending interrupt
  is accepted.
- EPC/Cause/Status and the interrupt vector match the existing general
  interrupt-entry contract.
- No DMA-owned bus waveform is cancelled or replayed by CPU interrupt entry.

No production behavior is changed by this audit. Do not move the interrupt
check ahead of continuation resumption: that would allow exception entry to
race with an instruction whose bus transaction is still owned or whose sample
has already become irreversible. Do not change pending-load exception behavior
until the successful-path regression and hardware/reference semantics establish
whether the current clearing behavior is correct.


## External reference qualification (2026-12-23)

The following references were reviewed to separate documented exception behavior
from the unresolved delayed-load question:

- [PSX-SPX CPU specifications — COP0 exception handling](https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/):
  documents Cause.BD/BT, interrupt exception code, the PS1 interrupt line
  mapping, and EPC behavior. In particular, interrupt return uses EPC as
  recorded; when BD is set, EPC points to the branch rather than the delay-slot
  instruction.
- [Inside the PlayStation — exception handling](https://psx.arthus.net/docs/PSX.pdf):
  describes R3000A exceptions as suspending normal instruction flow and
  transferring control to the kernel, including externally generated
  interrupts.

These references establish the architectural exception context, but the
reviewed passages do **not** specify whether an R3000A load-delay result that
is pending at the instant an interrupt is accepted must be committed to its
destination GPR, discarded, or otherwise preserved. They therefore do not
justify changing the current `clear_pending_load()` behavior.

A separate software implementation description reports a model in which an
exception lets the pending load land:
[XSPE MIPS model notes](https://scarletnx.github.io/manual/xspe/mips/).
This is useful as a differential-test lead only. It is not primary hardware
documentation and is not treated as proof of PS1 silicon behavior.

## Revised evidence status

[V] The PS1 references support the general COP0 interrupt, EPC, and branch-delay
rules described above.

[V] The reviewed public references do not settle the pending-load retirement
question at interrupt entry.

[H] A future differential test against an independently validated R3000A model
may help narrow the behavior, but agreement between software models alone
would still not constitute hardware qualification.

[R] Keep production exception/load behavior unchanged until a primary
R3000A/PS1 source, hardware trace, or sufficiently strong independent
qualification establishes the pending-load rule.
