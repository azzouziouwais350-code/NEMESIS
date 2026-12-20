# CPU load executor integration design

Status: design decision only. The live interpreter remains synchronous; this document does not enable a new execution path or claim cycle accuracy.

## 1. Verified baseline

The current interpreter path is instruction-granular:

- `CpuBusMemory::read8/read16/read32` calls `prepare_read`, then performs the corresponding `PsxBus::read*` synchronously.
- `prepare_read` drains relevant W-buffer entries and waits while the live `DmaController` reports the bus unavailable.
- The load instruction transforms the returned value and schedules the architectural pending-load register before the outer step advances the remaining shared bus/peripheral cycles.
- `CpuLoadDispatcherState` is a separately tested orchestration primitive. It owns a memory-load state, a bus-load state and an `ExternalBusTransactionSession`, but it is not owned by `PsxBus` or the interpreter.
- `ExternalBusArbiterState` is an isolated arbitration model. It has no device-readiness knowledge and is not the live `DmaController`.

The dispatcher and waveform helpers therefore cannot be wired into the interpreter by simply creating a second arbiter or by treating `cpu_bus_available_for()` as a CPU grant.

## 2. Architectural decision

**The live `DmaController` remains the sole authority for DMA ownership and CPU wait eligibility.** The external-bus waveform model must become a subordinate transaction/timing state associated with a grant that the live bus scheduler has already established. The isolated `ExternalBusArbiterState` remains useful for unit tests and must not independently arbitrate live traffic.

The future live ownership boundary is:

```text
Interpreter
  └─ persistent instruction continuation
       └─ CPU load request (decoded once)
            └─ PsxBus CPU transaction coordinator
                 ├─ W-buffer ordering / read preflight
                 ├─ live DmaController ownership and wait policy
                 ├─ external-bus waveform substate
                 ├─ one device-read callback
                 └─ shared cycle advancement
       └─ load transform + architectural load-delay scheduling
```

No second clock or second DMA scheduler is introduced. Every elapsed clock must be advanced through one bus-owned entry point that updates the waveform, DMA and peripherals, HI/LO timing, timers, serial devices and interrupt state exactly once.

## 3. Persistent execution state

Before changing runtime behavior, introduce a value-type continuation that captures everything required to finish one decoded instruction without re-fetching or re-decoding it:

- instruction word, decoded operation and instruction PC;
- current PC, next PC, branch/delay-slot state and any pending branch outcome;
- source register values and effective virtual/physical address;
- transfer width, signed/unsigned mode and merge-load old destination value;
- destination register and the pre-existing architectural pending-load slot;
- request/plan identity, sampled device value and a sample-valid latch;
- remaining instruction/bus wait state and whether the device-side read has occurred.

The continuation must be copied/committed transactionally: a rejected transition leaves the previous state unchanged. A sampled MMIO result is immutable until the instruction is completed or a precise exception policy explicitly handles it. Resume/retry must never invoke the device callback again.

The continuation is not allowed to retain references or pointers to temporary decoded-instruction objects. Any callback context must have a lifetime owned by the bus/device layer for the duration of the transaction.

## 4. Request, sample and completion phases

The live coordinator must expose distinct transitions:

1. **Preflight:** validate alignment, privilege, address translation, device mapping, width, W-buffer ordering and all architectural operands. This phase must not perform a device read.
2. **Wait/grant:** ask the existing bus/DMA scheduler for CPU eligibility. Do not infer a grant from a boolean that only reports current bus availability.
3. **Waveform:** advance the selected region's timing profile through the shared cycle scheduler. Snapshot request and timing fields at issue so mutation cannot silently change an active transfer.
4. **Sample:** invoke exactly one device callback at a hardware-qualified sampling point. The callback must either return a value with one completed device read or fail without any externally visible read-side effect.
5. **Transform:** perform sign extension, zero extension or LWL/LWR merge from the retained sample and the captured old destination value.
6. **Architectural completion:** schedule the result through the existing one-instruction load-delay mechanism, update PC/branch state exactly once, and release the continuation only at a legal completion boundary.

