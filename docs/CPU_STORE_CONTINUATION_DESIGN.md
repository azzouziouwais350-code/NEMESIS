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

The dedicated `CpuStoreContinuationState` now carries an explicit lifecycle:
`captured`, `validated`, `payload_staged`, `enqueued`, and `retired`.
Cancellation is legal only before publication. Once the queue accepts the
payload, the stable queue-entry ID—not the generic load continuation's
`sample_valid` flag—defines the publication boundary. The helper
`release_cpu_store_continuation_after_enqueue()` frees the instruction slot
after publication; queue residency then belongs to the W-buffer entry.

The existing regression `store exception supersedes normal staged
instruction effects` remains an important pre-publication rule: an alignment
or other architectural exception before enqueue may supersede the staged
attempt. A published store, in contrast, must never be cancelled, replaced by
an exception, or enqueued again. The helper lifecycle and queue-ID tests
validate these ownership rules, but do not yet exercise the live interpreter.

## Current live-interpreter control-flow audit

The following additional details were checked directly in
`engine/src/mips/interpreter.cpp`:

1. `step_instruction(CpuState&, PsxBus&)` synchronizes COP0 Cause.IP2 and
   resumes the internal-memory-load continuation before calling
   `step_instruction_impl()`. There is no corresponding store-resume check.
2. `step_instruction_impl()` performs privilege/address checks, fetches and
   decodes the instruction, updates the shadow decode observer, evaluates
   PC/data breakpoints, and computes fetch/load/HI-LO timing before invoking
   `execute_instruction_impl()`. A resumed store must be handled before the
   next instruction fetch, not by allowing this path to decode the same PC
   again.
3. The memory-operation switch captures `rs_value` and `rt_value` at
   execution entry. Store cases call the write lambdas; the normal
   architectural PC, delay-slot, pending-load and GPR effects are committed
   only after the switch returns successfully. This gives a natural
   separation point, but a waiting result must bypass the normal completion
   and timing/publication path.
4. `CpuBusMemory::queueable_store()` excludes KSEG1 and delegates the
   remaining classification to `PsxBus::can_queue_cpu_write()`. The new
   continuation driver must therefore be restricted to the same queueable
   RAM domain. MMIO, scratchpad, cache-isolation and KSEG1 paths must retain
   their existing semantics rather than being routed through the generic
   queued-store lifecycle.
5. The current `enqueue_store()` still loops on `queue.full()` and calls
   synchronous `retire_one()`. `CpuWriteBuffer::advance_retirement()`
   advances one bounded wait/transfer step and preserves the FIFO head when
   arbitration denies the bus, but it does not itself capture or retire the
   guest instruction.
6. `CpuStoreContinuationState` now also carries `CpuStoreArchitecturalGuard`.
   `capture_cpu_store_architectural_guard()` snapshots PC, next-PC, delay-slot
   state and the complete pending-load tuple; `cpu_store_architectural_guard_matches()`
   checks those values plus both captured source GPR values before a retry. The
   helper rejects inconsistent pending-load tuples and is tested against
   mutations to pending-load value, source register, PC and delay-slot state.
   This is a preparatory pure helper only: the live interpreter does not yet
   capture or consult it.
7. The interpreter's current exception conversion occurs after
   `execute_instruction_impl()`. The store-resume path must explicitly
   distinguish pre-enqueue validation failures (which may raise the ordinary
   exception) from post-enqueue states (which must never replay or cancel the
   published write).

This audit narrows the next implementation to a dedicated store execution
continuation, a pre-fetch resume branch, and a guarded architectural commit
routine. It does not mark the live store path complete. The regression matrix
above remains the acceptance gate.

## Follow-up interpreter dispatch audit

The live memory-operation switch was re-read after the lifecycle primitives landed. The following control-flow details are confirmed in `engine/src/mips/interpreter.cpp`:

