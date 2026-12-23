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
state. It then applies the completed load's architectural effects, advances
PC, schedules the delayed GPR write, and publishes adjacent-instruction
observer history exactly once.

## Boundary conclusion

[V] A maskable interrupt that becomes pending during a suspended internal load
is therefore retained in Cause.IP2 while the current load remains the active
instruction. The continuation is resumed and committed before the next
instruction fetch/interrupt check. This preserves an instruction boundary:
the interrupt does not preempt the middle of the load transaction, and the
load is not silently discarded after its memory sample.

[V] This is consistent with the existing fault-injection regression: an IRQ
raised while a DMA-delayed load is suspended remains reflected in Cause.IP2
when the load later takes a data-bus exception. That test exercises the
faulting-load path, not successful retirement followed by interrupt entry.

## Coverage gap and next test

[H] A focused end-to-end regression should still exercise the successful path:
raise a maskable IRQ while a bus-backed load is waiting on DMA, allow the DMA
owner to release the bus, resume and commit the load, then call the interpreter
again and verify that the pending interrupt is taken before the successor
instruction executes.

The regression should assert:

- The suspended instruction's PC and continuation identity remain stable
  throughout the wait.
- Cause.IP2 becomes set while the load is suspended.
- The memory sample occurs exactly once.
- The completed load retires once and schedules its normal delayed write.
- The next instruction is not executed when the pending interrupt is accepted.
- EPC/Cause/Status and the interrupt vector match the existing general
  interrupt-entry contract.
- No DMA-owned bus waveform is cancelled or replayed by CPU interrupt entry.

No production behavior is changed by this audit. In particular, do not move
the interrupt check ahead of continuation resumption: doing so would allow
exception entry to race with an instruction whose bus transaction is still
owned or whose sample has already become irreversible.
