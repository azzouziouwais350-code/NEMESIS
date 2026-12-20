# DMA Bus Arbitration Audit

Status: **open — implementation not yet cycle-accurate**

## Verified implementation gap

`PsxBus::advance_cpu_cycles()` currently calls `advance_cdrom_dma(..., cycles)` and `advance_spu_dma(..., cycles)` independently. Each channel therefore receives the complete elapsed-cycle budget. If DMA3 and DMA4 are active together, both schedulers can make progress during the same interval. This is not a shared-bus arbiter.

The existing DMA3 and DMA4 schedulers remain useful device-side timing models, but their independent advancement must not be interpreted as hardware bus arbitration.

## Hardware rules to preserve

- DPCR assigns each channel a priority from 0 (highest) to 7 (lowest), plus a master-enable bit.
- When priorities tie, the higher channel number wins (DMA6 outranks DMA4, which outranks DMA2). The PSX-Wiki priority test records this ordering; there is no verified round-robin/post-service exclusion rule in the cited PS1 sources.
- Arbitration is reconsidered at request boundaries. In particular, SyncMode 1 SPU transfers release the bus between blocks; the CPU can run in those gaps.
- A continuously requesting higher-priority channel can keep lower-priority channels waiting. A lower-priority transfer must not be advanced concurrently merely because its own device timer elapsed.
- CPU execution during DMA is constrained: cache/scratchpad/COP0/GTE accesses can proceed in documented cases, while main-RAM or I/O reads can stall. The exact CPU stall model is not implemented by this audit.

## Current code limitations

1. DMA3 and DMA4 receive the same full `cycles` argument from the bus.
2. DMA4's inter-block request delay combines SPU FIFO drain and calibrated overhead with bus-transfer timing in one countdown. Those components need separation before arbitration can grant only bus-active cycles.
3. DMA3's per-word countdown currently combines device transfer pacing and bus occupancy; FIFO starvation pauses the transfer, but no central request/grant state exists.
4. DPCR priority fields are stored, but no shared scheduler chooses between simultaneously requesting channels.
5. The CPU is not yet stalled according to DMA bus ownership and access type.

## Required implementation design

- Introduce one central DMA arbitration tick owned by the PS1 bus.
- Represent each channel's state explicitly: enabled, busy, requesting, waiting for device/DREQ, and bus-active work remaining.
- Decode DPCR priority and implement the documented fixed tie-break (higher channel number wins).
- Separate peripheral wait/request latency from bus-active transfer cost. Device wait periods must not reserve the bus.
- Re-arbitrate at hardware-relevant boundaries: DMA words for SyncMode 0 and block/list boundaries for synchronized modes.
- Add CPU bus-stall integration separately, preserving cache/scratchpad and other documented exceptions.
- Keep unsupported channels and unverified timing profiles explicitly provisional.

## Required regression tests

- Simultaneous DMA3 and DMA4 requests with different DPCR priorities.
- Equal-priority DMA3/DMA4 selection, with DMA4 selected ahead of DMA3.
- DMA4 SyncMode 1 yields the bus between 16-word blocks.
- DMA3 FIFO starvation does not reserve the bus.
- A higher-priority continuously requesting channel blocks a lower-priority request.
- Master-enable clear pauses a channel; re-enabling it resumes without losing transfer state.
- CPU RAM/I/O read stalls versus permitted cache/scratchpad execution, once CPU stall integration exists.

## References

- PSX-SPX DMA channel and DPCR behavior: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- PSX-Wiki DMA priority measurements: https://psx.wiki/tests/dma-priority/
- PSX-Wiki DMA timing and SPU block-yield observations: https://psx.wiki/tests/dmatime/

The DPCR decode and winner-selection helper are implemented. Compile-time checks now exhaustively test every pair of the seven DMA channels across all 8×8 priority combinations, equal-priority channel-number tie-breaking, and disabled-channel exclusion. These checks validate only the pure selection helper; the shared transfer scheduler, bus ownership, and CPU stall model remain unimplemented. These references describe hardware behavior; they do not prove full arbitration is implemented. No cycle-accuracy claim is made by this audit.