A failure before sampling may be cancelled without device-side effects. A failure after a successful MMIO sample cannot be treated as an ordinary cancellation.

## 5. Device width and multi-strobe policy

The current plan supports up to four device-width strobes, while the dispatcher callback captures one assembled 32-bit value on the final active strobe. This is not sufficient evidence to assert how every 8-bit or 16-bit device samples a wider CPU access.

Before runtime integration, characterize each supported mapping and define one explicit policy:

- per-strobe device reads with deterministic byte-lane assembly; or
- one atomic device callback at a qualified transaction edge, only where the device's actual access semantics support it.

Do not call `PsxBus::read32` once per strobe unless that is the verified device behavior: FIFO reads and read-to-clear registers can have side effects. Conversely, do not collapse several physical strobes into one device read without evidence. A failed later strobe must not cause earlier device side effects to be repeated on retry.

The first integration slice should be restricted to ordinary RAM, whose read is side-effect-free. MMIO FIFO and read-to-clear devices are a separate acceptance tier and must not be enabled until their access granularity is characterized.

## 6. W-buffer, DMA and peripheral ordering

The existing W-buffer semantics remain authoritative: same-address reads drain through the matching queued write; KSEG1 synchronization drains the queue; writes that can start DMA first drain older queued CPU writes. A new coordinator must preserve those rules and must not allow DMA to observe stale RAM or CPU reads to bypass older stores.

DMA readiness can change during CPU wait cycles. The live scheduler must re-evaluate requests at its existing arbitration boundaries and preserve channel priority, transfer-boundary release, startup delays and CPU yield windows. The waveform substate may only progress while the corresponding live bus ownership is held.

The cycle scheduler must have one owner. It must not advance `DmaController` once from the coordinator and again from the existing outer `step_instruction(PsxBus&)` wrapper.

## 7. Exceptions, interrupts and load delay

A continuation must preserve the exact instruction PC, next PC and delay-slot state required for EPC/BD handling. Interrupt recognition must occur at explicitly defined instruction/transaction boundaries, not at arbitrary points inserted into the current synchronous path.

Before a sample, a precise exception may discard a not-yet-observable load request if the architecture permits it. After a successful MMIO sample, the implementation must retain the sampled result and complete or otherwise resolve the instruction according to a documented hardware-compatible rule. It must not repeat the read or silently lose a FIFO/status side effect.

The existing architectural one-instruction load delay remains unchanged. The sampled result is only scheduled when the instruction's memory operation is architecturally complete. Dependent consumers, independent cached ALU instructions, branches, delay slots, back-to-back loads and LWL/LWR pairs require explicit regressions.

## 8. Implementation gates

Do not enable the new path until all gates pass:

| Gate | Required evidence |
|---|---|
| A. Continuation | Capture/resume tests preserve all PC, branch, operand and pending-load state without re-decode. |
| B. RAM-only executor | One callback, one sample, no duplicate read on pause/resume; synchronous baseline remains available. |
| C. Timing scheduler | One cycle advances each owned subsystem exactly once; no double-counted wait or peripheral cycles. |
| D. DMA/W-buffer | CPU/DMA contention, queue drain, DMA visibility and all release boundaries match existing regressions. |
| E. MMIO | FIFO, read-to-clear, wide accesses and failure paths prove correct side-effect granularity and exactly-once behavior. |
| F. Exceptions/load delay | EPC/BD, interrupt boundaries, sampled-read retention and architectural load delay are validated. |
| G. Platform CI | GCC, Clang, AppleClang and MSVC pass; runtime comparison against the synchronous path shows no regressions. |

Until all gates pass, keep the current synchronous interpreter as the production path. The current pure dispatcher tests validate state-machine helpers only, not the live CPU bus executor.
