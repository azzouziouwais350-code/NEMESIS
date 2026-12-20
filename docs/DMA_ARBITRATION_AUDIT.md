# DMA Bus Arbitration Audit

Status: **DMA0–DMA6 have shared-arbiter transfer paths; MDEC and expansion PIO use injected endpoints; device completeness and timing validation remain open**

## Verified implementation gap

`PsxBus::advance_cpu_cycles()` advances one `DmaController::advance_dma_bus()` scheduler. DMA0/1 MDEC, DMA2 GPU, DMA3 CD-ROM, DMA4 SPU, DMA5 expansion PIO and DMA6 OTC submit requests to one DPCR-based selector. MDEC and PIO data paths use injected endpoint contracts; they do not imply that the MDEC decoder or a specific expansion peripheral is implemented. DMA0/1/5 and OTC re-arbitrate at word boundaries; DMA3 re-arbitrates after each timed word; DMA4 retains the bus through one block; DMA2 retains it through one linked-list node, then yields a modeled CPU bus slot before the next node. GPU node timing uses 10 setup clocks plus one clock per payload word (the measured word cost is about 1.07 clocks, rounded here); the inter-node CPU slot is a provisional one-clock model. SPU request wait advances independently, allowing CPU and other DMA requests to use the bus during the SPU inter-block gap. OTC transfers one word per granted system clock; its measured long-table rate is approximately 1.06 clocks/word, so fixed startup/DRAM overhead is not yet calibrated. The arbiter now has a request/grant path for all seven channels, but full device behavior, bus timing calibration and hardware validation remain open.

## Hardware rules to preserve

- DPCR assigns each channel a priority from 0 (highest) to 7 (lowest), plus a master-enable bit.
- When priorities tie, the higher channel number wins (DMA6 outranks DMA4, which outranks DMA2). The PSX-Wiki priority test records this ordering; there is no verified round-robin/post-service exclusion rule in the cited PS1 sources.
- Arbitration is reconsidered at request boundaries. In particular, SyncMode 1 SPU transfers release the bus between blocks; the CPU can run in those gaps.
- A continuously requesting higher-priority channel can keep lower-priority channels waiting. A lower-priority transfer must not be advanced concurrently merely because its own device timer elapsed.
- CPU accesses now wait while DMA0/DMA1/DMA2/DMA3/DMA4/DMA5/OTC owns or continuously requests the external bus, except during modeled DMA2 inter-node and DMA4 inter-block windows. Instruction-cache hits and scratchpad accesses bypass that wait; cache refills, uncached instruction fetches, main-RAM accesses and I/O accesses wait for the current DMA grant to end. This is a conservative bus-ownership model; write-queue behavior and detailed access-class exceptions remain open.

## Current code limitations

1. The arbiter currently covers DMA2/3/4/6 only. DMA0 (MDEC input), DMA1 (MDEC output) and DMA5 (PIO) remain register-only and do not consume grants.
2. DMA4's first-block latency uses the existing approximately 220-clock measurement; subsequent SPU FIFO/request wait and DEV4 bus cost are now separate countdowns, but the timing remains approximate.
3. DMA3 bus cost is modeled per word using the current BIOS/game DEV5 profiles; arbitrary DEV5 configurations remain incompletely calibrated.
4. CPU waits are currently applied at the memory-access boundary, not modeled as a full R3000A pipeline or write queue. Exact bus wait states, CPU write-queue drain behavior, and DMA ownership for MDEC/PIO channels are still incomplete.
5. The scheduler advances one system-clock tick at a time while a bus grant is active. It skips idle periods when no implemented DMA request is eligible and fast-forwards independent SPU/GPU wait windows; long-running DMA performance has not been profiled.



## Required implementation design

- [x] Introduce one central DMA2/DMA3/DMA4/OTC arbitration scheduler owned by the PS1 bus.
- [x] Decode DPCR priority and implement the documented fixed tie-break (higher channel number wins).
- [x] Separate SPU inter-block request wait from DEV4 bus-active block cost; keep DMA3 word bus cost as a per-word grant.
- [x] Re-arbitrate at DMA3/OTC word and DMA4 block boundaries; a grant is not preempted halfway through its unit.
- [x] Move OTC DMA6 from synchronous CHCR-time writes to one-word-per-clock shared-bus grants.
- [x] Move GPU linked-list DMA2 to node-bounded shared-bus grants with an explicit CPU window between nodes.
- [ ] Extend bus grants to MDEC input/output DMA0/1 and PIO DMA5.
- [x] Add basic CPU bus waits for DMA2/DMA3/DMA4/OTC ownership; preserve instruction-cache hits, scratchpad accesses and modeled DMA yield windows.
- [ ] Model the R3000A write queue, KSEG1 drain behavior, and finer access-class/pipeline exceptions.
- [ ] Validate timing profiles against independent hardware/reference traces and profile long DMA intervals.



