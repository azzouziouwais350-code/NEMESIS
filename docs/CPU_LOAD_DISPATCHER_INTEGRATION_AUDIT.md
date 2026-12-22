# CPU Load Dispatcher Integration Audit

Status: pure dispatcher verified; live interpreter integration remains blocked by execution-order and bus-sampling requirements.

## Verified current implementation

The branch contains `CpuLoadDispatcherState` in
`engine/include/nemesis/mips/cpu_load_dispatcher.hpp`. It owns the paired
architectural memory-load state, bus-load transaction state, and external-bus
waveform session. Its helpers validate issue, grant/session start, final-strobe
sampling, waveform advancement, completion, result consumption, and
pre-session cancellation.

The latest CI run for the dispatcher commit completed successfully on all
four configured toolchains: GCC, Clang, AppleClang, and MSVC. This validates
the current unit/build matrix, not live interpreter behavior.

The live interpreter remains synchronous:

- `step_instruction_impl()` fetches/decode the instruction, estimates a
  load's complete latency with `cpu_load_cycles(address)`, then calls
  `execute_instruction_impl()`.
- The memory read is performed inside instruction execution through
  `CpuBusMemory::read8/read16/read32`; the value is immediately used to
  schedule the architectural pending-load slot.
- The outer `step_instruction(PsxBus&)` advances the shared bus/peripherals
  only after `step_instruction_impl()` returns.
- Instruction fetch may itself perform immediate reads on cache misses or
  uncached paths. Cache hits are internal.
- The existing architectural pending-load mechanism is separate from the
  external transaction state in `CpuState`.

## Integration blockers (do not bypass)

1. **Read side effects and sampling:** the current adapter performs a real
   read synchronously. A dispatcher must not call that read at issue and then
   repeat it at a later sampling edge. MMIO reads may consume FIFO entries,
   clear status, or trigger other side effects. One real read must occur at
   exactly one hardware-qualified point, and the sampled result must be kept
   for all later phases.

2. **Waveform granularity:** external-device transfers can contain multiple
   byte/halfword strobes. The dispatcher currently accepts one assembled
   32-bit sample only while the final strobe is active. The future executor
   must establish whether each strobe needs an individual data sample and
   assemble the final result without repeating peripheral reads. Do not infer
   this from the current helper's API.

3. **Instruction continuation:** the current interpreter executes the whole
   decoded instruction before charging elapsed cycles. Suspension therefore
   requires a persistent continuation containing the decoded instruction and
   all values needed to finish it, including effective address, source values,
   destination and old destination for LWL/LWR, PC/next-PC/delay-slot state,
   and pending architectural writes. Re-decoding after suspension is unsafe
   if architectural state or memory-mapped state has changed.

4. **Instruction fetch:** cache hits can overlap only if dependency rules allow
   it. Uncached fetches and cache refills are bus accesses and must interlock
   against a pending data transfer. The fetch path currently sits before
   decode/execution and can call the memory adapter directly.

5. **Exceptions and interrupts:** address, bus, reserved-instruction,
   arithmetic, and interrupt exceptions have existing precise state updates.
   A suspended load must define which operations can be interrupted, whether
   the read has already sampled, what happens to the pending architectural
   load, and how EPC/BD and delay-slot state are preserved. Cancelling CPU-side
   state cannot undo an MMIO side effect already performed.

6. **DMA and write queue:** the live DMA scheduler, CPU wait windows, and
   four-entry W-buffer are separate from the pure external-bus arbiter. The
   dispatcher must not silently become a second competing owner. DMA priority,
   CPU yield windows, KSEG1 flush rules, same-address read ordering, and DMA
   visibility of queued stores must remain consistent.

7. **Peripheral time:** the current outer wrapper advances the bus after
   instruction execution, while some waits inside `CpuBusMemory` advance
   bus/peripheral time immediately. A resumable executor must use one explicit
   cycle-advance path so that bus waveforms, DMA, timers, serial devices,
   HI/LO timing, and interrupt lines cannot be advanced twice or skipped.

## Required implementation sequence

1. Introduce a persistent decoded-instruction continuation without changing
   the current synchronous path. Unit-test capture and resume of PC, next PC,
   delay-slot status, operands, effective address, destination and pending
   writes.
2. Add a memory-read interface that separates request planning from the one
   actual read/sample callback. Prove exactly-once behavior with side-effecting
   MMIO test doubles.
3. Add a strobe-level sampler/assembler for 8-bit and 16-bit device widths.
   Verify byte order, partial final strobes, and failure in the middle of a
   multi-strobe transaction.
4. Route the dispatcher through the existing live DMA ownership policy rather
   than independently granting a second arbiter. Verify CPU/DMA interleavings
   and all release boundaries.
5. Add a single cycle scheduler that advances waveform, peripherals, HI/LO,
   timers, serial devices and interrupt state exactly once per cycle.
6. Resume the captured instruction and schedule its architectural load result
   through the existing one-instruction load-delay mechanism. Verify dependent
   consumers, independent cached ALU instructions, branches/delay slots,
   LWL/LWR, stores, and back-to-back loads.
7. Only then enable the path behind a test switch and compare it against the
   synchronous baseline. Keep the synchronous implementation as fallback
   until the complete acceptance matrix passes on all CI toolchains.

## Acceptance gate

Do not mark runtime load dispatch or load-shadow as complete until tests prove:

- one and only one real memory/MMIO read per load;
- correct sampling and assembly for each supported device width;
- no lost or duplicated peripheral cycles;
- precise PC, delay-slot, exception and interrupt behavior;
- correct DMA ownership and W-buffer ordering;
- correct architectural one-instruction load delay;
- region-specific overlap behavior against documented hardware measurements;
- unchanged synchronous-path regression results.

## Scope

This audit records verified implementation boundaries and defines the next
safe integration sequence. It does not claim cycle accuracy, does not alter
runtime behavior, and does not enable asynchronous loads.

## Additional scope boundary — dispatcher is external-bus-specific

The current type contract does not cover the proposed first RAM/scratchpad runtime tier. ExternalBusRegion is limited to BIOS ROM and expansion regions; begin_cpu_load_transaction_from_memory_request() requires an ExternalBusTransactionPlan; and CpuLoadDispatcherState stores an ExternalBusTransactionSession. These are not valid substitutes for an internal main-RAM or scratchpad transaction model.

Do not pass RAM/scratchpad addresses through a guessed DEVn_DELAY/COM_DELAY waveform. The first live backend must model internal-memory access separately: scratchpad is CPU-private, while main RAM participates in the existing live DMA/bus ownership rules. The shared instruction continuation and architectural load-delay retirement can be reused, but the transaction backend must be distinct or explicitly abstracted before CpuLoadExecutionState is wired into the interpreter.

The existing dispatcher remains a pure external-bus orchestration primitive. This finding changes no runtime behavior and does not close any Phase D gate.
