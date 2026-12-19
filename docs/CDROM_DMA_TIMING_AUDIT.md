# CD-ROM DMA timing audit

## Scope

This note records the current DMA3 implementation boundary and the hardware timing target. It is an engineering audit, not a claim that cycle-accurate DMA3 is implemented.

## Verified in the current source

- DMA channel 3 is accepted only in manual synchronization mode, with the expected device-to-RAM direction and manual trigger.
- The controller waits until the CD-ROM data FIFO contains the complete requested transfer.
- Once enough data is available, `run_cdrom_dma_if_ready()` copies every requested word in one synchronous call.
- On successful SyncMode 0 completion, MADR is left at its start address, the CHCR busy bit is cleared, and channel completion/interrupt handling runs.
- The bus calls the CD-ROM DMA service when CD-ROM registers or DMA control state change, and again while advancing CPU cycles. The actual word-copy loop is nevertheless synchronous.

## Hardware timing reference

The PSX-SPX DMA channel documentation reports these measured/observed DMA3 rates:

| Configuration | Reported transfer rate |
|---|---:|
| BIOS timing | 24 system clocks per word |
| Common game timing | 40 system clocks per word |

The same documentation notes that CD-ROM sector-rate limits can add to the DMA transfer rate. These values are reference measurements, not a universal exact rate for every drive state or transfer.

References:
- https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- https://psx.wiki/hardware/dma/

## Gap

The current synchronous implementation does not model the 24/40-clock word cadence. It also makes the whole RAM copy visible at once instead of advancing the transfer over elapsed system clocks. Therefore, a CPU step can observe completion earlier than real hardware would allow.

## Recommended implementation sequence

1. Add explicit DMA3 scheduler state: active flag, direction, current RAM address, remaining words, and cycles until the next word.
2. Start or resume the scheduler only when CHCR/DPCR state and CD-ROM FIFO availability permit it.
3. Advance the scheduler from the shared PS1 clock, copying no more than the words whose transfer intervals have elapsed.
4. Preserve SyncMode 0 register semantics: do not decrement BCR or update MADR unless separate hardware evidence requires it.
5. Keep the channel busy and defer DICR completion/IRQ until the final word has transferred.
6. Define behavior when the CD-ROM FIFO runs dry mid-transfer; resume when data becomes available rather than partially completing early.
7. Add tests for first-word timing, multiword cadence, FIFO starvation/resume, cancellation/reset, and final IRQ timing.
8. Only after the scheduler is in place, model CPU bus ownership/stalls during DMA RAM access. A timer-only scheduler without bus arbitration would still be an approximation.

## Acceptance criteria

- A one-word transfer must not complete before its configured interval.
- A multiword transfer must expose words progressively at the configured cadence.
- CHCR busy remains set until the final word.
- Completion IRQ is raised exactly once, after the final word.
- FIFO starvation must not discard words or falsely complete the channel.
- Existing CD-ROM register, DMA direction, and SyncMode 0 register semantics remain covered by regression tests.

## Status

- [V] Current synchronous behavior confirmed by source inspection.
- [V] 24/40 clocks-per-word reference values recorded from PSX-SPX documentation.
- [R] Implement a time-stepped DMA3 scheduler before claiming cycle-accurate CD-ROM DMA.
- [H] The exact mapping from memory-control timing fields to DMA3's 24/40-clock configurations still needs source-level verification and targeted hardware measurements.
