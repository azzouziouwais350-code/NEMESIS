# DMA Bus Arbitration Audit

Status: **All seven PS1 DMA channels have a shared request/grant path. MDEC now has a software block-to-pixel pipeline with DMA0 input and DMA1 output coverage across 4/8-bit monochrome and 15/24-bit RGB. DICR channel flags are generated at completed GPU linked-list nodes and MDEC/SPU SyncMode 1 block boundaries when the corresponding channel enable is set; hardware fidelity and timing remain provisional. Expansion PIO remains an endpoint adapter. Timing calibration and hardware validation remain open.**

## Implemented architecture

`PsxBus::advance_cpu_cycles()` advances one `DmaController::advance_dma_bus()` scheduler. DMA0/1 MDEC, DMA2 GPU, DMA3 CD-ROM, DMA4 SPU, DMA5 expansion PIO and DMA6 OTC submit requests to one DPCR-based selector. The selector applies channel master-enable and priority. At equal priority it selects the channel with the greatest age rank (the one served longest ago). The seven 3-bit ranks are exposed through the read-only register at 1F8010F8h; rank 0 is most recently served and rank 6 is oldest. Reset initializes channel ranks in ascending channel order, so DMA6 wins the first equal-priority tie. Each completed grant moves that channel to rank 0 and ages channels that were more recently served.

- **DMA0/1 MDEC:** DMA0 transfers RAM to an injected MDEC input endpoint; DMA1 transfers endpoint output to RAM. Manual mode uses the BCR word count and force-start. Request mode uses BS × BA and pauses when the endpoint has no DREQ. Both re-arbitrate at word boundaries.
- **DMA2 GPU:** linked-list nodes are serviced as bounded grants, with a modeled one-clock CPU window between nodes. The current model uses 10 setup clocks plus one clock per payload word; the latter rounds the measured ~1.07-clock word cost.
- **DMA3 CD-ROM:** one word is transferred after the selected DEV5-derived interval, then arbitration is reconsidered. FIFO starvation pauses the request.
- **DMA4 SPU:** a block holds the bus while active; SyncMode 1 releases it between blocks while the device-side request wait elapses independently.
- **DMA5 expansion PIO:** manual-mode bidirectional transfers use an injected endpoint and re-arbitrate at each word. If endpoint readiness drops, the active transfer remains busy without reserving the bus and resumes at the same MADR when readiness returns. Other sync modes are rejected; no concrete expansion peripheral is implemented.
- **DMA6 OTC:** one ordering-table word is written per granted clock, with arbitration reconsidered at each word boundary.

Only the selected DMA channel consumes a grant. A higher-priority continuous request can starve lower-priority channels. CPU external-bus accesses wait while an eligible DMA request owns or continuously requests the bus, except for the modeled GPU inter-node and SPU inter-block windows. Instruction-cache hits and scratchpad accesses bypass this external-bus wait. This is a functional ownership model, not a complete R3000A pipeline or cycle-accurate bus model.

## CPU write-buffer interaction

The interpreter has a four-entry CPU write queue for timed RAM stores. Dependent reads retire queued stores through the newest matching word; KSEG1 accesses drain the queue; full-queue insertion retires the oldest entry. CPU writes to DMA CHCR and DPCR drain older stores before those writes can start a DMA channel. This preserves the tested CPU program order for explicit CHCR and DPCR starts.

The DMA scheduler does not receive the live CPU queue as an arbitration participant. CPU stores retire only at explicit interpreter synchronization points; there is no autonomous background W-buffer drain during unrelated cached execution or a DMA yield window. Sony's PlayStation D-cache technical note describes variable one-to-four-cycle W-buffer retirement and says software cannot predict flush timing (https://psx.arthus.net/sdk/Psy-Q/DOCS/TECHNOTE/DCACHE.PDF). PSX-SPX documents CPU execution windows between SyncMode 1 blocks, SyncMode 2 list entries and SyncMode 0 chopping intervals, but does not specify whether a pending CPU store drains in each window or whether a DMA read sees/forwards that pending store (https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/). These remain explicit timing/coherence gaps; do not infer hardware behavior from the current deterministic model. Exception/reset interactions and calibrated retirement timing also remain open. See `docs/WRITE_QUEUE_INTEGRATION_AUDIT.md`.

## Remaining limitations

