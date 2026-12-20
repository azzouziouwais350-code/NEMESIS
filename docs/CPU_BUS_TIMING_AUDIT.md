# CPU bus timing audit

## Scope

This note records the current CPU-side memory timing approximation and the evidence required before calling it hardware-accurate. The timed interpreter advances attached peripherals from the elapsed instruction, fetch, memory-wait and HI/LO interlock cycle estimate.

## Current implementation

`PsxBus::cpu_load_cycles()` currently returns:

| Region | Current value | Evidence and model limitation |
|---|---:|---|
| Scratchpad (1 KiB) | 1 cycle | On-chip SRAM, no external bus access |
| On-die I/O range | 5 cycles | PSX-SPX measured load baseline for the shared on-die decoder |
| Main RAM mirrors | 7 cycles | PSX-SPX measured `lw` cost including the issue cycle; occasional DRAM-refresh stalls can add cycles |
| Other regions | 1 cycle | Uncharacterized fallback |

These values are used as fixed per-instruction costs for timed CPU loads. The 7-cycle main-RAM baseline and 5-cycle on-die baseline follow the measured PSX-SPX load-timing description. The model does not yet reproduce DRAM-refresh variation, the partial overlap of a load with independent following instructions, or the additional stall when a second load starts before the first has completed. The same region cost is currently applied to byte, halfword, unaligned and word loads; equivalence across all load widths is not independently established.

### CPU write queue integration

The timed interpreter now owns a persistent four-entry CPU W-buffer in `CpuState`. Ordinary main-RAM `SB`, `SH`, `SW`, `SWL` and `SWR` stores enqueue masked word entries. The current integration implements:

- FIFO retirement, including oldest-first retirement when a fifth store arrives.
- Read-after-write ordering: a read from a word with pending stores retires through the newest matching entry, including older entries.
- Canonicalization of the 2 MiB RAM mirrors for pending-store matching.
- Full queue drain before any KSEG1 access.
- Full drain before timed CPU writes to DMA CHCR or DPCR, so a CPU-issued channel start or DPCR re-enable cannot overtake older buffered stores.
- Bus-availability waits for explicit retirement; a blocked retirement can progress when DMA yields the bus.
- No W-buffer enqueue for MMIO or scratchpad accesses. Those retain their normal device/memory routing.
- Reset clears the queue; an exception preserves queued stores until a later explicit synchronization point.

A queued store is not immediately visible in backing RAM. The current one-clock retirement step is only a provisional functional bus-visibility cost after an explicit synchronization path has requested retirement; it is not the measured hardware cost of committing a word.

### Autonomous retirement remains unimplemented

The current scheduler has no per-cycle callback into the CPU-local W-buffer. Consequently, unrelated cached instruction execution does not autonomously retire pending stores, and an otherwise idle W-buffer does not drain merely because a DMA interruption window becomes available. A blocked retirement can use such a window because it is already waiting for bus access; that is distinct from autonomous background retirement.

A regression test queues an ordinary cached-RAM `SW`, executes eight unrelated cached NOPs across instruction-cache lines, and verifies that the queue entry remains pending and backing RAM remains unchanged. This test locks down the current implementation boundary; it is not a claim about real hardware behavior or an eight-cycle hardware threshold.

DMA visibility/order relative to CPU stores still pending in the W-buffer is also unresolved. CPU-issued CHCR/DPCR ordering is covered, but DMA requests initiated outside timed CPU execution are not automatically coupled to `CpuState` queue ownership.

## Evidence and discrepancy

Sony's *PlayStation Technical Note — Speed of D-cache* (1996-01-25, S. Okamoto) describes a four-entry W-buffer:
- Enqueueing a store takes one CPU cycle.
- Draining a word to main RAM takes one to four cycles.
- In a consecutive sequence, the first store may take four cycles and following stores one cycle each.
- Writing to a new 1 KiB RAM page takes four cycles.
- Software cannot predict when a W-buffer flush begins or inspect its status.
- Each store instruction occupies one W-buffer segment.

These measurements constrain enqueue and retirement costs but do not define a deterministic autonomous-drain start condition or full bus-arbitration schedule. NEMESIS must not infer a fixed flush start after a chosen number of CPU cycles.

The R-buffer description and the measured instruction timing must not be conflated. The psx.wiki CPU overview describes the internal R-buffer path as four cycles from main memory into the buffer plus one cycle from the buffer to the CPU (five cycles for that data path). PSX-SPX's dedicated CPU load-timing section separately reports a measured `lw` cost of seven cycles including the one-cycle issue, with occasional extra DRAM-refresh stalls; it also describes load-shadow overlap with independent following instructions. The current seven-cycle baseline therefore follows the dedicated measured instruction-level result, not a five-cycle total inferred from the R-buffer component description. Remaining work is to model overlap, back-to-back load hazards, refresh variation and load-width behavior rather than replacing seven with five.

Sources:
- https://psx.wiki/hardware/cpu/
- https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
- https://psx.wiki/tests/cpu-loads/
- https://psx-spx.consoledev.net/memorymap/
- https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- https://psx.arthus.net/sdk/Psy-Q/DOCS/TECHNOTE/DCACHE.PDF

## Required validation

- [ ] Model the measured load-shadow overlap, back-to-back load serialization, DRAM-refresh variation and independently verify byte/halfword/unaligned load timing.
- [ ] Measure instruction fetch, data load and device-register read costs separately.
- [ ] Add a distinct W-buffer retirement state and timing policy, including per-store commit cost, sequential-store and 1 KiB page effects. Keep the flush-start condition explicit and provisional until hardware evidence exists.
- [ ] Integrate the CPU-local W-buffer with shared bus arbitration without making DMA observe uncommitted stores prematurely; establish DMA visibility/order from reliable references or hardware traces.
- [ ] Validate W-buffer progress during SyncMode 0 chopping, SyncMode 1 block transfers and SyncMode 2 linked-list interruption windows.
- [ ] Add instruction-level timing tests that assert both CPU elapsed cycles and peripheral advancement for the calibrated cases.
- [ ] Validate against an independent PS1 timing test suite or physical-console measurements.

## Status

- [V] The timed interpreter has explicit load-cost classification and advances peripherals from estimated elapsed cycles.
- [V] The four-entry CPU W-buffer is integrated into timed CPU memory accesses with the ordering and synchronization behavior listed above.
- [V] Targeted tests cover queue capacity/FIFO behavior, partial stores, mirrored RAM, KSEG1 drains, DMA CHCR/DPCR ordering, reset/exception behavior, and the current absence of autonomous retirement.
- [V] Sony's primary-source note provides enqueue and per-word retirement cost bounds, but not a deterministic flush-start rule.
- [R] Do not describe CPU bus timing, W-buffer retirement scheduling or DMA/CPU arbitration as cycle-accurate until the above discrepancies and open behaviors are resolved.
