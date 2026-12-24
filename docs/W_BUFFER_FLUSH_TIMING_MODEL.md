# PS1 W-buffer Flush Timing Model

## Status

Design specification only. This document does not change CPU execution, queue retirement, bus arbitration, or the default timing profile. The production implementation remains the provisional model described in `WRITE_QUEUE_INTEGRATION_AUDIT.md`.

## 1. Verified integration boundary

The current code has four distinct responsibilities:

- `CpuWriteQueue` in `engine/include/nemesis/mips/write_queue.hpp` stores up to four aligned words and byte-enable masks in FIFO order. It has no clock or bus dependency.
- The timed interpreter's `CpuBusMemory::enqueue_store()` waits for a free queue slot and enqueues the store. It does not independently advance a dedicated W-buffer enqueue clock.
- `CpuWriteBuffer::advance_retirement()` performs one bounded attempt: on a denied bus grant it advances one shared clock slot and retains the FIFO head/progress; on a grant it commits and retires the entry. `retire_one()` remains a synchronous compatibility wrapper that loops over bounded attempts.
- Read hazards, KSEG1 accesses, full-queue pressure and CPU-issued DMA-control ordering request retirement explicitly. There is no per-cycle callback that autonomously drains an otherwise idle nonempty queue.

The current one-cycle retirement is a provisional synchronization step. It is not a calibrated measurement of a physical W-buffer transfer.

## 2. Evidence and unresolved timing

Two Sony-authored documents publish different sequential-write costs:

| Source and stated condition | 1 write | 2 writes | 3 writes | 4 writes |
|---|---:|---:|---:|---:|
| Sony 1996 *Speed of D-cache*: consecutive writes | 4 | 5 | 6 | 7 |
| Sony 1998 *PlayStation Hardware*: words on the same 1 KiB page | 4 | 6 | 8 | 10 |

Both sources also describe a four-entry FIFO and a one-cycle write into the W-buffer. The 1996 note describes one-to-four-cycle W-buffer-to-RAM writes and a four-cycle cost for a write on a new page. The 1998 manual says a full FIFO stalls the next store until a slot is freed.

References:
- Sony 1996 technical note: https://psx.arthus.net/sdk/Psy-Q/DOCS/TECHNOTE/DCACHE.PDF
- Sony 1998 hardware manual, Chapter 2: https://archive.org/download/SCE-Hardware-Aug1998/Hardware_djvu.txt
- Sony 1998 manual archive record: https://archive.org/details/SCE-Hardware-Aug1998

The available evidence does not explain the difference between the two sequential-write tables. Their conditions must not be silently treated as identical. The documentation also does not establish a deterministic autonomous flush-start threshold or a complete interaction between flush progress and every DMA grant pattern.

## 3. Design invariants

Any future implementation must preserve these invariants:

1. **FIFO:** stores reach main RAM in enqueue order, including overlapping byte lanes.
2. **Four-entry capacity:** a fifth store cannot be accepted until a queue slot is released.
3. **Read-after-write:** a dependent read cannot sample stale RAM; it must wait through the newest relevant queued store and all older FIFO entries.
4. **Exactly-once commit:** a queue entry is committed to RAM once, and only once.
5. **Bus ownership:** W-buffer progress cannot invent CPU bus grants or bypass the live DMA controller.
6. **Single clock owner:** all elapsed cycles advance peripherals and interrupt synchronization through `CpuSharedClockScheduler`, exactly once.
7. **No speculative hardware claims:** an unverified flush trigger or DMA visibility rule must remain an explicit approximation, not an asserted hardware fact.
8. **Failure safety:** a failed bus operation or scheduler transition must not silently drop a queued store or duplicate a committed store.

## 4. Proposed separation of concerns

The model should be split into independently testable policies and state:

### A. Queue structure — existing `CpuWriteQueue`

Keep capacity, FIFO order, address, value and byte enables here. Do not add clocks, bus arbitration, page timing or autonomous flush decisions to this container.

### B. Enqueue timing policy

Represent the one-cycle W-buffer insertion cost as a separately accounted CPU timing event. Before charging it, reconcile it with the existing base instruction cycle so a store instruction is not charged twice. This accounting must be proven with a per-step cycle ledger.

### C. Flush-start policy

A flush-start policy decides *when* pending entries become eligible for retirement. Keep this independent from transfer cost.

Initially, only the existing explicit synchronization requests are authoritative: full-queue pressure, dependent-read ordering, KSEG1 draining and CPU-issued DMA-control ordering. An autonomous/background policy must remain disabled until a defensible trigger rule is found or is clearly labelled as an approximation.

### D. Transfer timing profile

A source-specific profile estimates the cost of a sequence of W-buffer-to-RAM writes. It must preserve the source's stated conditions and provenance. Candidate profiles may be used in isolated tests or diagnostics, but neither profile becomes the default production timing without reconciliation and validation.

The profile interface should express:
- the source/semantics identifier;
- the number of consecutive writes in the current run;
- the physical 1 KiB RAM page identity;
- the transfer cost in CPU clock units;
- whether a page transition resets the run.

