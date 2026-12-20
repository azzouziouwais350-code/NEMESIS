# CPU Write Queue Integration Audit

## Status

The four-entry `CpuWriteQueue` primitive is now connected to timed CPU execution through `CpuBusMemory`. The queue remains persistent in `CpuState` across instruction-adapter instances.

## Implemented behavior

- Timed CPU `SB`, `SH` and `SW` stores to ordinary main RAM enqueue aligned word entries with little-endian byte-enable masks.
- `SWL` and `SWR` now generate their corresponding partial-word lane masks on the timed bus path. Cache-isolated stores retain the instruction-cache path; generic memory adapters retain a read/modify/write fallback.
- Queue entries are retired strictly FIFO. A full queue retires its oldest entry before accepting another store.
- A CPU read from a word with pending stores retires through the newest queued store to that canonical RAM word, including all older entries.
- RAM aliases are canonicalized to the 2 MiB backing-store offset, so reads through another 2 MiB mirror still detect pending writes.
- Any KSEG1 read or write drains the complete queue before the access.
- CPU writes to DMA channel-control (CHCR) registers and DPCR drain older buffered CPU stores before starting or enabling a DMA transfer.
- During an active DMA transfer, timed CPU stores to ordinary main RAM can continue entering the CPU-local W-buffer. The DMA remains the bus owner; queued stores are not made visible in RAM until the CPU receives a bus window.
- If the W-buffer fills during DMA, the next store stalls while the oldest entry waits for CPU bus availability. A RAM or I/O read likewise waits for the DMA to yield/release the bus; KSEG1 accesses additionally drain the complete queue before the access.
- When an explicit synchronization point requests retirement, the queue waits for CPU bus availability, writes the masked word to main RAM, then advances the shared bus by one modeled clock. If a DMA yield window occurs while such a retirement is already pending (for example, a full-queue store or dependent read is blocked), retirement can make progress in that window; this is not an autonomous background drain.
- MMIO and scratchpad stores are not enqueued. Non-queueable accesses retain their normal bus/device routing.
- I_STAT/I_MASK are modeled as 32-bit on-die registers whose byte-enable signals are ignored for `SB`/`SH`: the source value is shifted according to the addressed lane and applied to the full register. I_STAT keeps write-zero-to-clear behavior; I_MASK is limited to the 11 implemented interrupt lines. These partial-store bus semantics are covered by `test_psx_bus` and passed the four-platform CI workflow `50616626500`. A timed CPU-interpreter regression now additionally executes `SB` to I_MASK+1, `SH` to I_MASK+2 and `SB` to I_STAT+1, confirming the actual instruction-to-MMIO path and expected register results; all four CI environments passed in workflow `50617487974`. These MMIO operations bypass the ordinary-RAM W-buffer, as intended by the current queue eligibility rule.
- The `SWR` path no longer bypasses the common masked-store helper.

## Validation boundary and remaining work

