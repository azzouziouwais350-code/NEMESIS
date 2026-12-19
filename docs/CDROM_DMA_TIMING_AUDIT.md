# CD-ROM DMA timing audit

## Scope

This audit distinguishes the implemented DMA3 timing baseline from hardware behavior that remains unmodeled. The scheduler is time-stepped, but it is not yet a cycle-accurate bus-arbitration model.

## Hardware references

PSX-SPX and psx.wiki document two commonly observed DMA3 rates and the corresponding DEV5_DELAY configurations:

| DEV5_DELAY | Profile | Reported rate |
|---|---|---:|
| `0x00020843` | BIOS default | 24 system clocks per 32-bit word |
| `0x00020943` | Common game setting | 40 system clocks per 32-bit word |

DEV5_DELAY is mapped at `0x1F801018`. The sources describe the 24/40 rates as measured transfer rates and identify the above values as common register configurations. CD-ROM sector delivery can further limit the effective rate.

References:
- https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- https://psx-spx.consoledev.net/memorycontrol/
- https://psx.wiki/hardware/dma/
- https://psx.wiki/hardware/memory-control/

## Implemented in the current branch

- [V] DMA3 accepts device-to-RAM direction in manual SyncMode 0 with the manual trigger.
- [V] The transfer starts when at least one 32-bit word is available in the CD-ROM data FIFO; it no longer waits for the entire BCR transfer to fit in the FIFO.
- [V] The scheduler transfers words progressively at 24 clocks/word for the BIOS DEV5 value `0x00020843` and 40 clocks/word for the common game value `0x00020943`.
- [V] DEV5_DELAY is mapped as a 32-bit read/write memory-control register and resets to `0x00020843`.
- [V] When DEV5 bit 29 selects DMA override, the scheduler uses `(strobes × (N + 1)) + (strobes - 1)` clocks per word, where `N` is bits 24-27 and the strobe count is four for an 8-bit bus or two for a 16-bit bus. This follows the documented active-strobe duration and one-clock inter-strobe gap.
- [V] DEV5 bits 21-23, 28, and 30 read as zero in the current bus model; bit 28 is treated as write-one-to-clear, but no modeled CD-ROM address-error source currently sets it.
- [V] If BFRD/FIFO data becomes unavailable, DMA3 pauses without discarding the remaining word count. It resumes when software requests data again and the FIFO is replenished.
- [V] CHCR busy remains set until the final requested word; DICR channel completion and IRQ handling occur after that final word.
- [V] SyncMode 0 retains the starting MADR and BCR values.
- [V] Rewriting channel 3 CHCR cancels the previous scheduler state. DPCR disable pauses an active transfer.

## Remaining gaps

- [V] The implementation selects the documented 24- or 40-clock profile by exact match against the two commonly documented DEV5 values. It does not yet derive timings for arbitrary DEV5 bit patterns.
- [V] Normal-timing DEV5 combinations other than the two measured retail profiles are not yet calculated from Read Delay/COM_DELAY. The override mode is modeled separately; its bus width and N field have regression coverage.
- [V] CPU bus ownership, read stalls, write-queue behavior, and DMA chopping are not implemented for DMA3. A time-stepped DMA scheduler alone does not reproduce those bus interactions.
- [V] The CD-ROM controller's sector/decoder buffering remains a deterministic approximation, not a physical drive model.

## Regression coverage added

- One-word timing boundary: no transfer before 24 clocks; transfer at 24 clocks.
- Multiword cadence: the first word becomes visible before the final word.
- Completion ordering: CHCR busy and DICR completion remain pending until the last word.
- FIFO starvation: a 513-word request transfers the first 512-word sector, remains busy while the FIFO is empty, then resumes after the next sector is requested.
- DMA override: N=2 yields 15 clocks/word on an 8-bit bus and 7 clocks/word on a 16-bit bus.
- DPCR disable/resume preserves the in-flight word timer; CHCR cancellation prevents later writes/completion; device reset clears active DMA and restores the BIOS DEV5 value.
- Existing two-sector stream integration now advances the shared clock for each 512-word DMA burst instead of assuming an instantaneous copy.

The first CI run after the scheduler change correctly exposed the stale immediate-copy assumption in the stream integration test. The test was updated to wait 512 × 24 clocks for each sector. The override/cancel/reset additions are now included in the branch; their CI run is tracked separately.

## Next engineering steps

1. Derive normal-timing DEV5 delays for arbitrary Read Delay/COM_DELAY combinations from the documented first/sequential access model and hardware measurements.
2. Implement DMA3 bus arbitration, CPU read stalls, the four-entry write queue, and chopping only after their interaction with the CPU's cycle model is specified.

## Status

- [V] DMA3 is no longer an all-at-once synchronous copy; it advances progressively on the shared PS1 clock.
- [V] The two documented DEV5 profiles and the DMA override mode are selected and have dedicated timing-boundary coverage.
- [V] FIFO starvation/resume is represented by scheduler state and regression tests.
- [R] Do not describe DMA3 as cycle-accurate until DEV5 timing selection and CPU bus arbitration are modeled and validated.