## Required regression tests

- [x] Simultaneous DMA3/DMA4 requests with different DPCR priorities; DMA4 wins when its priority is higher.
- [x] DMA4 SyncMode 1 yields the bus between blocks, allowing DMA3 to transfer during the inter-block request wait.
- [x] DPCR pairwise priority matrix, equal-priority channel-number tie-break and disabled-channel exclusion (compile-time coverage).
- [x] Simultaneous DMA3/DMA4 in both priority orders; higher-priority channel receives the first grant.
- [x] DMA3 FIFO starvation while DMA4 is requesting; starvation does not reserve the bus.
- [x] DPCR disable/re-enable in the middle of a DMA3 word; the partial word resumes without restart.
- [x] Main-RAM CPU loads wait for DMA4's active grant to finish.
- [x] Scratchpad CPU loads proceed while DMA4 owns the external bus.
- [x] OTC channel 6 updates one ordering-table word per granted clock and holds the CPU external bus while continuously requesting.
- [x] GPU DMA2 sends linked-list packet words through the shared arbiter and yields the bus between nodes.
- [ ] Uncached instruction-fetch stalls, I/O read/write stalls, and write-queue drain behavior.



## References

- PSX-SPX DMA channel and DPCR behavior: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- PSX-Wiki DMA priority measurements: https://psx.wiki/tests/dma-priority/
- PSX-Wiki DMA timing and SPU block-yield observations: https://psx.wiki/tests/dmatime/

The DPCR selector has exhaustive compile-time pairwise coverage across all seven channels and 8×8 priority combinations. Runtime regressions cover both DMA3/DMA4 priority orders, SPU inter-block yielding, DMA3 FIFO starvation, DPCR pause/resume, OTC one-word-per-clock completion, GPU linked-list packet delivery, the CPU window between GPU nodes, and runtime OTC DMA6 versus GPU DMA2 priority. GitHub Actions run 1008 completed successfully on all four configured platforms: Ubuntu GCC, Ubuntu Clang, macOS Apple Clang and Windows MSVC. The implementation covers DMA2/3/4/6 only and remains approximate. CPU external-bus accesses now wait at the memory-access boundary, while instruction-cache hits and scratchpad accesses proceed; the full write queue, complete seven-channel arbitration and hardware timing validation remain open. No cycle-accuracy claim is made.


## MDEC DMA0/DMA1 endpoint integration

- Added an injected `MdecDmaEndpoint` contract with independent input-ready and output-available handshakes.
- DMA0 transfers RAM-to-MDEC; DMA1 transfers MDEC-to-RAM. Both channels participate in the shared DPCR priority arbiter and yield at each word boundary.
- Manual sync mode uses BCR's low-halfword word count (zero encodes 65536) and requires force-start. Request sync mode uses BS × BA (zero in either field encodes 65536); a not-ready endpoint pauses without consuming a bus grant and resumes when DREQ becomes available.
- MADR advances by the programmed direction; channel busy clears and DICR completion is signalled after the programmed transfer completes. Invalid direction/mode and endpoint transfer failures raise the DMA bus-error flag.
- Tests cover DMA0 input, DMA1 output, request-mode backpressure/resume, bus blocking, completion and MADR advancement.
- Scope boundary: this is the DMA-side adapter only. A complete MDEC command/FIFO/decompression implementation is not present, and no MDEC cycle-accuracy claim is made. PIO DMA5 manual-mode endpoint transfers are now implemented; a concrete expansion peripheral, non-manual modes and timing calibration remain open.


## Expansion PIO DMA5 endpoint integration

- Added an injected `PioDmaEndpoint` contract with input-ready/output-available handshakes.
- DMA5 supports manual sync mode in both RAM-to-expansion and expansion-to-RAM directions, uses the shared DPCR priority arbiter, and yields at each word boundary.
- A missing/not-ready endpoint leaves the programmed transfer pending without consuming a bus grant. A transfer-side failure raises the DMA bus-error flag; successful completion clears busy and raises the configured DICR channel flag.
- Tests cover both transfer directions, bus ownership and completion.
- Scope boundary: this is a DMA-side expansion endpoint, not a model of a specific expansion peripheral. Request/block sync modes and hardware-specific PIO timing are not implemented or claimed.
