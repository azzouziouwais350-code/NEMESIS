# CPU load execution cohesion audit

Status: source-level audit and integration contract. This document does not enable deferred execution or change runtime behavior.

## Verified current state

The future load path currently has three independently stored continuation objects in `CpuState`:

- `CpuInstructionContinuation`: decoded instruction, instruction PC/next PC, operands, delay-slot state, effective address, sampled/raw result flags, staged architectural effects and exception snapshot.
- `CpuMemoryLoadState`: instruction word/PC, virtual address, destination and merge context, previous architectural pending-load slot, transfer width, transformed result or pre-sample fault.
- `CpuLoadTransactionState`: virtual/physical address, transfer width, destination and merge context, raw sampled value and exactly-once sample flag.

They are persisted separately and exposed through independent mutable accessors. `CpuState::reset()` clears all three, but there is no composite operation that owns all three phase transitions.

The bus/memory pair already has several paired helpers: begin, pending, sample, complete, consume, fault and pre-sample cancel. These validate only selected identity fields. They do not include the decoded-instruction continuation in the same transaction.

## Cohesion gaps

1. **Instruction identity is not fully joined.** The memory request retains instruction PC and word; the instruction continuation retains decoded operation and PC. Existing paired memory/bus checks do not compare these fields because the bus request does not carry them.
2. **Transfer shape needs one canonical validation.** Memory state stores byte count; bus state stores an enum width; decoded operation determines signedness and LWL/LWR merge semantics. The coordinator must validate all three before issue.
3. **Address identity is partial.** Memory and bus compare virtual address, destination, old RT and merge flag. Physical address comes from the bus plan only. The future composite owner must retain the validated translation/physical address and reject plan mutation.
4. **Instruction continuation is not coupled to paired consume.** A bus/memory result can be consumed while the instruction continuation remains suspended or mismatched. Conversely, staged instruction effects must not publish before the matching transformed load result is ready.
5. **Cancellation policy has two meanings.** Ordinary pre-sample cancellation must reject any irreversible sample. Architectural exception entry may abandon a completed operation, but only as part of one explicit transition that also records the exception and prevents retry.
6. **Reset is currently the only global clear.** It clears the three objects, W-buffer, cache and HI/LO state, but no normal-operation API enforces a single lifecycle owner.

## Required composite lifecycle

Before live interpreter integration, introduce one facade/coordinator over the existing data structures. It should not create a second DMA arbiter, perform reads, or advance clocks.

- `begin`: validate decoded load operation, decoded RT, instruction PC/word, effective address, width, alignment/privilege result, old RT, prior pending-load snapshot and external-bus plan. Build temporary next states and publish all three only if every validation succeeds.
- `grant/pending`: accept only the matching request identity; the live `DmaController` remains the sole authority for grant and CPU wait eligibility.
- `sample`: accept exactly one raw value only after the existing qualified bus-sampling check. All three continuations must agree on instruction identity, virtual/physical address, width and destination before any state is changed.
- `complete`: transform the retained raw sample according to the decoded operation; stage delayed-load and PC/delay-slot effects. Do not publish architectural effects yet.
- `retire/consume`: atomically consume the memory and bus results and move the instruction continuation to its ready-to-retire state. The interpreter's architectural load-delay rule remains authoritative.
- `fault`: pre-sample bus faults transition all relevant states together. Post-sample exceptions must retain the fact that the read occurred and may abandon the instruction only through explicit exception entry; they must never make the read eligible for retry.
- `cancel`: ordinary cancellation is legal only before sampling. Reject partial cancellation and leave every state unchanged on rejection.
- `reset`: clear the composite lifecycle together with write queue and shared scheduler continuation.

## Invariants and tests

- Every active state describes the same instruction PC, instruction word, virtual address, destination and access width.
- The bus physical address and waveform plan are immutable after validated begin.
- No sample is possible unless instruction, memory and bus phases all describe the same active load.
- Exactly one successful read callback per operation; duplicate sample and resume-after-sample cannot invoke it again.
- Rejected transitions leave every participating object byte-for-byte unchanged.
- Complete-before-sample, consume-before-complete and partial cancellation are rejected.
- Pre-sample fault is terminal and does not fabricate a sample.
- A post-sample exception cannot turn a sampled operation back into an unsampled request.
- LWL/LWR retain the original RT merge value and byte lane; LB/LBU/LH/LHU/LW preserve width and sign extension.
- The previous architectural pending-load slot and branch-delay metadata remain immutable snapshots until retirement.
- Reset clears all continuation objects and prevents stale resume.

Required tests include mismatched PC/word/address/physical address/width/destination, invalid operation class, partial begin rejection, duplicate sample, duplicate consume, complete-before-sample, pre-sample fault, post-sample exception, partial cancel rejection, reset-then-resume rejection, and differential comparison against the synchronous interpreter.

## Clock ownership remains a separate gate

This coordinator must not advance time. The existing interpreter has eager clocks for bus waits and W-buffer retirement plus deferred instruction clocks advanced by the outer step wrapper. A single shared scheduler must be designed and tested before any persistent load is integrated into the live interpreter. It must advance DMA, peripherals, HI/LO and interrupt synchronization exactly once per cycle while preserving current ordering.

## Integration decision

Keep the synchronous interpreter as the production path. The first enabled deferred path remains restricted to validated main RAM/scratchpad reads, with MMIO synchronous, until the composite lifecycle, shared clock scheduler, W-buffer ordering, exception behavior and four-platform CI all pass.
