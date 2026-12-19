# CD-ROM DMA timing audit

## Scope

This audit distinguishes the implemented DMA3 timing baseline from hardware behavior that remains unmodeled. The scheduler is time-stepped, but it is not yet a cycle-accurate bus-arbitration model.

## Hardware references

PSX-SPX and psx.wiki document two commonly observed DMA3 rates:

| Configuration | Reported rate |
|---|---:|
| BIOS timing | 24 system clocks per 32-bit word |
| Common game timing | 40 system clocks per 32-bit word |

They also identify DEV5_DELAY at `0x1F801018` as the CD-ROM timing register, commonly initialized to `0x00020843` or `0x00020943`. DMA timing can be configured through memory-control registers. CD-ROM sector delivery can further limit the effective rate.

References:
- https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- https://psx-spx.consoledev.net/memorycontrol/
- https://psx.wiki/hardware/dma/
- https://psx.wiki/hardware/memory-control/

## Implemented in the current branch

- [V] DMA3 accepts device-to-RAM direction in manual SyncMode 0 with the manual trigger.
- [V] The transfer starts when at least one 32-bit word is available in the CD-ROM data FIFO; it no longer waits for the entire BCR transfer to fit in the FIFO.
- [V] The scheduler transfers words progressively at a 24-clock-per-word BIOS baseline.
- [V] If BFRD/FIFO data becomes unavailable, DMA3 pauses without discarding the remaining word count. It resumes when software requests data again and the FIFO is replenished.
- [V] CHCR busy remains set until the final requested word; DICR channel completion and IRQ handling occur after that final word.
- [V] SyncMode 0 retains the starting MADR and BCR values.
- [V] Rewriting channel 3 CHCR cancels the previous scheduler state. DPCR disable pauses an active transfer.

## Remaining gaps

- [H] The current implementation uses a fixed 24-clock baseline. It does not yet derive the 24-versus-40-clock rate from DEV5_DELAY/COM_DELAY configuration. The precise mapping from the documented register fields to the measured game rate needs a separate derivation and tests.
- [V] DEV5_DELAY at `0x1F801018` is not yet mapped in `PsxBus`.
- [V] CPU bus ownership, read stalls, write-queue behavior, and DMA chopping are not implemented for DMA3. A time-stepped DMA scheduler alone does not reproduce those bus interactions.
- [V] The CD-ROM controller's sector/decoder buffering remains a deterministic approximation, not a physical drive model.

## Regression coverage added

- One-word timing boundary: no transfer before 24 clocks; transfer at 24 clocks.
- Multiword cadence: the first word becomes visible before the final word.
- Completion ordering: CHCR busy and DICR completion remain pending until the last word.
- FIFO starvation: a 513-word request transfers the first 512-word sector, remains busy while the FIFO is empty, then resumes after the next sector is requested.
- Existing two-sector stream integration now advances the shared clock for each 512-word DMA burst instead of assuming an instantaneous copy.

The first CI run after the scheduler change correctly exposed the stale immediate-copy assumption in the stream integration test. The test was updated to wait 512 × 24 clocks for each sector. The updated commit still requires a fresh CI result.

## Next engineering steps

1. Map DEV5_DELAY at `0x1F801018` and preserve its documented read/write behavior.
2. Derive and test the 24/40-clock selection from the CD-ROM memory-control configuration, including DMA override behavior.
3. Add reset and cancellation regression tests for DMA3.
4. Implement DMA bus arbitration/stalls and chopping only after their interaction with the CPU's cycle model is specified.

## Status

- [V] DMA3 is no longer an all-at-once synchronous copy; it advances progressively on the shared PS1 clock.
- [V] FIFO starvation/resume is represented by scheduler state and regression tests.
- [R] Do not describe DMA3 as cycle-accurate until DEV5 timing selection and CPU bus arbitration are modeled and validated.
