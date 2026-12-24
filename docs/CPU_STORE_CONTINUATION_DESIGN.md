# CPU Store Continuation — Phase D Integration Audit

## Status

This document records a source-level audit of the timed interpreter and defines the acceptance contract for suspending and resuming a guest store when the CPU W-buffer cannot accept it immediately.

The captured-snapshot payload derivation is now implemented and unit-tested for all 13 operation/offset cases covering SB, SH, SW, SWL and SWR. This is a preparation primitive only: no guest-store continuation is claimed to be integrated into the live interpreter.

## Verified implementation boundary

The following observations were verified against the active `feature/r3000a-multiply-divide` branch:

1. `CpuState` owns a persistent `CpuInstructionContinuation` through `CpuLoadExecutionState::instruction`. The continuation record already has fields for the decoded instruction, instruction PC, next PC, delay-slot state, captured GPR operands, effective address, staged result and staged memory-write effects.
2. The generic continuation helpers can capture and suspend a memory instruction. The one-shot effect transfer checks that store instructions have a staged `memory_write_valid` effect.
3. `stage_cpu_instruction_store_from_snapshot()` derives the lane-positioned bus address, value and byte-enable mask exclusively from the captured instruction/effective-address/RT snapshot. It does not read live GPRs, access the bus, or enqueue a store.
4. The helper tests cover SB, SH, SW, SWL and SWR, including all four SWL/SWR offsets, and verify staged address/value/mask/operation plus one-shot reset behavior. Follow-up regression assertions also reject a second staging attempt while the same staged effect is still owned and reject a second effect-consumption attempt after the one-shot transfer/reset.
5. The helper and test commits passed GitHub Actions on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC (runs 51611939736 and 51611947155). The duplicate-stage/duplicate-consumption hardening passed all three CI jobs (run 51615602747). The current branch head also passed the full three-platform test and tests-disabled production-build matrix in workflow 51619676603.
6. The live `step_instruction(CpuState&, PsxBus&)` path resumes `resume_internal_memory_load()` before fetching another instruction. This is currently a load-specific resume path.
7. Timed store execution still reaches `execute_instruction_impl()` synchronously. Its memory-operation switch calls the `CpuBusMemory` write methods directly.
8. `CpuBusMemory::enqueue_store()` loops while the four-entry queue is full and calls synchronous `retire_one()`. It does not return a resumable wait result to the interpreter.
9. `CpuWriteBuffer::advance_retirement()` provides a bounded one-step adapter and preserves the FIFO head while bus ownership is denied. This API is not yet the instruction executor's continuation driver.
10. The existing `StepResult::waiting` contract is documented for bus-backed RAM loads; it is not currently emitted for a full-queue guest store.

Consequently, a full W-buffer during DMA can block inside the current store execution path. It is not accurate to describe this as guest instruction suspension/resumption.

## Newly verified integration constraint: instruction continuation vs. queue residency

The current prototype stores one `CpuStoreContinuationState` directly in
`CpuState`. Its `begin_cpu_store_continuation()` accepts a new operation
only when that record is `idle`. `CpuWriteBuffer::advance_retirement()`
currently advances the record from `enqueued` to `retired` only when the
matching stable queue ID reaches the FIFO head.

That coupling is useful for proving identity matching, but it is not yet a
valid production ownership model for a four-entry W-buffer: after a guest
store is enqueued, the CPU should be able to retire the instruction and
execute subsequent instructions while that entry remains queued. Keeping the
single instruction-continuation record occupied until the store reaches RAM
would unnecessarily serialize later guest stores and prevent the CPU from
using the remaining W-buffer slots.

The production design must therefore separate two lifetimes:

1. **Instruction continuation:** owns exactly one guest instruction only
   while it is suspended before enqueue. It is cleared/retired architecturally
   immediately after exactly-once publication into the W-buffer.
2. **Queue residency:** belongs to the W-buffer entry from enqueue until FIFO
   retirement. Its stable `entry_id` is sufficient to identify the entry;
   any additional retirement bookkeeping must be queue-owned or a bounded
   per-entry ledger, never a single instruction slot that blocks the next
   guest store.

The helper `release_cpu_store_continuation_after_enqueue()` now implements
the instruction-slot release boundary. A regression publishes one store,
releases the continuation slot, publishes a second store before the first
retires, then verifies that retiring the older entry does not acknowledge or
corrupt the second continuation. The two queue entries subsequently retire
in FIFO order and both RAM values are checked. This validates the ownership
primitive, not live interpreter suspension/resumption.

Consequences for the next implementation:
- Do not use the current CPU-owned single continuation record as a tracker
  for a store after it has been published.
- Preserve the queue ID on the entry, but make enqueue the point at which the
  guest instruction can complete and the continuation slot can be released.
- If retirement acknowledgements are retained for diagnostics, keep them in
  a four-entry queue-correlated structure and test wraparound, multiple
  enqueued stores, and out-of-order attempts to acknowledge IDs.
- The suspended instruction still must not be refetched or have its PC,
  delay-slot, pending-load, or exception effects applied more than once.
