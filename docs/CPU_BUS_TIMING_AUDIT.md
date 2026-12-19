# CPU bus timing audit

## Scope

This note records the current CPU-side memory timing approximation and the evidence required before calling it hardware-accurate. The interpreter advances attached peripherals once per retired instruction using the estimated elapsed cycle count.

## Current implementation

`PsxBus::cpu_load_cycles()` currently returns:

| Region | Current value | Status |
|---|---:|---|
| Scratchpad (1 KiB) | 1 cycle | Base access estimate |
| On-die I/O range | 5 cycles | Provisional aggregate estimate |
| Main RAM mirrors | 7 cycles | Provisional conservative estimate |
| Other regions | 1 cycle | Uncharacterized fallback |

These values are used for load instructions. Store instructions currently retain the base instruction cost; there is no four-entry write-queue model, page-aware drain timing, KSEG1 queue flush, or CPU stall when the queue is full.

## Evidence and discrepancy

The PSX CPU timing documentation describes a 4-entry, 32-bit write queue. A store can enqueue in one cycle, while draining to main RAM occurs later; same-page consecutive writes have different costs. KSEG1 accesses bypass the queue and wait for it to drain.

The documented read path also describes an R-buffer: memory-to-buffer transfer plus a CPU read from that buffer. The psx.wiki CPU timing table reports four additional cycles for a one-word main-memory read, for five cycles including the issue cycle. That does not directly agree with the current seven-cycle main-RAM estimate.

Sources:
- https://psx.wiki/hardware/cpu/
- https://psx-spx.consoledev.net/cpu/
- https://psx.arthus.net/sdk/Psy-Q/DOCS/TECHNOTE/DCACHE.PDF

## Required validation

- [ ] Reconcile the current 7-cycle main-RAM estimate with the R-buffer timing table and the PS1 CPU load tests.
- [ ] Measure instruction fetch, data load and device-register read costs separately.
- [ ] Model the 4-entry write queue, including enqueue, drain, same-page behavior and full-queue stalls.
- [ ] Model KSEG1 queue-drain behavior before device-register accesses.
- [ ] Add instruction-level timing tests that assert both CPU elapsed cycles and peripheral advancement.
- [ ] Validate against an independent PS1 timing test suite or physical-console measurements.

## Status

- [V] The current implementation has explicit load-cost classification and advances peripherals from the interpreter's elapsed-cycle count.
- [V] The current 5/7-cycle estimates are now explicitly marked provisional in source.
- [R] Do not describe CPU bus timing or DMA/CPU arbitration as cycle-accurate until the above discrepancies and write-queue behavior are resolved.
