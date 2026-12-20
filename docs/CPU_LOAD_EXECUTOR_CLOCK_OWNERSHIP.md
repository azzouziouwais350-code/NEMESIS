# CPU load executor: verified clock-ownership boundary

Status: source-level integration note. No runtime behavior is changed. The synchronous interpreter remains authoritative.

## Scope

This note narrows the next implementation problem to the exact clock-advancement ownership in the current CPU load path. It supplements `CPU_LOAD_EXECUTOR_DESIGN.md` and `CPU_LOAD_EXECUTOR_INTEGRATION_AUDIT.md`; it does not claim that a resumable executor is active.

## Verified source facts

### 1. Data access is synchronous

In `engine/src/mips/interpreter.cpp`, the local `CpuBusMemory` adapter implements `read8`, `read16` and `read32` as:

1. `prepare_read(address)`;
2. direct call to the corresponding `PsxBus::read*` method;
3. return to the instruction implementation, which transforms the value and schedules the architectural pending load.

There is no continuation suspension point between the request and the device read. A load instruction either completes its memory access in the same interpreter call or returns an access error.

### 2. Some bus wait clocks are advanced inside the adapter

`CpuBusMemory::wait_for_bus` loops while `PsxBus::cpu_bus_available_for(address, is_read)` is false. Each loop iteration calls:

- `PsxBus::advance_cpu_cycles(1)`;
- `CpuState::advance_hilo_cycles(1)`;
- interrupt-line synchronization into COP0 Cause.

This is a live wait path against the existing `DmaController`; it is not an external-bus waveform grant.

### 3. W-buffer retirement also advances the shared bus clock

`CpuBusMemory::retire_one` waits for bus availability, retires one queued CPU write through `PsxBus::retire_cpu_write`, pops the queue entry, then advances the bus and HI/LO clocks by one cycle and synchronizes the interrupt line.

Therefore, a load's preflight may consume clocks before the actual read, including clocks spent draining older CPU stores.

### 4. Instruction clocks are advanced after instruction execution

The `step_instruction(CpuState&, PsxBus&)` wrapper constructs `CpuBusMemory`, calls `step_instruction_impl` with an elapsed-cycle output, then calls `PsxBus::advance_cpu_cycles(elapsed_cycles)` once after the instruction implementation returns.

Inside `step_instruction_impl`, instruction timing includes fetch/refill and HI/LO interlock costs. HI/LO time is advanced there, while the returned elapsed count is used by the outer wrapper to advance the bus/peripherals.

### 5. The shared bus advancement function owns multiple devices

`PsxBus::advance_cpu_cycles` advances SIO0, SIO1, timers, CD-ROM and the live DMA controller. The DMA controller receives the shared `GuestMemory`, interrupt controller, CD-ROM controller and SPU transfer state.

A coordinator that independently advances DMA or peripherals would duplicate this work. A coordinator that advances only the waveform while the wrapper continues to advance the same elapsed cycles must still prove that waveform time is not counted twice or detached from DMA ownership.

## Consequence for a resumable executor

The current code has two distinct clock paths:

- **Eager synchronization clocks:** bus-wait and W-buffer-retirement clocks consumed inside `CpuBusMemory`.
- **Deferred instruction clocks:** instruction/fetch/interlock elapsed clocks returned to the outer step wrapper and applied after `step_instruction_impl`.

A future executor must represent both categories explicitly. It must not collapse them into one guessed `load_cycles` value, and it must not advance any cycle category in both the adapter/coordinator and the outer wrapper.

The first live integration must choose one of two mutually exclusive ownership designs and test it:

1. **Centralized step scheduler:** the interpreter returns a structured cycle delta; one bus-owned scheduler applies every elapsed cycle exactly once to DMA, peripherals, HI/LO and waveform state.
2. **Persistent per-cycle scheduler:** the CPU continuation advances a shared scheduler incrementally, and the outer wrapper no longer reapplies clocks already consumed by that continuation.

The design must preserve the current observable order of W-buffer retirement, DMA arbitration, memory sampling, interrupt-line synchronization, HI/LO completion and architectural load-delay scheduling. The choice cannot be made by adding another call to `advance_cpu_cycles` around the existing wrapper.

## Safe first-slice boundary

Before deferring any read, add a RAM/scratchpad-only transaction path with these properties:

- The request is fully validated before issue: decoded operation, virtual and physical address, access width, alignment, privilege, destination and LWL/LWR merge value.
- Only side-effect-free RAM/scratchpad reads are eligible. MMIO stays on the synchronous path.
- The active transfer retains its sampled value and cannot invoke the read callback twice.
- The live `DmaController` remains the sole owner of DMA arbitration and CPU wait eligibility.
- W-buffer ordering is unchanged, including same-address forwarding/drain behavior and KSEG1 synchronization.
- The clock model accounts for eager wait/retirement clocks and deferred instruction clocks without duplication.
- The architectural pending-load slot and branch/delay-slot state are committed exactly once.
- A feature-disabled or baseline mode preserves the existing synchronous execution path for differential tests.

Do not infer that every address in main RAM or scratchpad is automatically ready: address validation, cache-isolation behavior, aliases and DMA contention still need explicit coverage.

## Required regression matrix before enabling the path

| Area | Required assertions |
|---|---|
| Clock accounting | One scheduler tick advances DMA, SIO, timers, CD-ROM and HI/LO exactly once. |
| Bus wait | Each wait clock is counted once; a changing DMA request is re-evaluated at the live scheduler's arbitration boundary. |
| W-buffer | Same-address reads see prior queued stores; KSEG1 drains in order; DMA-start writes preserve visibility ordering. |
| RAM load | LB/LBU/LH/LHU/LW/LWL/LWR retain width, sign extension and merge semantics. |
| Scratchpad | CPU-private access remains available during external DMA ownership where currently specified. |
| Continuation | Pause/resume preserves instruction PC, next PC, delay slot, operands, old RT and pending-load state without re-decode. |
| Exactly once | A successful sample survives resume and cannot trigger a second memory callback. |
| Exceptions | Pre-sample faults do not manufacture a sample; post-sample paths do not silently discard the result. |
| Differential behavior | Synchronous and executor modes agree on architectural state and memory for deterministic RAM-only instruction traces. |
| CI | GCC, Clang, AppleClang and MSVC pass all existing and new tests. |

## Current decision

No production executor is enabled by this note. The immediate implementation prerequisite is a single explicit cycle-accounting contract shared by `CpuBusMemory`, the future transaction coordinator and `step_instruction(PsxBus&)`. Only after that contract has direct tests should RAM/scratchpad reads be deferred. MMIO remains excluded until per-device read granularity and irreversible side effects are characterized.
