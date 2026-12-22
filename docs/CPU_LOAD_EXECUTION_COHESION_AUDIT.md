# CPU load execution cohesion audit

Status: lifecycle validation and unified CPU-state ownership are verified. The coordinator is not yet orchestrated by the live interpreter; this document does not enable deferred execution or change memory-access runtime behavior.

## Verified current state

The deferred-load support includes a composite `CpuLoadExecutionState` over the instruction continuation and the memory/bus dispatch state. It provides lifecycle operations for begin, start, sample, advance, complete, consume, retire, cancel and reset.

`CpuState` now owns exactly one `CpuLoadExecutionState` storage member for this deferred-load lifecycle. The legacy accessors `cpu_load_transaction()`, `cpu_memory_load()` and `instruction_continuation()` remain available as compatibility views into the corresponding subobjects of that composite state; they do not own separate storage. The new `cpu_load_execution()` accessor exposes the composite directly. Reset clears the composite owner.

The ownership regression in `tests/test_cpu_state.cpp` verifies that mutable and const legacy accessors refer to the same subobjects as the composite accessor, and that reset returns the lifecycle state to its idle/default condition.

The coordinator validates request identity across participating state: operation, raw instruction, instruction PC/next PC, effective address, destination, merge semantics and transfer width. The lifecycle validator additionally enforces legal phase combinations rather than accepting identity-matched but phase-inconsistent objects.

The legal phase matrix is:

- **Issued:** instruction suspended; memory and bus issued; no active session, sample or result.
- **Granted:** instruction suspended; memory pending; bus granted; session active or released-complete; no sample or result.
- **Sampled:** instruction suspended; memory pending; bus sampled; both sample flags set; no completed result.
- **Completed:** instruction ready to resume; memory and bus completed; sample and result valid; bus session released.
- **Consumed:** instruction continuation remains ready to retire; memory and bus are idle; session is reset; result is marked consumed.

Consumed state is checked as a distinct terminal lifecycle state, not forced through the ordinary active-phase matrix.

## Validation evidence

The lifecycle tests in `tests/test_external_bus_transaction.cpp` verify coherence at begin, start/grant, sample, complete, pre-retirement and consume boundaries. They also mutate the state into invalid phase combinations and verify that the coherence validator rejects them.

The ownership tests in `tests/test_cpu_state.cpp` verify alias identity for both mutable and const accessors, plus reset behavior.

The latest CI run for commit `a5d873105afcd3815df4b3dcdef0242831012a30` completed successfully on all four configured toolchains:

- GCC: configure, build and tests passed.
- Clang: configure, build and tests passed.
- MSVC: configure, build and tests passed.
- AppleClang: configure, build and tests passed.

Workflow: https://github.com/azzouziouwais350-code/NEMESIS/actions/runs/51001409560

## Remaining integration gaps

Unified storage ownership is not equivalent to live deferred-load execution. Existing interpreter adapters can still use the compatibility accessors, but the coordinator's lifecycle transitions are not yet orchestrated by the live interpreter. It is not yet a live RAM/scratchpad transaction engine and does not own DMA arbitration, shared-clock advancement, actual memory reads, MMIO side effects or architectural exception entry.

Before live interpreter integration, the following must be separately designed and validated:

1. **Live lifecycle orchestration:** define exactly where interpreter issue, grant, sample, completion, consume and retirement transitions occur, without duplicating or desynchronizing continuation state.
2. **DMA grant ownership:** `DmaController` remains the sole authority for bus grants and CPU wait eligibility. The coordinator must not create a second arbiter.
3. **Shared clock:** integrate bus/peripheral, HI/LO and IRQ synchronization exactly once per cycle, preserving bus/peripherals → HI/LO → IRQ order. Do not mix eager and deferred advancement or double-count cycles.
4. **Memory transaction semantics:** first deferred tier remains main RAM and scratchpad only. MMIO stays synchronous until access widths and read side effects are characterized.
5. **W-buffer ordering:** preserve FIFO retirement and the verified 64-byte read hazard. DMA visibility of unretired CPU W-buffer stores remains unresolved; do not encode an unverified cross-master policy.
6. **Architectural retirement:** preserve load-delay behavior, branch-delay metadata, exception snapshots and exactly-once sampling. A sampled read must never become eligible for retry after a later exception.
7. **Differential tests:** compare the deferred RAM/scratchpad path against the synchronous interpreter across normal loads, merge loads, stalls, interrupts, exceptions and DMA contention.

## Integration decision

Keep the synchronous interpreter as the production path. Do not connect `CpuLoadExecutionState` to `step_instruction_impl` yet. Unified ownership and lifecycle phase validation are verified, but Phase D remains open until live lifecycle orchestration, shared-clock, DMA, memory-transaction and differential integration gates are met.