1. **MDEC device:** CPU-visible MDEC0/MDEC1 register mapping, MDEC(1)/(2)/(3) command and parameter accounting, reset/control/status, bounded input/output FIFOs, and DMA0/1 endpoint wiring are implemented. `MdecRleDecoder` expands RLE blocks, applies quantization/run rules, signed-10-bit conversion, signed-11-bit saturation and zig-zag placement. `MdecController` consumes complete 8×8 blocks, applies the loaded scale table through a provisional two-pass integer IDCT, assembles color macroblocks in Cr/Cb/Y1–Y4 order, converts the reconstructed samples through the current YUV/RGB path, and stages packed 4/8-bit monochrome plus 15/24-bit RGB output. DMA0 input is tested in manual and request modes, including pause/resume when the input FIFO is full. DMA1 output is tested for monochrome and RGB modes, including a two-macroblock RGB24 transfer split across requests to exercise staged FIFO refill and DREQ1 transitions. These are software-model integration tests, not hardware-accuracy proof: IDCT rounding, color conversion, channel ordering, exact FIFO thresholds, DREQ timing, command completion and total MDEC timing remain provisional.
2. **Expansion PIO device:** only the DMA-side endpoint contract exists. Peripheral-specific registers, protocols, timing and request-mode behavior are not implemented.
3. **Timing:** GPU, SPU, CD-ROM, OTC, MDEC and PIO timing still needs independent traces or hardware validation. Existing constants are approximations or bounded functional models.
   - **DMA6 startup arbitration window:** PSX-SPX documents that an OTC/DMA6 transfer takes a few cycles to start after the CHCR write; an I/O read issued within three cycles of that write can complete first, while the following RAM read waits for the transfer. NEMESIS now tracks a three-clock startup countdown and exposes address-aware CPU bus availability: on-die I/O reads may pass during the startup window, while RAM accesses remain blocked. The countdown advances on the shared system clock and only the OTC request is deferred; other DMA requesters still participate in arbitration. A CPU-level regression executes a cached CHCR store, then an I/O load while the eight-word OTC remains active, followed by a RAM load that must wait for completion. This is a functional interpretation of the documented window; exact cycle-edge behavior and other access classes still need hardware confirmation. Source: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/.
4. **Bus and CPU:** waits occur at memory-access boundaries. Pipeline overlap, all access-class exceptions, write-buffer participation in DMA arbitration and exception/reset corner cases are not fully modeled.
5. **Performance:** the active scheduler advances system-clock ticks while a grant is in progress. Long transfers and worst-case arbitration workloads still need profiling.

No cycle-accuracy claim is made.

## Regression coverage

