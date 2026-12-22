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

## Current platform validation policy

The required CI matrix is Linux and Windows only: GCC and Clang on Ubuntu, and MSVC on Windows. macOS/AppleClang validation is postponed until macOS support is resumed. Historical workflow results above remain evidence for the commits and toolchains tested at that time; they are not a requirement to keep macOS in the current matrix. This policy change does not alter CPU implementation requirements.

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

## Live interpreter boundary review

A source review of `engine/src/mips/interpreter.cpp` confirms the current execution order and the exact boundary that a deferred path must replace.

### Current synchronous order

1. `step_instruction_impl()` validates the instruction address, fetches/decodes the instruction and determines the modeled load wait count.
2. It calls `execute_instruction_impl()` immediately.
3. For `lb/lbu/lh/lhu/lw/lwl/lwr`, the memory-operation switch calls the `CpuBusMemory` read adapter synchronously. The adapter first performs W-buffer ordering and waits for DMA/bus availability, then calls `PsxBus::read8/read16/read32`.
4. The instruction's architectural PC/load-delay effects are committed in the same interpreter call.
5. Only after `execute_instruction_impl()` returns does the PS1 bus overload advance the remaining instruction/fetch cycles through `CpuSharedClockScheduler`.

This means the existing path does not currently expose an instruction-suspended state between issue and data sampling. Merely invoking `begin_cpu_load_execution()` around the existing read would create bookkeeping around a read that has already happened, not deferred execution.

### Consequences for a correct deferred path

- The deferred path must branch before the synchronous load cases perform their memory read. It must preserve the decoded instruction, original PC/next-PC, delay-slot flag, source-register snapshots, destination pre-load value, effective virtual address, transfer width and merge semantics.
- The load's memory sample must occur only at a bus waveform/strobe boundary selected by the real bus executor. The coordinator's callback validates lifecycle state but does not choose a hardware edge or grant a bus.
- The existing `CpuBusMemory::prepare_read()` combines W-buffer draining and external-bus waiting. Those responsibilities must be separated or exposed as explicit stages before a deferred request can be advanced cycle-by-cycle. Do not call `PsxBus::read*` before the qualified sample.
- The local scheduler object in the `PsxBus` step overload is currently used synchronously for one instruction call. A multi-call suspended instruction needs a clearly owned progression contract so that each elapsed cycle advances bus/peripherals, HI/LO and IRQ synchronization exactly once.
- Instruction fetch/refill timing and data-read timing are distinct. A deferred data load must not replay an instruction-cache fetch or charge its refill latency a second time when resuming.
- The synchronous `GuestMemory` overload and direct `execute_instruction()` API must retain their current behavior unless a separate, explicit compatibility design is approved.
- The existing load-delay commit currently occurs in the common instruction retirement tail. A deferred load must stage the architectural continuation and apply that tail exactly once after successful sampling/completion; it must not commit the destination register at issue time.
- Pre-sample bus faults may be converted into the existing architectural exception path. Post-sample exceptions must not discard or retry a read whose device side effect may already have occurred.

### Read preparation split (runtime groundwork)

The synchronous `CpuBusMemory` adapter now exposes the read-preparation boundaries separately:

- `prepare_read_ordering(address)` performs the existing W-buffer ordering step (KSEG1 drains all entries; cached/other paths drain through the newest conflicting 64-byte region).
- `read_bus_available(address)` performs a non-blocking availability query. Scratchpad is treated as CPU-private; other reads query the bus controller's CPU read eligibility.
- `advance_read_wait_cycle()` advances exactly one shared clock cycle and reports scheduler failure.
- `wait_for_read_bus(address)` preserves the old synchronous behavior by polling availability and advancing one shared cycle per unavailable result.

The public synchronous read methods still run ordering first, then the wait loop, then the actual `PsxBus::read*` call. Therefore the refactor does not yet defer the data sample, does not create a persistent transaction across calls, and does not change MMIO policy. It provides a cycle-steppable wait boundary only. CI for commit `e61418315a6ad7f2a9100e108401547f3b8cabde` completed successfully across the configured toolchain matrix (workflow `51013035891`). This validates the read-wait boundary refactor and existing regression suite; it does not establish a persistent deferred transaction or prove live suspend/resume behavior. Focused regression coverage for a true deferred read is still required.

### Safe integration boundary

The first runtime prototype should be a separate RAM/scratchpad-only execution path, selected explicitly by the PS1 bus stepper. It should not be implemented by adding more conditionals to the synchronous memory adapter. The synchronous path remains the fallback and reference oracle.

Before enabling that path, add tests that independently prove: (a) instruction issue performs no data read; (b) no read occurs while DMA owns the bus; (c) exactly one read occurs at the qualified sample edge; (d) a suspended instruction does not refetch/redecode or double-charge fetch cycles; (e) resume commits PC, delay-slot and load-delay effects exactly once; and (f) a pre-sample fault leaves no active CPU session. Keep MMIO on the synchronous path and keep cross-master DMA visibility of pending W-buffer stores unresolved until hardware evidence exists.

### Review verdict

The unified state owner and pure lifecycle coordinator are suitable foundations, but the live interpreter needs an explicit suspend/resume boundary and a bus-cycle driver before they can safely be used. No runtime integration is approved by this review. Phase D remains open.

## Backend scope correction — internal memory versus external device bus

A type-level review found that the current deferred dispatcher is specifically an **external-device-bus** model, not a generic RAM transaction engine. ExternalBusRegion enumerates BIOS ROM and expansion regions only, and begin_cpu_load_transaction_from_memory_request() requires an ExternalBusTransactionPlan. CpuLoadDispatcherState also owns an ExternalBusTransactionSession. None of these types currently represents a main-RAM or scratchpad transaction.

The first proposed runtime tier (main RAM and scratchpad) therefore needs a distinct internal-memory transaction backend. Do not feed RAM/scratchpad requests through the external DEVn_DELAY/COM_DELAY waveform. Keep scratchpad CPU-private, and route main-RAM bus contention through the existing live DMA ownership policy. The common instruction continuation and architectural retirement rules can be shared, but transaction timing and ownership must be backend-specific.

This is an additional integration gap beyond the previously listed lifecycle, clock, DMA and differential requirements. It is a design correction only: no runtime path was changed and no new hardware timing behavior is claimed.
## Internal-memory backend design record

The design-only boundary and acceptance sequence are now recorded in
`docs/CPU_INTERNAL_MEMORY_BACKEND_DESIGN.md`. It keeps main RAM/scratchpad
transactions separate from the external BIOS/expansion waveform and defines
the required address, arbitration, W-buffer, shared-clock, exactly-once sample
and differential-test gates.

The source review also identified one address-classification discrepancy
that must be resolved before runtime integration: the interpreter's
`is_scratchpad_instruction_address()` recognizes a KSEG1 scratchpad mirror
after physical masking, while `GuestMemory::translate()` explicitly rejects
KSEG1 scratchpad accesses. The existing private-bus bypass uses the former
helper. This review does not change runtime behavior; the mapping-accurate
classifier and focused tests are a prerequisite for the internal backend.

No RAM latency waveform has been added. `PsxBus::cpu_load_cycles()` remains an
instruction-level provisional baseline, not a qualified sample schedule.
MMIO remains synchronous, DMA remains the sole bus-grant authority, and
cross-master visibility of W-buffer entries remains unresolved.

The design record is documentation only. The live interpreter still uses the
synchronous path and Phase D remains open.