Do not collapse the 1996 consecutive-write figures and the 1998 same-page table into one hybrid formula.

### E. Bus-progress driver

A driver consumes transfer cycles only while the live bus policy permits CPU progress. It must use the existing bus grant decision and shared scheduler. DMA ownership can pause progress without changing the queue's FIFO contents.

### F. Commit boundary

The future model must explicitly define when the RAM write becomes visible relative to the final transfer cycle. The current implementation commits before advancing its provisional one-cycle retirement step. A replacement must not change this ordering accidentally; a new ordering requires source evidence and dedicated read-after-write tests.

## 5. Suggested state machine

The model can be expressed with the following conceptual states:

- **Idle:** no retirement has been requested; queued stores remain pending.
- **Requested:** an explicit synchronization or configured flush policy has requested retirement.
- **WaitingForBus:** a transfer is pending, but the live bus arbiter denies CPU access.
- **Transferring:** the current entry has a nonzero remaining transfer budget.
- **CommitReady:** the transfer budget is complete and the entry can be committed exactly once.
- **Complete:** the entry is committed and removed; the next FIFO entry may be considered.
- **Error:** the operation stopped without silently discarding an uncommitted entry.

The state machine must be resumable across instruction steps if a transfer can be suspended by DMA. It must not infer that a queued entry is being transferred merely because unrelated CPU cycles elapsed.

## 6. Required test plan before production integration

### Pure policy tests

- Verify each source-specific timing profile against its published table.
- Verify that a 1 KiB page transition resets the appropriate run state.
- Test first, middle and last word positions in a run.
- Test the boundary immediately before and after a 1 KiB page change.
- Verify invalid inputs and counter overflow are rejected without mutating state.

### State-machine tests

- No progress while the live bus grant is denied.
- Resume after a later CPU grant without losing remaining transfer budget.
- A queue entry is committed exactly once.
- A failed commit leaves the entry available for a controlled retry or terminal recovery.
- Partial byte-enable masks survive the entire transfer unchanged.
- FIFO order is preserved across pauses and ring-buffer wraparound.

### Interpreter and scheduler tests

- Reconcile enqueue timing with the existing instruction base-cycle accounting.
- Prove each modeled transfer cycle advances the shared bus/peripheral clock exactly once.
- Verify interrupt-line synchronization at every elapsed-cycle boundary.
- Verify dependent reads see the newest pending store and never sample stale RAM.
- Verify DMA ownership pauses CPU transfer progress without inventing DMA visibility of uncommitted CPU stores.
- Verify a pending retirement resumes correctly after a resumable instruction wait.

### Hardware characterization gate

Before enabling autonomous flush behavior or selecting a production transfer profile, record the exact source passage and condition being modeled. Where source documents disagree, keep the disagreement visible and seek a trace, a stronger primary source, or a controlled physical-console experiment. A passing software test proves implementation consistency, not physical-console equivalence.

## 7. Implementation sequence

1. Add a pure timing-profile type and tests, without connecting it to `CpuWriteBuffer`.
2. Add a resumable flush state machine with a fake bus-progress driver and deterministic unit tests.
3. Integrate the driver with the real live bus grant and `CpuSharedClockScheduler`, preserving the existing explicit retirement triggers.
4. Add differential cycle-ledger tests and run the complete GitHub Actions matrix.
5. Only after the evidence gate, evaluate an explicitly configured autonomous flush approximation. Do not silently enable it as a hardware-accurate default.

## 8. Current decision

No production timing change is approved by the evidence currently available. The next code change should be an isolated, pure policy/state-machine implementation with no effect on the interpreter until its tests and cycle-accounting contract are validated.


## 9. Bounded runtime adapter status

`CpuWriteBuffer::advance_retirement()` now exposes one bounded retirement
attempt. It returns `waiting_for_bus` after exactly one denied-bus wait slot,
retaining the active FIFO head and `CpuWriteFlushProgress` in `CpuState`.
A later call can continue from that state. A granted one-cycle retirement
preserves the existing visibility order: commit RAM, remove the FIFO head,
mark progress complete, then advance the shared scheduler.

`retire_one()` and the existing interpreter call sites still use a synchronous
loop around this bounded API. Therefore the interpreter does **not** yet yield
a guest instruction or return `StepResult::waiting` for W-buffer pressure.
The new bounded entry point is an integration seam, not a claim that full
instruction suspension/resumption is enabled.

A DMA-contention regression exercises repeated calls to the bounded adapter,
checks that the queue head and cursor survive each wait, and verifies the
eventual RAM value and empty-queue result. This test validates software
state retention and exactly-once retirement under the current model; it does
not establish physical-console transfer timing or DMA visibility of pending
stores.


### Commit failure recovery

The bounded adapter first advances the granted transfer to `commit_ready`, then attempts the RAM write. A failed RAM commit leaves both the FIFO head and the `commit_ready` progress record intact; a subsequent call retries the same head. The final shared-clock retirement slot is advanced only after the RAM write succeeds and the queue entry is removed. This avoids advancing progress after an already-visible RAM write, which could otherwise make an error path retry that write.