- `execute_instruction_impl()` snapshots the current instruction PC, sequential PC, delay-slot flag, and source GPR values before dispatch. The effective address is derived from the captured `rs_value` plus the sign-extended immediate.
- The common memory-operation case performs the user-mode address-range check before any memory operation. `SH` and `SW` alignment checks occur in their respective store cases. `DCIC` discard-store state is sampled before dispatch.
- Cache-isolated stores take the instruction-cache tag/data path. They must not be redirected into the ordinary RAM W-buffer continuation.
- Ordinary `SB`/`SH`/`SW` use the byte/half/word write methods; `SWL`/`SWR` derive aligned word payloads and byte-enable masks before calling `write_masked32` when the memory adapter provides it.
- In the live `CpuBusMemory` adapter, queueable stores ultimately enter `enqueue_store()`. When the four-entry queue is full, that function repeatedly calls synchronous `retire_one()`; it does not yield a bounded wait result to the interpreter.
- The common architectural retirement block (PC/next-PC, delay-slot transition, pending-load writeback/clear and destination write) runs only after the memory-operation switch returns successfully. This gives a viable split point, but only if a yielded store preserves the pre-dispatch snapshots and the pending-load state without entering that retirement block.
- `step_instruction(CpuState&, PsxBus&)` resumes internal-memory loads before calling `step_instruction_impl()`, hence before the next instruction fetch. There is no equivalent store-resume dispatch today.

This audit narrows the implementation boundary but does not change runtime behavior. The next code change must keep cache-isolated writes and DCIC-discarded writes on their existing synchronous semantics, and must not turn KSEG1/MMIO/non-queueable stores into W-buffer entries. The bounded wait driver belongs in the PsxBus step path, with a pre-fetch store-resume check and an explicit queue-capacity/publication phase. The interpreter must not fetch a second opcode while the captured store owns the pending instruction slot.


## Resume-state contract before live integration

The continuation must be treated as an architectural transaction, not merely a saved store payload. Before changing the interpreter, its persistent snapshot and resume guard must cover at least:

- **Instruction identity:** raw instruction word, decoded store operation, instruction PC, sequential PC, effective address and delay-slot state.
- **Operand identity:** captured `rs`/`rt` register indices and values, with the staged aligned bus address, data and byte-enable mask.
- **Delayed-load pipeline:** pending-load valid bit, destination register and value as observed when the store first executes. Resume must neither write this tuple twice nor consume a newer tuple after CPU state has diverged.
- **Architectural guard:** current PC/next-PC, delay-slot flag, source-register values and pending-load tuple must still match the captured pre-retirement state. A mismatch must fail closed; it must not silently replay a store.
- **Publication boundary:** before W-buffer enqueue, validation failure may take the ordinary architectural exception path and the continuation may be cancelled. After enqueue succeeds, the queue entry ID owns the write; the interpreter must never enqueue it again or cancel it because of a later exception/reset path.
- **Timing ownership:** record which instruction and bus-wait cycles have already been charged. A repeated `step_instruction()` call must advance only the bounded pending retirement work and must not charge fetch/decode/execute timing a second time.
- **Pipeline observer:** update adjacent-instruction/shadow history only at the same successful architectural retirement boundary as PC and delayed-load effects. A waiting attempt must not appear as a completed instruction.
- **Interrupt boundary:** define whether an interrupt may be taken while a store is waiting for queue capacity. Whichever policy is selected, the store must remain ordered and the continuation must not be overwritten by exception entry.

The current state structure already captures several of these fields, but the pending-load snapshot and complete resume guard are not yet present. This contract is an implementation prerequisite, not evidence that suspension has been delivered. The acceptance matrix above remains mandatory.


## Architectural guard helper (pre-integration)

The continuation record now has a pure architectural guard for a future suspended-store retry. Capture is permitted only while the continuation is pre-publication (`captured`, `validated` or `payload_staged`), and it requires the caller's PC, next-PC and delay-slot state to match the captured instruction. The pending-load tuple is validated as a coherent `(valid, register, value)` snapshot; a valid load to `$zero` and a nonzero register/value when no load is pending are rejected. Resume matching checks the live PC/next-PC/delay-slot state, captured `rs`/`rt` values and all pending-load fields.

Regression coverage verifies an unchanged snapshot, rejects mutations to pending-load value, source `rt`, PC/next-PC and delay-slot state, and confirms the guard remains usable after continuation validation and payload staging. GitHub Actions runs **51661395531** (commit `ffbce8f`) and **51661414886** (commit `cfaf535`) passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests and tests-disabled production builds.

This does not change the live execution path: `CpuBusMemory::enqueue_store()` still retires synchronously when the W-buffer is full, and `step_instruction()` still has no store-continuation resume branch. The architectural guard is now a tested prerequisite, not evidence that Phase D store suspension is complete.