- The one-clock retirement cost is a provisional functional timing model, not a hardware-calibrated R3000A W-buffer timing result.
- **Sony W-buffer timing evidence (primary-source refinement):** Sony's *PlayStation Technical Note — Speed of D-cache* (1996-01-25, S. Okamoto) states that enqueueing a store takes one CPU cycle; draining a word to main RAM takes one to four cycles; in consecutive stores the first may take four cycles and following stores one cycle each; a write to a new 1 KiB RAM page takes four cycles. It also explicitly says software cannot predict the start of a W-buffer flush or inspect its status. The note adds that each store instruction occupies one W-buffer segment, so four byte stores fill the four-entry FIFO. Source: https://psx.arthus.net/sdk/Psy-Q/DOCS/TECHNOTE/DCACHE.PDF. These observations constrain retirement cost but do not define a deterministic autonomous-drain start condition or arbitration schedule. Accordingly, NEMESIS must not infer a fixed "flush starts after N CPU cycles" rule from these measurements.
- **Timing-model consequence:** the existing one-clock retirement step remains a provisional bus-visibility mechanism used only after an explicit synchronization path has requested retirement; it must not be interpreted as the measured hardware cost of committing a store. A future scheduler integration should represent (1) enqueue latency, (2) a pending/active retirement state, (3) per-store commit cost including page/sequential effects, and (4) bus arbitration separately. The start condition remains an explicit approximation until hardware traces or a stronger reference establish it.
- PSX-SPX documents that ordinary stores do not update/invalidate the I-cache and that code loaded by CD-ROM DMA requires an explicit `FlushCache`; the cache controller apparently does not observe DMA writes to RAM. A NEMESIS CD-ROM DMA3 regression now verifies stale cached instruction execution after the RAM sector transfer, followed by execution of the new instruction after explicit line invalidation. The test passed Linux GCC, Linux Clang, macOS AppleClang and Windows MSVC in workflow 50615355916. References: https://psx-spx.consoledev.net/ps1/kernelbios/file-execute-and-flush-cache/ and https://psx-spx.consoledev.net/memorymap/.
- CPU-issued CHCR and DPCR writes are ordered against older buffered stores for explicit channel starts and DPCR re-enables. DMA requests initiated outside timed CPU execution are not automatically coupled to `CpuState` queue ownership.
- **Scheduler integration finding (code audit):** `step_instruction(CpuState&, PsxBus&)` advances peripherals only after `step_instruction_impl` returns. `CpuBusMemory::retire_one()` is called only from explicit queue synchronization paths (`drain_all`, `drain_through`, or full-queue handling); there is no per-cycle callback from the shared bus scheduler into `CpuState::write_queue()`. Therefore cached ALU/NOP execution does not autonomously retire pending stores, even if elapsed cycles or DMA yield windows pass. A blocked retirement can use a yield window because it is already waiting for bus access, but an otherwise idle nonempty queue remains untouched. This distinction is now explicit to prevent the existing yield-window tests from being misread as proof of asynchronous W-buffer behavior.
- The W-buffer is CPU-local rather than a DMA request channel. PSX-SPX documents that the CPU may enqueue up to four writes during DMA, while a RAM/I/O read or a fifth queued write stalls until DMA completes; it also documents CPU execution windows between SyncMode 1 blocks, SyncMode 2 list entries, and SyncMode 0 chopping intervals. References: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/ and https://psx-spx.consoledev.net/memorymap/. Sony's PlayStation technical note on D-cache speed describes W-buffer retirement as variable (one to four cycles for a word, with page/consecutive-write effects) and explicitly says software cannot predict the flush timing: https://psx.arthus.net/sdk/Psy-Q/DOCS/TECHNOTE/DCACHE.PDF. In NEMESIS, queued stores currently retire only at explicit synchronization points (dependent read, KSEG1 access, full queue, or CHCR/DPCR ordering); there is no autonomous background drain while the CPU executes unrelated cached instructions or during an otherwise available DMA yield window. This is a known functional/timing gap, not a validated model of the hardware's asynchronous retirement. The cited material also does not explicitly define what data a DMA read observes when an earlier CPU store is still pending in the W-buffer. Both retirement scheduling and DMA visibility remain open hardware-trace/reference-test questions.
- CPU exception/reset functional behavior now has targeted coverage: `CpuState::reset()` clears a pending entry, while a queued RAM store survives a SYSCALL exception and is committed when the handler performs a KSEG1 read. These tests establish queue preservation/drain ordering, not hardware-specific exception latency.
- Regression tests now cover all four `SWL`/`SWR` offsets, mirrored RAM read-after-write forwarding, KSEG1 read/write draining, adapter-level fifth-store retirement and CPU-issued OTC CHCR ordering. A cache-isolated integration regression now also proves that `SWL`/`SWR` update isolated cache data while an older RAM W-buffer entry remains queued and invisible, then drains normally after leaving isolated mode. The test is covered by the four-platform CI run for commit `30b58aca`.
- The current `execute_instruction` non-timed APIs intentionally retain their direct memory semantics; the integrated queue is used by `step_instruction(CpuState&, PsxBus&)`.

## Required follow-up tests

- [x] Four pending stores followed by a fifth, proving oldest-first retirement and no data loss.
- [x] All byte lanes for `SB`, `SH`, `SWL` and `SWR` in the timed interpreter bus tests.
- [x] `SWL`/`SWR` at every offset, including multiple pending writes to the same word.
- [x] KUSEG/KSEG0/KSEG1 aliases and 2 MiB mirrored addresses.
- [x] KSEG1 read and write drains.
- [x] DMA CHCR and DPCR ordering before explicit CPU-triggered starts (OTC DMA path covered).
- [x] CPU can fill the W-buffer while DMA4 owns the bus; a fifth store waits for a modeled DMA yield window before retiring the oldest entry.
- [x] KSEG1 read drains queued stores and waits for bus availability after DMA yields.
- [x] Reset clears pending queue entries.
- [x] A pending store survives a SYSCALL exception and is drained by the handler's KSEG1 read.
- [x] Cache-isolated `SWL`/`SWR` data-path regression: verifies isolated cache words are updated, a pre-existing RAM W-buffer entry remains queued and RAM-invisible, and the queued store drains after leaving isolated mode. Four-platform CI passed for commit `30b58aca`.
- [x] CD-ROM DMA3-to-I-cache visibility: a sector transfer overwrites a previously cached instruction; the CPU continues to execute the stale cached instruction until explicit line invalidation. Four-platform CI passed in workflow 50615355916.
- [x] Cache TAG-mode integration with a pending W-buffer store: an isolated `SW` updates cache tag/valid metadata while an ordinary RAM store remains queued and RAM-invisible; the queue drains after leaving isolated mode. Four-platform CI passed in workflow `50615526451`.
- [x] CPU `LH` read from interrupt-controller I_STAT and `SH` write to I_MASK wait for DMA6 OTC bus ownership to end; the integration regression passed all four CI environments in workflow `50615727778`.
- [x] CPU `LBU` read from the CD-ROM status register waits for DMA6 OTC bus ownership to end; the integration regression passed all four CI environments in workflow `50615991482`.
- [x] CPU `SB` write to the SIO1 data register waits for DMA6 OTC bus ownership to end; the integration regression passed all four CI environments in workflow `50616187713`.
- [ ] Determine DMA read visibility/order relative to CPU stores still pending in the W-buffer, and validate W-buffer retirement during each DMA interruption mode against reliable hardware traces or established reference tests.
- [ ] Timing calibration against reliable hardware measurements or established reference tests.

## Validation boundary

Passing the queue data-structure tests and CPU bus integration tests proves only the covered functional ordering. It does not prove complete bus timing accuracy, DMA arbitration fidelity or full R3000A compatibility.