- Add a regression that enqueues a suspended fifth store, resumes execution,
  then allows at least two subsequent stores to occupy the other free W-buffer
  slots before the first suspended store itself retires.

This constraint was found by tracing the actual ownership in
`CpuState::cpu_store_continuation_`, the `begin_cpu_store_continuation()`
idle-phase precondition, and the matching-ID callback in
`CpuWriteBuffer::advance_retirement()`. It must be resolved before claiming
live store continuation integration.

## Required store continuation contract

A production implementation must satisfy all of the following before the Phase D store-continuation item can be marked complete:

- Capture the fetched instruction word and decoded operation exactly once, together with instruction PC, next PC, delay-slot metadata, source register values and effective address.
- Calculate and retain the exact store payload and byte-enable mask before yielding. This includes the lane transformations for `SB`, `SH`, `SW`, `SWL` and `SWR`.
- Preserve the existing DCIC discard-store behavior, privilege checks, alignment exceptions and instruction-cache-isolation path. A yielded store must not later be reinterpreted under changed source registers or COP0 state.
- If the W-buffer has capacity, enqueue the captured store exactly once and retire the instruction normally.
- If the W-buffer is full, advance at most one bounded retirement step per interpreter call. When the bus is denied, return `StepResult::waiting` without refetching or re-executing the guest instruction.
- On resume, validate the captured continuation and continue the same pending operation. Do not recalculate its effective address or store data from live GPRs.
- Once a queue slot is available, enqueue exactly once, then publish the architectural PC/delay-slot and delayed-load effects exactly once.
- Preserve FIFO order and the existing dependent-read, KSEG1 and DMA-start ordering rules.
- Define and test exception/interrupt boundaries while suspended. In particular, do not accept a new guest instruction or overwrite the continuation while a store owns a pending retirement.
- Define reset/cancellation semantics without silently losing an already-enqueued or already-committed store.

## Required regression matrix

Tests must cover:

1. Each of the five store operations with a non-full queue.
2. A full four-entry queue while DMA continuously denies CPU bus access: the first call yields, the continuation remains stable, and the PC does not advance.
3. DMA yield/release followed by resumption: the fifth store is enqueued once and all five writes become visible in FIFO order.
4. All `SWL`/`SWR` offsets and byte-enable masks across a yield.
5. Source GPR mutation attempts while suspended: the captured address/data must remain authoritative or the operation must report a continuation conflict without duplicate effects.
6. Delay-slot store suspension and correct branch-target retirement.
7. Pending delayed-load writeback ordering relative to the suspended store.
8. Interrupt/exception observation at the chosen resume boundary.
9. Reset while waiting, plus reset after the store has been enqueued.
10. No duplicate enqueue, no duplicate RAM commit, and no skipped queue entry under retry/error paths.

## Recommended implementation sequence

1. Add a dedicated persistent store-execution record or extend the existing composite continuation with an explicitly typed store phase. Avoid making the load dispatcher pretend to own a store transaction.
2. Split store preparation from architectural instruction retirement: validation and payload/mask capture first, queue insertion second, PC/register publication last.
3. Add a bounded store-resume driver that uses `CpuWriteBuffer::advance_retirement()` once per call and returns `waiting` when the bus is denied.
4. Integrate the resume check before instruction fetch in `step_instruction(CpuState&, PsxBus&)`, alongside but independent from the internal-memory-load resume path.
5. Add the regression matrix above, then validate GCC, Clang and MSVC builds/tests through GitHub Actions.

## Validation boundary

The payload-staging primitive is validated by cross-platform CI, but this remains a source-level preparation step. It does not claim physical-console W-buffer timing, autonomous background draining, DMA visibility of pending CPU stores, or completed guest-store suspension. The Sony timing-source discrepancy and the provisional one-clock retirement adapter remain documented in `WRITE_QUEUE_INTEGRATION_AUDIT.md`.


## Exception and cancellation boundary clarification

The current generic instruction-continuation phase `suspended` records that
the effective address has been captured; for a store it does not, by itself,
prove that a W-buffer entry has been enqueued. A store can still be rejected
by alignment/privilege validation before any queue side effect, and the
existing exception regression intentionally allows an address exception to
replace that pre-enqueue store attempt. Do not blanket-reject exceptions or
cancellation for every suspended store based only on the generic phase.

Conversely, once a store has actually been enqueued, it must not be
cancelled, replaced by an exception, or enqueued again. The current
continuation does not yet carry a durable `store_enqueued`/queue-entry
identity marker, and the live interpreter does not yet resume stores. The
next implementation must introduce an explicit store lifecycle distinction
(for example: captured, validated, payload_staged, enqueued, retired) and
define the exception/cancellation boundary from that state, not from the
load-oriented `sample_valid` flag or generic `suspended` phase.

This clarification follows the existing regression
`store exception supersedes normal staged instruction effects`: that case
captures a store address in a branch delay slot and then raises an address
error before any W-buffer enqueue. It must remain valid while the resumable
store path is being built.