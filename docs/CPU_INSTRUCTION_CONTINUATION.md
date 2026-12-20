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
