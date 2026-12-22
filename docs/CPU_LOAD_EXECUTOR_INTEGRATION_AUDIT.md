# CPU load executor integration audit

## Scope

This audit records the boundary between the newly tested CPU-load transaction
helpers and the currently executing PS1 interpreter/bus path. It deliberately
does not describe the helpers as an active runtime executor.

## Verified current execution path

- `CpuBusMemory::read8/read16/read32` first call `prepare_read`, then call
  the corresponding `PsxBus::read*` method synchronously.
- `prepare_read` drains relevant queued CPU writes, waits until the DMA
  controller reports the bus available for the address, and returns.
- `execute_instruction_impl` performs the memory read while executing the
  load instruction, transforms the returned value, and schedules the
  architectural pending-load register.
- `step_instruction(CpuState&, PsxBus&)` advances the shared peripheral/DMA
  clock by the accumulated instruction cycles after `step_instruction_impl`
  returns.
- The current `PsxBus` exposes DMA availability and cycle advancement, but
  the interpreter's `CpuBusMemory` does not own or advance an
  `ExternalBusTransactionSession` waveform for CPU loads.

These facts mean the existing path is synchronous and instruction-granular.
It does not yet invoke `read_cpu_memory_load_pipeline_at_active_strobe`.
The active-strobe and callback helpers are validated orchestration primitives,
not proof of a live cycle-by-cycle CPU bus executor.

## Required integration boundary

A real integration must not fabricate a CPU-owned external-bus session merely
from a DMA-available boolean. It must coordinate, in one owner:

1. CPU request decoding (virtual/physical address, width, merge context and
   destination register).
2. DMA arbitration and CPU grant timing.
3. The selected external-bus timing profile and immutable request plan.
4. Per-cycle waveform advancement and the hardware-qualified read sampling
   edge.
5. A callback that performs exactly one device read only after all guards
   pass. A callback failure must guarantee that it caused no externally
   visible device-side effect.
6. Retention of the sampled value through load transformation and architectural
   load-delay scheduling, without repeating the device read.
7. Exception dispatch only at a legal completion boundary; a sampled but
   incomplete read cannot be cancelled as if its device-side effects were
   reversible.

## Explicit non-goals for this increment

- Do not claim cycle-accurate R3000A external-bus timing.
- Do not infer the exact sampling edge from the active-strobe window alone.
- Do not replace DMA arbitration with a parallel CPU-only arbiter.
- Do not defer MMIO reads until timing is characterized and the scheduler can
  preserve all existing ordering and wait-state behavior.
- Do not change architectural load-delay behavior as part of bus plumbing.

## Acceptance criteria for a future runtime integration

- Tests prove no reader callback occurs before a matching CPU read strobe.
- Tests prove a failed preflight invokes no reader.
- Tests prove one successful read is never repeated on resume, retry, or
  exception handling.
- Tests cover RAM, scratchpad, MMIO FIFO/read-to-clear registers, and DMA
  contention separately.
- Tests prove sampled values survive until the architectural result is
  finalized and that exceptions cannot silently discard the device-side read.
- Existing interpreter, bus, DMA, and load-delay suites remain green on all
  supported CI toolchains.

## Internal-memory backend requirement

The current dispatcher and transaction plan are external-device-bus-specific: the region enum covers BIOS ROM and expansion regions, and the dispatcher requires an ExternalBusTransactionPlan plus an ExternalBusTransactionSession. They cannot directly represent the proposed first runtime tier of main RAM and scratchpad.

The internal-memory prototype must therefore use a separate transaction backend (or a deliberately backend-neutral transaction abstraction) rather than applying DEVn_DELAY/COM_DELAY timing to RAM. Scratchpad accesses remain CPU-private; main-RAM access must respect the live DMA controller and the existing W-buffer ordering rules. The common instruction continuation, exactly-once sample latch and architectural retirement contract may be shared.

Keep BIOS/expansion and MMIO on the synchronous path for this first slice. Do not enable a deferred path until the internal backend has independent cycle-level tests and differential results against the synchronous interpreter.


## Existing internal-memory arbitration regression

The current synchronous interpreter already has a focused integration regression in
`tests/test_mips_bus_execution.cpp` (the DMA4 CPU-wait section around lines
1194–1285): while DMA4 owns the shared bus, a cached CPU load from the 1 KiB
scratchpad completes without waiting for DMA ownership, while a subsequent
main-RAM load waits until the DMA block releases the bus. The test also checks
that the delayed-load state and timer progression remain coherent across the
wait.

This is evidence for the existing synchronous path's scratchpad-versus-RAM
arbitration boundary. It is **not** evidence that a persistent internal-memory
transaction backend exists, nor does it validate deferred sample/retirement,
per-cycle RAM latency, or DMA visibility of pending W-buffer entries.


### Linux/Windows CI validation

The internal-memory arbitration audit update and its follow-up bus-timing evidence update were validated by GitHub Actions on the active feature branch:

- Workflow 51025962879 (commit `3151498390cad726d958b8608fc98fd0a502b176`): Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC all completed successfully, including build and test steps.
- Workflow 51025974521 (commit `2ec41e98a7724d6a3aadc0f1f93dd0eb495eda78`): Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC all completed successfully, including build and test steps.

These runs validate the repository state and test suite for the documentation changes; they do not constitute implementation or validation of a deferred internal-memory transaction backend.
## KSEG0 scratchpad alias during DMA — Linux/Windows validation

The DMA4 internal-memory regression was extended to exercise a cached KSEG0
alias of the 1 KiB scratchpad while DMA owns the shared bus. The CPU load from
the alias completes without waiting for DMA, and the following main-RAM loads
retain their original instruction sequence and still wait for the DMA release.
The test also checks the delayed-load result from the alias access.

GitHub Actions workflow `51028096231` completed successfully for commit
`3db4178174d31515ffaa287a7fce9071252d5148`:

- Ubuntu/GCC — configure, build and tests passed.
- Ubuntu/Clang — configure, build and tests passed.
- Windows/MSVC — configure, build and tests passed.

This validates the synchronous scratchpad alias and DMA regression only. It
does not implement or validate a persistent deferred internal-memory backend,
and it does not change the provisional RAM timing model.



## Scratchpad data-mapping correction — Linux/Windows validation

The synchronous CPU read-readiness and generic bus-wait bypass now use
`GuestMemory::is_scratchpad_address()`, matching the data-memory translation
rules: KUSEG and KSEG0 scratchpad mappings are private to the CPU, while KSEG1
scratchpad aliases are not valid data-memory mappings. The older
`is_scratchpad_instruction_address()` helper remains intentionally limited
to instruction fetch, where every scratchpad alias must raise an instruction
bus error because scratchpad is data-only.

The focused assertions and cached KSEG0-alias/DMA4 regression are in
`tests/test_mips_bus_execution.cpp`. Commit
`9b28158663291dae3fc21bfdd880b0598627849c` was validated by workflow
`51032599142`: Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC all completed
configure, build and test successfully.

This resolves the stale audit claim that the data-read path used the
instruction-fetch classifier. It validates only the current synchronous
classification and arbitration path; a persistent internal-memory
transaction backend, invalid-KSEG1 active-DMA exception test, and deferred
sample/retirement path remain unimplemented.
