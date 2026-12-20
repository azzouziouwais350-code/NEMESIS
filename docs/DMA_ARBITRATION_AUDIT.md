# DMA Bus Arbitration Audit

Status: **All seven PS1 DMA channels have a shared request/grant path. MDEC and expansion PIO are endpoint adapters, not complete peripheral implementations. Timing calibration and hardware validation remain open.**

## Implemented architecture

`PsxBus::advance_cpu_cycles()` advances one `DmaController::advance_dma_bus()` scheduler. DMA0/1 MDEC, DMA2 GPU, DMA3 CD-ROM, DMA4 SPU, DMA5 expansion PIO and DMA6 OTC submit requests to one DPCR-based selector. The selector applies channel master-enable and priority, with the modeled higher-channel-number tie-break for equal priorities.

- **DMA0/1 MDEC:** DMA0 transfers RAM to an injected MDEC input endpoint; DMA1 transfers endpoint output to RAM. Manual mode uses the BCR word count and force-start. Request mode uses BS × BA and pauses when the endpoint has no DREQ. Both re-arbitrate at word boundaries.
- **DMA2 GPU:** linked-list nodes are serviced as bounded grants, with a modeled one-clock CPU window between nodes. The current model uses 10 setup clocks plus one clock per payload word; the latter rounds the measured ~1.07-clock word cost.
- **DMA3 CD-ROM:** one word is transferred after the selected DEV5-derived interval, then arbitration is reconsidered. FIFO starvation pauses the request.
- **DMA4 SPU:** a block holds the bus while active; SyncMode 1 releases it between blocks while the device-side request wait elapses independently.
- **DMA5 expansion PIO:** manual-mode bidirectional transfers use an injected endpoint and re-arbitrate at each word. Other sync modes are rejected; no concrete expansion peripheral is implemented.
- **DMA6 OTC:** one ordering-table word is written per granted clock, with arbitration reconsidered at each word boundary.

Only the selected DMA channel consumes a grant. A higher-priority continuous request can starve lower-priority channels. CPU external-bus accesses wait while an eligible DMA request owns or continuously requests the bus, except for the modeled GPU inter-node and SPU inter-block windows. Instruction-cache hits and scratchpad accesses bypass this external-bus wait. This is a functional ownership model, not a complete R3000A pipeline or cycle-accurate bus model.

## CPU write-buffer interaction

The interpreter has a four-entry CPU write queue for timed RAM stores. Dependent reads retire queued stores through the newest matching word; KSEG1 accesses drain the queue; full-queue insertion retires the oldest entry. CPU writes to DMA CHCR and DPCR drain older stores before those writes can start a DMA channel. This preserves the tested CPU program order for explicit CHCR and DPCR starts.

The DMA scheduler does not yet receive the live CPU queue as an arbitration participant. DMA requests that become eligible independently while CPU stores remain queued therefore need further ordering/coherence analysis. Exception/reset interactions and calibrated retirement timing also remain open. See `docs/WRITE_QUEUE_INTEGRATION_AUDIT.md`.

## Remaining limitations

1. **MDEC device:** CPU-visible MDEC0/MDEC1 register mapping, command opcode/parameter-count tracking for MDEC(1)/(2)/(3), control/reset and status bits, DMA0 input readiness, and a bounded DMA1 output FIFO are implemented. MDEC(2) now retains the packed 64-byte luma and optional 64-byte chroma quantization tables; MDEC(3) retains all 64 signed 16-bit scale coefficients. A standalone `MdecRleDecoder` expands one supplied 8×8 block from 16-bit halfwords, applies quantization/run rules, signed-10-bit conversion, signed-11-bit saturation and zig-zag placement, and distinguishes complete from truncated input. `MdecController` now stores MDEC(1) DMA input as little-endian halfwords in a bounded FIFO and exposes `decode_next_block()` to consume one complete RLE block using the loaded luma/chroma table. This is a tested controller-to-decoder path, but it is not an autonomous macroblock pipeline: the caller must request block decoding, the scale table is not yet used, and no IDCT, YUV conversion or pixel packing feeds the output FIFO. No IDCT, YUV conversion, macroblock scheduling, or hardware-accurate FIFO timing exists yet. The MDEC output FIFO has a decoder-side producer API but no decoder currently feeds it.
2. **Expansion PIO device:** only the DMA-side endpoint contract exists. Peripheral-specific registers, protocols, timing and request-mode behavior are not implemented.
3. **Timing:** GPU, SPU, CD-ROM, OTC, MDEC and PIO timing still needs independent traces or hardware validation. Existing constants are approximations or bounded functional models.
4. **Bus and CPU:** waits occur at memory-access boundaries. Pipeline overlap, all access-class exceptions, write-buffer participation in DMA arbitration and exception/reset corner cases are not fully modeled.
5. **Performance:** the active scheduler advances system-clock ticks while a grant is in progress. Long transfers and worst-case arbitration workloads still need profiling.

No cycle-accuracy claim is made.

## Regression coverage

- [x] DPCR pairwise priority matrix, equal-priority channel-number tie-break and disabled-channel exclusion.
- [x] Runtime DMA3/DMA4 priority in both priority orders.
- [x] DMA4 SyncMode 1 inter-block yielding and DMA3 use of the released bus.
- [x] DMA3 FIFO starvation without reserving the bus.
- [x] DPCR disable/re-enable during a DMA3 word.
- [x] CPU main-RAM wait and scratchpad bypass while DMA4 owns the external bus.
- [x] DMA6 OTC one-word-per-grant behavior and runtime priority against GPU DMA2.
- [x] DMA2 linked-list packet delivery and modeled inter-node CPU window.
- [x] DMA0 input and DMA1 output endpoint transfers, request-mode backpressure/resume, completion and MADR updates.
- [x] MDEC0/MDEC1 MMIO mapping, reset/status/control behavior, MDEC(1)/(2)/(3) parameter-word accounting, and internal MDEC DMA endpoint wiring; see `mdec_controller.hpp`.
- [x] DMA5 manual-mode RAM-to-expansion and expansion-to-RAM transfers, DREQ backpressure and unsupported-mode rejection.
- [x] Runtime DMA5-over-DMA0 priority selection and MDEC invalid-sync-mode cleanup with BUSY/FORCE_START clearing.
- [x] CPU write-buffer ordering before CHCR-triggered DMA starts.
- [x] CPU write-buffer ordering before DPCR enables an already-armed DMA channel.
- [ ] Uncached instruction-fetch and all MMIO stall classes under simultaneous DMA contention.
- [ ] DMA arbitration against a live CPU write-buffer queue and exception/reset corner cases.
- [ ] Independent hardware timing traces and long-transfer performance profiling.

## References

- PSX-SPX DMA channels and DPCR: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- PSX-Wiki DMA priority measurements: https://psx.wiki/tests/dma-priority/
- PSX-Wiki DMA timing and SPU block-yield observations: https://psx.wiki/tests/dmatime/
