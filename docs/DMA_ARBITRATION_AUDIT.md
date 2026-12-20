# DMA Bus Arbitration Audit

Status: **DMA3/DMA4/OTC shared arbitration and basic CPU external-bus stalls implemented; hardware timing validation remains open**

## Verified implementation gap

`PsxBus::advance_cpu_cycles()` now advances one `DmaController::advance_dma_bus()` scheduler. DMA3, DMA4 and DMA6 (OTC) submit requests to a single DPCR-based selector. A granted DMA unit retains ownership through its current word (DMA3/OTC) or block (DMA4); arbitration is reconsidered at each modeled unit boundary. The SPU request-wait timer advances independently of bus ownership, so CPU and DMA3/OTC can use the bus during the SPU inter-block gap. OTC transfers one word per granted system clock; its measured long-table rate is approximately 1.06 clocks/word, so fixed startup/DRAM overhead is not yet calibrated. This remains a partial three-channel arbiter, not a complete seven-channel PS1 DMA controller.

## Hardware rules to preserve

- DPCR assigns each channel a priority from 0 (highest) to 7 (lowest), plus a master-enable bit.
- When priorities tie, the higher channel number wins (DMA6 outranks DMA4, which outranks DMA2). The PSX-Wiki priority test records this ordering; there is no verified round-robin/post-service exclusion rule in the cited PS1 sources.
- Arbitration is reconsidered at request boundaries. In particular, SyncMode 1 SPU transfers release the bus between blocks; the CPU can run in those gaps.
- A continuously requesting higher-priority channel can keep lower-priority channels waiting. A lower-priority transfer must not be advanced concurrently merely because its own device timer elapsed.
- CPU accesses now wait while DMA3/DMA4/OTC owns or continuously requests the external bus. Instruction-cache hits and scratchpad accesses bypass that wait; cache refills, uncached instruction fetches, main-RAM accesses and I/O accesses wait for the current DMA grant to end. This is a conservative bus-ownership model; write-queue behavior and detailed access-class exceptions remain open.

## Current code limitations

1. The arbiter currently covers DMA3, DMA4 and DMA6 only. DMA2 (GPU linked-list) still executes synchronously and does not consume grants; DMA0/1/5 remain register-only.
2. DMA4's first-block latency uses the existing approximately 220-clock measurement; subsequent SPU FIFO/request wait and DEV4 bus cost are now separate countdowns, but the timing remains approximate.
3. DMA3 bus cost is modeled per word using the current BIOS/game DEV5 profiles; arbitrary DEV5 configurations remain incompletely calibrated.
4. CPU waits are currently applied at the memory-access boundary, not modeled as a full R3000A pipeline or write queue. Exact bus wait states, CPU write-queue drain behavior, and DMA ownership for GPU/MDEC/PIO channels are still incomplete.
5. The scheduler advances one system-clock tick at a time while a bus grant is active. It skips idle periods when no implemented DMA request is eligible and fast-forwards the SPU request wait when no CD-ROM request can use the bus; long-running DMA performance has not been profiled.



## Required implementation design

- [x] Introduce one central DMA3/DMA4/OTC arbitration scheduler owned by the PS1 bus.
- [x] Decode DPCR priority and implement the documented fixed tie-break (higher channel number wins).
- [x] Separate SPU inter-block request wait from DEV4 bus-active block cost; keep DMA3 word bus cost as a per-word grant.
- [x] Re-arbitrate at DMA3/OTC word and DMA4 block boundaries; a grant is not preempted halfway through its unit.
- [x] Move OTC DMA6 from synchronous CHCR-time writes to one-word-per-clock shared-bus grants.
- [ ] Extend bus grants to GPU linked-list DMA2 and MDEC/PIO channels.
- [x] Add basic CPU bus waits for DMA3/DMA4/OTC ownership; preserve instruction-cache hits and CPU-private scratchpad accesses.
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
- [ ] Uncached instruction-fetch stalls, I/O read/write stalls, and write-queue drain behavior.



## References

- PSX-SPX DMA channel and DPCR behavior: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- PSX-Wiki DMA priority measurements: https://psx.wiki/tests/dma-priority/
- PSX-Wiki DMA timing and SPU block-yield observations: https://psx.wiki/tests/dmatime/

The DPCR selector has exhaustive compile-time pairwise coverage across all seven channels and 8×8 priority combinations. Runtime regressions cover both DMA3/DMA4 priority orders, SPU inter-block yielding, DMA3 FIFO starvation, DPCR pause/resume, and OTC one-word-per-clock transfer completion. GitHub Actions run 971 completed successfully on GCC, Clang, Apple Clang and MSVC for the DMA3/DMA4 matrix. The CPU interlock and OTC extensions are in newer commits and await their current CI results. The implementation remains limited to DMA3/DMA4/OTC and approximate timing. CPU external-bus accesses now wait at the memory-access boundary, while instruction-cache hits and scratchpad accesses proceed; the full write queue, complete seven-channel arbitration and hardware timing validation remain open. No cycle-accuracy claim is made.