- [x] DPCR pairwise priority matrix, equal-priority age-rank selection and disabled-channel exclusion.
- [x] Three-channel equal-priority age rotation (DMA5 → DMA3 → DMA2) and read-only 1F8010F8h rank-state readback.
- [x] Runtime DMA3/DMA4 priority in both priority orders.
- [x] DMA4 SyncMode 1 inter-block yielding and DMA3 use of the released bus.
- [x] DMA3 FIFO starvation without reserving the bus.
- [x] DPCR disable/re-enable during a DMA3 word.
- [x] CPU main-RAM wait and scratchpad bypass while DMA4 owns the external bus.
- [x] DMA6 OTC one-word-per-grant behavior and runtime priority against GPU DMA2.
- [x] DMA2 linked-list packet delivery and modeled inter-node CPU window.
- [x] Timed CPU `LW` stalls through an active GPU DMA2 node, then completes in the inter-node CPU slot before the next node payload is delivered; four-platform CI passed in workflow `50618581713`.
- [x] DMA0 input and DMA1 output endpoint transfers, request-mode backpressure/resume, completion and MADR updates.
- [x] MDEC DMA0 request-mode starvation/resume against a full input FIFO and DMA1 staged-output refill across split requests; see `docs/MDEC_PIPELINE_AUDIT.md`.
- [x] DICR per-slice completion flags: GPU DMA2 linked-list nodes (channel flag bit 26), MDEC DMA0/1 SyncMode 1 blocks (bits 24/25), and SPU DMA4 SyncMode 1 blocks (bit 28). Regression coverage verifies a non-final node/block raises DICR and I_STAT while CHCR remains BUSY, with final completion retaining its existing behavior. MDEC input and SPU block paths are directly exercised; the shared MDEC request-mode logic also handles DMA1 output. GCC, Clang and MSVC passed workflow `51561735177`.
- [x] MDEC0/MDEC1 MMIO mapping, reset/status/control behavior, MDEC(1)/(2)/(3) parameter-word accounting, and internal MDEC DMA endpoint wiring; see `mdec_controller.hpp`.
- [x] DMA5 manual-mode RAM-to-expansion and expansion-to-RAM transfers, readiness starvation and resume in both directions without losing MADR progress, and unsupported-mode rejection; four-platform CI passed in workflow `50818709560`.
- [x] DMA5 PIO starvation versus DMA6 OTC startup arbitration is checked one system clock at a time: PIO remains pending at its original MADR through the three-clock OTC startup window, OTC then receives its grant, and PIO resumes after readiness returns. The regression also checks DICR channel flags and I_STAT IRQ visibility at each boundary: no completion flags/IRQ during startup, DMA6 only after OTC completion, then DMA5 and DMA6 after PIO resumes. Workflow `50843158330` (attempt 2) passed all four CI environments: GCC, Clang, AppleClang and MSVC.
- [x] Runtime DMA5-over-DMA0 priority selection and MDEC invalid-sync-mode cleanup with BUSY/FORCE_START clearing.
- [x] Runtime DPCR priority rewrites during active contention: a four-word DMA5/PIO transfer remains pending while DMA6/OTC startup completes; OTC wins after its priority is raised, then PIO reclaims the next word boundary after priorities are reversed. The test checks OTC's next-word sentinel to prove it did not transfer early. GCC, Clang and MSVC passed workflow `51573852106`.
- [x] Runtime DPCR rewrites during active GPU2 and MDEC0 transfers: GPU2 completes its current linked-list node before PIO5 can take the inter-node grant, while MDEC0 re-arbitrates at the next word boundary; reversing DPCR priorities returns the subsequent grant to the original device. Regression tests are in `tests/test_dma_controller.cpp`; workflow `51575215624` tracks the GCC, Clang and MSVC validation matrix.
- [x] SPU DMA4 versus OTC DMA6 contention in both DPCR priority orders. The regression checks that SPU owns its active block, OTC progress is observed through RAM writes rather than relying on a non-incremental MADR readback, and the lower-priority request receives the bus only at an eligible arbitration boundary. GCC, Clang and MSVC passed workflow `51583612837`.
- [x] Runtime DPCR priority rewrites during active CD-ROM DMA3 versus expansion PIO DMA5 contention. The regression verifies that CD-ROM initially wins, PIO takes the next eligible grant after the priority inversion, CD-ROM regains the grant after its priority is restored, and PIO completes afterward. RAM sentinels verify actual transfer progress. GCC, Clang and MSVC passed workflow `51585472113`.
- [x] CPU write-buffer ordering before CHCR-triggered DMA starts.
- [x] CPU write-buffer ordering before DPCR enables an already-armed DMA channel.
- [x] Uncached KSEG1 instruction fetch waits for active DMA6 OTC ownership and resumes after the DMA bus grant sequence completes.
- [x] DMA6 three-clock startup arbitration: the OTC request is withheld until its startup countdown expires, while ready DMA5/PIO or DMA2/GPU requests can use the bus first. Runtime regressions cover the PIO-first equal-priority case, GPU-vs-OTC priority, the SPU FIFO-yield window, and invalid OTC destinations after startup. All four CI environments passed in workflow `50625170230` (GCC, Clang, AppleClang, MSVC).
- [x] Cached instruction execution with 32-bit MMIO `LW`/`SW` accesses (DMA6 CHCR/DICR) waiting for active OTC bus ownership to end.
- [x] Cached instruction execution with 16-bit MMIO `LH`/`SH` accesses (interrupt-controller I_STAT/I_MASK) waiting for active OTC bus ownership to end; four-platform CI passed in workflow `50615727778`.
- [x] Cached instruction execution with byte-width `LBU` from the CD-ROM status register waiting for active OTC bus ownership to end; four-platform CI passed in workflow `50615991482`.
- [x] Cached instruction execution with byte-width `SB` to SIO1 data register waits for DMA6 OTC ownership to end; regression passed all four CI environments in workflow `50616187713`.
- [x] I_STAT/I_MASK partial-store bus behavior: `SB` and `SH` writes are routed as shifted source data on the full 32-bit on-die register bus; I_STAT retains write-zero-to-clear semantics and I_MASK retains its valid-line mask. Bus-level regression passed all four CI environments in workflow `50616626500`.
- [x] Timed CPU-interpreter `SB`/`SH` integration against I_MASK and I_STAT: verifies shifted byte/halfword lanes, the 11-bit I_MASK limit, and I_STAT write-zero-to-clear result (`0x700` after the upper-byte write). The regression passed Linux GCC, Linux Clang, macOS AppleClang and Windows MSVC in workflow `50617487974`.
- [ ] Remaining device-specific stall behavior under simultaneous DMA contention.
- [x] Equal-priority arbitration rotation: compile-time selector cases verify global age-rank selection across all seven DMA channels for two complete rotations. Runtime DMA5/DMA6 coverage accounts for DMA6's startup countdown; the live arbitration-state register is checked after both the PIO and OTC grants. The earlier startup-aware integration cases passed in workflow `50625170230`, and the equal-priority DMA5/PIO versus DMA6/OTC alternation regression passed in workflow `50850194957` (GCC, Clang, AppleClang and MSVC).
- [ ] Hardware timing and arbitration-state readback under all device combinations; the software rank model follows the documented longest-waiting rule, but still needs independent console traces.
- [ ] DMA arbitration against a live CPU write-buffer queue and exception/reset corner cases.
- [ ] Independent hardware timing traces and long-transfer performance profiling.

## References

- PSX-SPX DMA channels and DPCR: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- PSX-Wiki DMA priority measurements: https://psx.wiki/tests/dma-priority/
- PSX-Wiki DMA timing and SPU block-yield observations: https://psx.wiki/tests/dmatime/
