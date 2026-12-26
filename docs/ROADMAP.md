# NEMESIS Roadmap

This roadmap is a sequence of validation gates, not a claim that work is complete.

## Gate 0 — Repository and build foundation
- [x] CMake/C++20 build and smoke-test foundation.
- [ ] Record verified compiler versions and complete platform matrix for this milestone.

## Gate 1 — Executable and disc inspection
- [ ] Verify PS-X EXE parsing/loading against known, legally obtained samples.
- [x] Parse CUE FILE declarations, track modes, INDEX timestamps and explicit PREGAP metadata.
- [x] Resolve CUE FILE paths relative to the CUE file and validate referenced BIN file sizes.
- [x] Read raw BIN sectors by track-relative LBA, including stored INDEX 00 pregap sectors.
- [ ] Add robust mixed-sector-size file layout mapping within a single BIN.
- [x] Resolve track boundaries when a CUE switches FILE declarations and later reuses an earlier BIN.
- [x] Decode user data from MODE1/2048, MODE1/2352, MODE2/2336 and MODE2/2352 Form 1 sectors.
- [x] Validate Mode 1 and Mode 2 Form 1 EDC plus P/Q ECC, and Mode 2 Form 2 EDC/subheader integrity; reject damaged sectors.
- [ ] Implement EDC/ECC error correction, CIRC recovery and subchannel handling.
- [ ] Implement disc TOC, lead-in/lead-out, multi-session and virtual pregap behavior.
- [ ] Add CHD/ECM/PBP and other image-container backends.

## Gate 2 — MIPS analysis and translation
- [x] Add operation-aware GPR read/write masks and explicit load/store operation classification for CPU hazard analysis; decoder regressions cover representative operands and all memory-operation classes.
- [x] Add a pure external-bus profile decoder and transaction-shape planner for 8/16/32-bit requests, device-width beats and first/sequential markers; no runtime timing or bus behavior is enabled.
- [x] Select direction-specific COM phases (COM1 writes, COM2 reads, COM0/COM3 both) while preserving raw phase durations; aggregate timing remains gated.
- [x] Build pure per-strobe waveform fragments for CS setup, COM3 pulse shaping, COM1/COM2 release, COM0 inter-unit recovery and post-write recovery; no runtime bus timing changed.
- [x] Add persistent CPU-owned state for the internal RAM/scratchpad load continuation and shared clock scheduler; validate reset ownership and scheduler persistence across interpreter steps. This is the Phase E foundation only, not production deferred-load execution.
- [x] Integrate the persistent internal load continuation into the live interpreter for main RAM and scratchpad: resume without refetch, preserve the captured instruction and delayed-load state, use live DMA grants for RAM, bypass external arbitration for valid scratchpad accesses, sample exactly once, and commit architectural state once. Cover LB/LBU/LH/LHU/LW/LWL/LWR, DMA contention, interrupt acceptance boundaries, delay-slot exceptions, pre-sample failure recovery, and deferred instruction-cycle accounting. MMIO/BIOS/expansion accesses remain synchronous pending per-device sampling semantics. GCC, Clang and MSVC CI also build the tests-disabled production configuration. See docs/CPU_BUS_TIMING_AUDIT.md, docs/EXTERNAL_BUS_TRANSACTION_DESIGN.md, and docs/CPU_SHARED_CLOCK_SCHEDULER_DESIGN.md.
- [ ] Validate R3000A/MIPS-I decode and execution semantics against reference test vectors.
- [x] Correct and regress the MVMVA far-color (FC) hardware quirk: translation plus matrix column one contributes only LM=0 IR saturation flags; MAC/IR output is recomputed from columns two and three. The dedicated test checks all three IR saturation flags and the resulting MAC/IR values. A second regression sets LM=1 with negative FC translation and verifies that the discarded intermediate still uses LM=0 saturation semantics.
- [x] Model MVMVA's signed 44-bit accumulator wrap after each matrix-product addition, retaining intermediate positive/negative overflow flags even when later terms bring the result back into range. Regressions cover wrap-induced IR saturation and cancellation after overflow.
- [ ] Reconcile CPU load timing and write-buffer retirement with hardware measurements. Timed CPU SB/SH/SW/SWL/SWR queueing, dependent-read retirement, KSEG1 drains, full-queue retirement and CPU-issued DMA CHCR/DPCR ordering are implemented; live DMA-grant coupling, reset/exception edge cases and timing calibration remain open. See `docs/WRITE_QUEUE_INTEGRATION_AUDIT.md`.
- [x] Add an explicit CPU-owned store-continuation lifecycle (`captured → validated → payload_staged → enqueued → retired`) that retains the decoded store operation and captured GPR/effective-address snapshot. Payload staging derives SB/SH/SW/SWL/SWR lane masks and shifted values from that snapshot, rejects misaligned SH/SW before publication, and tests exactly-once transitions, cancellation boundaries and reset. W-buffer entries receive stable 64-bit identities; `publish_cpu_store_continuation` atomically attempts publication with that identity and leaves a full-queue continuation in `payload_staged` for retry. `release_cpu_store_continuation_after_enqueue` now frees the single instruction-continuation slot immediately after publication; tests publish a second store before the first retires and prove older FIFO retirement cannot acknowledge the newer continuation. This lifecycle is integrated into the live interpreter; the full-queue suspension/resumption path and its current regression coverage are recorded in the following checkpoint. See `engine/include/nemesis/mips/cpu_store_continuation.hpp`, `engine/include/nemesis/mips/write_queue.hpp` and `docs/CPU_STORE_CONTINUATION_DESIGN.md`.
- [x] Integrate guest-store continuation into the live interpreter: full-queue SB/SH/SW/SWL/SWR stores capture the decoded instruction and architectural snapshot, return `StepResult::waiting` without refetch or retirement, then resume after W-buffer progress and publish exactly once. Regressions cover branch-delay-slot preservation, all five store opcodes and their byte lanes, an older pending load surviving suspension and committing exactly once, DCIC discard while the W-buffer is full, instruction-cache-isolation stores, reset cancellation, and interrupt acceptance at the boundary after a suspended store resumes. These are deterministic software regressions; hardware retirement timing calibration remains open. See `docs/CPU_STORE_CONTINUATION_DESIGN.md` and `docs/WRITE_QUEUE_INTEGRATION_AUDIT.md`.
- [x] Add a CD-ROM cadence regression proving that sector delivery is invariant to split shared-clock advances at the exact sector boundary; the test checks no early delivery at period−1 cycles, delivery on the final cycle, and preservation of the fractional accumulator across a one-third/two-thirds split. This is a regression test for the existing cycle accumulator, not a claim of hardware-calibrated spindle timing. The test and roadmap commits passed the complete Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC matrix, including tests-disabled production builds (workflow runs 51652062636 and 51652092395).
- [x] Add and validate a pure store-payload staging primitive for captured SB/SH/SW/SWL/SWR instructions, including alignment rejection, lane masks, shifted SWL/SWR values, and one-shot effect publication guards. This is preparation only; it does not enqueue a store or suspend/resume a guest instruction. See `docs/CPU_STORE_CONTINUATION_DESIGN.md`.
- [ ] Complete CPU instruction coverage and exception behavior.
- [ ] Build static/dynamic recompilation with precise guest-state and exception handling.
- [ ] Compare interpreter and recompiler output over deterministic test programs.

## Gate 3 — Runtime and hardware systems
- [x] Initial guest RAM/scratchpad, bus, interrupt controller and DMA foundations.
- [x] Initial GPU VRAM, GP0/GP1, textured/untextured primitives and blend paths.
- [x] Initial three-channel timer register model.
- [x] Build the region-aware rational CPU-to-video oscillator bridge, GP1-derived dot-clock divider conversion, and shared integer CPU/GPU event timebase. Preserve fractional phase across chunked advancement and enumerate timestamped dot edges without rounding them to CPU boundaries. This is a timing foundation only; it does not generate calibrated HBlank/VBlank/raster events or GPU IRQ0. See `docs/PS1_TIMER_CLOCK_AND_SYNC_MODEL.md`.
- [ ] GPU timing, FIFO behavior, scanout and host presentation.
- [x] Initial XA/CD-input path, SPU ADPCM decoder, 512 KiB sound RAM, 24-voice register bank/playback coordinator with integrated ADSR Release and ENVX sample-pull updates, partial voice/KON/KOFF/ENDX register decoder, normal-mode manual SPU RAM transfer FIFO, and initial bidirectional DMA4 SPU block transfers connected to the PS1 bus.
- [ ] Complete SPU register/MMIO map, hardware-validated ADSR timing, DMA4 timing/backpressure and IRQ sources.
- [x] Implement the register-ordered SPU reverb DSP equations: Q14 IIR source/reflection path with VIIR special case, four Q14 comb taps, two Q14 all-pass feedback stages, Q15 EVOL, ESA-relative address wrapping and 22.05 kHz scheduling. Golden vectors cover IIR, ACC/APF, signed output gain and FIR impulse delay. Exact per-channel scheduling and physical-console validation remain open.
- [x] Add the 512-entry PS1 Gaussian coefficient ROM and four-tap interpolation using the pitch-counter fractional index, including three-sample history across ADPCM blocks.
- [x] Apply fixed-mode per-voice left/right volume and signed phase inversion in a stereo output mixer; expose stereo sample pull through PsxBus.
- [x] Add per-voice left/right sweep-volume state machines to the stereo mixer, using the documented 44.1 kHz shift/step accumulator and direct-mode seeding; high-shift quirks and exact hardware timing still require independent validation.
- [x] Integrate per-voice sweep volume into the stereo mix and map MVOLL/MVOLR plus read-only MVOLXL/MVOLXR current-volume registers; timing and sweep edge cases still need hardware validation.
- [x] Add IRQA address matching for voice ADPCM fetches and manual/DMA sound-RAM transfers, expose SPUSTAT.IRQ, and route the request to system IRQ9; capture/reverb IRQ sources remain open.
- [x] Add four rotating SPU capture buffers for CD L/R and post-ADSR voice 1/3 samples; gate capture writes with RAM_CTRL bits 3-2 and route capture-address matches through IRQA to IRQ9. XA decoder/CD-input PCM is consumed by the SPU render cadence, copied into CD L/R capture rings, and mixed with voice output through CD_VOL_L/R before main volume. Hardware reset/gain behavior, emphasis and cycle cadence remain open.
- [x] Add SPU reverb DSP and MMIO foundation: 32 configuration registers, EVOL/ESA/EON mapping, voice and CD send buses, register-ordered IIR input/reflection equations, four Q14 comb taps, two Q14 all-pass feedback stages, Q15 EVOL after wet-return resampling, and wet/dry summation before the shared main-volume stage. Add the documented 39-tap FIR rate converter for the 44.1/22.05 kHz boundary and deterministic stereo/cadence tests. Exact per-channel hardware scheduling and physical-console validation remain open.
- [x] Initial SIO0 byte-serial register map, port selection, IRQ7 path, digital-pad polling, and 128 KiB memory-card Get-ID/Read/Write protocol with sector checksums and in-memory image import/export.
- [x] DualShock-compatible analog mode, four 8-bit stick axes, configuration mode, mode-state query and initial rumble-byte mapping protocol.
- [ ] Exact SIO0 FIFO/IRQ timing, analog-button watchdog, rumble output backend, pressure-sensitive DualShock 2 reports, memory-card directory/filesystem validation, frontend integration and hardware validation. Initial SIO1 register/FIFO/IRQ and CPU-cycle TX framing, persistent memory-card image storage, and four-slot multitap protocol are implemented; their remaining host integration and hardware fidelity are tracked separately.
- [ ] Complete MMIO map, BIOS services and device timing integration.
- [x] Add a central DMA0–DMA6 bus arbiter using DPCR priority, MDEC/PIO/OTC word, GPU node, CD-ROM word and SPU block grant boundaries, with separate SPU inter-block request wait; see `docs/DMA_ARBITRATION_AUDIT.md`.
- [x] Add basic CPU external-bus waits while DMA0/DMA1/DMA2/DMA3/DMA4/DMA5/OTC owns or continuously requests the bus; instruction-cache hits and scratchpad accesses bypass the wait, as do modeled GPU/SPU yield windows.
- [x] Extend shared bus grants to GPU linked-list DMA2 with node-boundary arbitration and a CPU yield slot.
- [x] Integrate the four-entry R3000A CPU write queue for timed CPU stores, dependent reads, KSEG1 drains and CPU-issued DMA CHCR/DPCR ordering; timing calibration and full DMA grant coupling remain open.
- [x] Add bounded W-buffer retirement coverage across an active OTC DMA wait, preserving all four FIFO entries and committing each once in order after bus ownership returns. This verifies the software adapter contract only; hardware flush timing and DMA visibility remain open.
- [x] Add a pure pre-publication architectural guard to the CPU store-continuation record. It snapshots PC/next-PC, delay-slot state, source GPR values and the pending-load tuple; regression tests reject mutated snapshots. CI runs 51661395531 and 51661414886 passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. This is a preparatory helper only; live interpreter suspension/resumption for a full W-buffer remains open.
- [x] Add CPU-visible MDEC0/MDEC1 registers, reset/status/control, MDEC(1)/(2)/(3) parameter-word accounting, retained packed quantization tables and signed scale coefficients, bounded output FIFO and internal DMA0/1 endpoint wiring.
- [x] Add MDEC RLE/dequantization, provisional IDCT, YUV/monochrome conversion, six-block macroblock assembly, integrated monochrome 4/8-bit and RGB 15/24-bit staged output, and DMA0→MDEC→DMA1 tests for all output depths. RGB24 coverage spans two macroblocks and splits DMA1 across requests to exercise staged FIFO refill and DREQ1 transitions. Hardware-reference vectors, exact fixed-point rounding and hardware FIFO timing remain open. See `docs/MDEC_PIPELINE_AUDIT.md`.
- [x] Add MDEC DMA0/1 transfers through the MDEC endpoint, including DPCR arbitration, manual/request sync modes, DMA0 request-mode pause/resume against a full MDEC input FIFO, and DMA1 staged-output refill across split transfers. Hardware DREQ thresholds/timing remain unverified.
- [x] Add PIO DMA5 manual-mode bidirectional transfers through an injected expansion endpoint, including DREQ backpressure and shared DPCR arbitration; peripheral-specific behavior and timing remain open. See `docs/DMA_ARBITRATION_AUDIT.md`.

## Gate 4 — Game boot and compatibility
- [x] Initial CD-ROM byte-register, parameter/response FIFO, command and IRQ2 foundation.
- [x] CPU-cycle-paced multi-sector ReadN/ReadS streaming, raw-sector extraction and BFRD request handshake for the 2048-byte mode.
- [x] Multi-sector ReadN/ReadS pacing and sector-source error termination.
- [x] Initial CUE-derived absolute-LBA track lookup, including stored INDEX 00 pregaps and multiple BIN files.
- [ ] Hardware-like sector buffering/overrun behavior, full multi-session TOC/lead-in/lead-out, DMA transfer timing and command/interrupt latency.
- [x] Load a standard PS-X EXE payload and BSS through the full PsxBus RAM mapping, initialize the CPU entry/GP/stack state, and execute the loaded instructions through the timed bus interpreter. This is direct EXE handoff only; it does not emulate BIOS startup.
- [x] Cover PS-X EXE parser rejection boundaries for truncated headers, undersized payloads, and 32-bit load-range overflow; see `tests/test_psx_exe_loader.cpp`.
- [x] Make BIN sector reads transactional: read each complete sector into a bounded staging buffer before publishing it to the caller, and preserve the destination on truncated-file I/O failure. Regression truncates a mounted BIN during a sector read and verifies the caller buffer remains unchanged.
- [x] Make ISO 9660 extent reads transactional across multiple sectors: stage the complete file/directory extent and publish only after every sector succeeds. Regression injects a later-sector failure and verifies the caller buffer remains unchanged. The ISO and BIN transactional-read regressions passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC (workflow runs 51796320099 and 51797544586).
- [x] Add `load_psx_exe_from_disc()`: select a data track through `CdromSectorSource`, map ISO-relative LBAs from the track's INDEX 01 start, discover/read the `SYSTEM.CNF` BOOT target and pass the extracted PS-X EXE to the existing `PsxBus` loader.
- [x] Extend the complete host `load_psx_exe_from_disc()` regression with a reordered ISO descriptor sequence: a boot record at LBA 16, the PVD at LBA 17, and a terminator at LBA 18. Verify PVD discovery, `SYSTEM.CNF`/BOOT resolution, PS-X EXE handoff and execution of the loaded guest entry. This covers the full host loader wrapper; guest BIOS descriptor scanning remains a separate unfinished milestone. A synthetic source fixture verifies CPU entry/GP initialization, execution of the loaded program, missing-track rejection and undersized-buffer handling. This is a direct development handoff and explicitly bypasses BIOS firmware; it is not BIOS boot. GCC, Clang and MSVC passed workflow 51621755611.
- [x] Harden user-supplied BIOS ROM mapping against reads that straddle the 512 KiB ROM boundary, and verify a rejected replacement image leaves the already-loaded ROM intact. Synthetic tests cover final-byte access, valid final-word access, invalid halfword/word boundary crossings and replacement failure.
- [x] Add a narrow R3000A BIOS-entry CPU reset profile and a synthetic BIOS reset-vector instruction-fetch smoke test. CI verifies the reset PC, BIOS mapping, one fetched/executed instruction and PC progression on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC (workflows 51627119744 and 51628138258). This is not execution of a real firmware image or BIOS-mediated disc boot.
- [ ] Implement user-supplied BIOS loading/execution and boot the disc through BIOS-visible CD-ROM/DMA behavior.
- [ ] Boot Resident Evil 3 to a reproducible milestone using user-supplied game data.
- [ ] Validate video, audio, input, saves and transitions independently.
- [ ] Publish compatibility report and reproducible regression tests.

## Gate 5 — Platform targets
- [ ] Desktop renderer/audio/input backends.
- [ ] Android ABI, storage access, lifecycle and performance validation.
- [ ] iOS signing, sandbox and execution-model feasibility.
- [ ] Performance profiling and optimization.

## Release rule
A milestone is complete only when acceptance criteria, test evidence and known limitations are recorded.


## CD-ROM transfer
- [x] Single-sector CD-ROM DMA channel 3 in manual sync mode with force-start.
- [x] Time-stepped DMA3 word transfers, measured BIOS/game timing profiles, DEV5 DMA override and FIFO-starvation pause/resume.
- [ ] Automatic multi-sector DMA chaining and CPU-visible partial-block/bus-arbitration behavior.


## CD-ROM streaming
- [x] Add CPU-cycle-paced 75 Hz sector delivery and double-speed mode interval.
- [x] Add a `ReadS` catch-up regression: advancing three sector periods still delivers exactly one sector, and the unused elapsed time does not cause the next `ReadS` command to deliver early. The test verifies both successive sector payload markers.
- [x] Distinguish single-sector ReadS from continuous ReadN streaming.
- [x] Stop ReadN on a sector-source failure and report the CD-ROM error interrupt.
- [x] Require FIFO drain and INT1 acknowledgement before the next sector interval.
- [x] Advance the CD-ROM stream and service pending DMA3 from the PS1 bus cycle tick.
- [x] Add a bounded two-sector queue for unrequested CD-ROM sectors; on overflow, discard the oldest unrequested sector without inventing an overrun interrupt. The BFRD-promoted data FIFO remains stable while later sectors arrive. Synthetic tests verify overflow order and immutable in-flight sector data. This is a deterministic approximation, not a claim about physical decoder SRAM capacity.
- [ ] Validate per-sector DMA re-arming and add DMA transfer timing/chopping where required.
- [ ] Implement CD-ROM command/interrupt latency and multi-track TOC mapping.

## Phase E — BIOS and disc boot integration
- [x] Extend the synthetic BIOS guest program to issue CD-ROM `Setloc`/`ReadS`, enable the data request, and program DMA3 through guest MIPS stores to DPCR, DICR, MADR, BCR and CHCR. Host code advances the shared clock, then verifies all 512 words of the 2048-byte ISO PVD in guest RAM, DMA completion and IRQ3. This proves guest-issued DMA register programming and the integrated software transfer path; host-driven clock advancement remains, and retail BIOS firmware execution plus SYSTEM.CNF/PS-X EXE boot through BIOS remain open.
- [x] Add an owning `PsxBootMachine` session that keeps `PsxBus`, `CpuState`, `DiscImage` and `DiscImageTrackSource` in a stable lifetime; supports caller-supplied BIOS loading, transactional CUE insertion, safe media detach/eject, device reset ordering and BIOS-entry reset. Synthetic tests cover missing BIOS, valid BIOS instruction fetch, rejected BIOS replacement preserving the active image/state, disc attach, failed replacement preserving the mounted disc, eject and unload. This is boot-session/lifetime orchestration only; it does not execute real firmware or prove BIOS-mediated disc boot. See `engine/include/nemesis/mips/psx_boot_machine.hpp` and `tests/test_psx_exe_loader.cpp`.
- [x] Audit the current DiscImage → DiscImageTrackSource → CD-ROM controller → DMA3 → PS-X EXE loader boundaries and record the missing BIOS-to-disc boot stages and acceptance criteria. This is a source-level integration audit, not a boot implementation. See `docs/BIOS_DISC_BOOT_INTEGRATION_AUDIT.md`.
- [x] Audit the `PsxBootMachine` boot-session lifecycle: BIOS mapping versus explicit reset-vector start, disc-source attachment/replacement/eject ordering, non-owning adapter lifetime, and the distinction between `step()` and a BIOS boot session. This is a source-level lifecycle audit, not retail firmware execution. The documentation commit passed GitHub Actions run `51659445150` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. See `docs/BIOS_DISC_BOOT_INTEGRATION_AUDIT.md`.
- [x] Record the Phase D live-interpreter store-dispatch audit and Phase E boot-session lifecycle roadmap updates. The corresponding documentation commits `fa201299` and `45a2987` passed GitHub Actions runs `51659976816` and `51660009943`: Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC all completed successfully, including tests-disabled production builds. These runs validate the documentation commits and unchanged codebase; they do not validate live store suspension or retail BIOS boot.
- [x] Add an end-to-end synthetic CUE → DiscImage → DiscImageTrackSource → CD-ROM ReadS → PIO data-FIFO regression; verify all 2048 bytes delivered to the guest-facing CD-ROM register path. See `tests/test_disc_image_track_source.cpp`.
- [x] Add a synthetic CUE → DiscImage → DiscImageTrackSource → CD-ROM ReadS → DMA3 → guest RAM regression; verify all 512 transferred words, DMA completion and IRQ3. This validates the software integration path, not physical DMA timing. See `tests/test_disc_image_track_source.cpp`.
- [x] Extend the synthetic BIOS guest DMA3 regression to read CHCR, DICR and I_STAT from guest MIPS code, verify IRQ3 before acknowledgement and its cleared state afterward, and assert host interrupt-controller acknowledgement. The guest program observes the R3000A load-delay slot after MMIO loads; the result buffer is kept outside the DMA payload. Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC tests plus tests-disabled production builds passed workflow `51656530625` (commit `dabe017d`). Host-driven clock advancement remains; this is not retail BIOS boot or physical timing validation.
- [x] Add a synthetic two-track CUE → CD-ROM `GetTN`/`GetTD` regression, including track 2 start MSF and lead-out MSF through the guest-facing response FIFO. This validates the current single-session TOC command path only; multi-session, lead-in and full physical TOC behavior remain open. See `tests/test_disc_image_track_source.cpp`.
- [x] Cross-check the multi-track TOC against actual media access: seek to track 2's reported start MSF, issue `ReadS`, and compare the delivered 2048-byte sector with the synthetic second-track payload. GCC, Clang and MSVC CI passed (workflow 51613787811). This proves the current CUE/LBA/TOC/PIO mapping for the tested single-session MODE1/2048 case; it does not establish mixed-mode, multi-session or physical-drive fidelity.

- [x] Add a deterministic same-BIN MODE1/2048 CUE regression for an explicit virtual `PREGAP` followed by stored `INDEX 00` and `INDEX 01`: assert absolute LBA boundaries, reject reads in the virtual gap (no backing sector), and verify that stored INDEX 00 and INDEX 01 resolve to the expected BIN sectors through `DiscImageTrackSource`. GCC, Clang and MSVC CI passed (workflow 51615710111; companion metadata/parser workflows 51615542843). This is a focused single-track-layout regression, not full mixed-mode or multi-session pregap support.

- [x] Extend ISO 9660 from PVD/root parsing to bounded descriptor scanning (LBA 16–271), exact directory-record lookup, contiguous single-extent file/directory reads through 2048-byte user-data callbacks, `SYSTEM.CNF` `BOOT` parsing, and nested root-relative path resolution. Add a complete bounded discovery helper that reads `SYSTEM.CNF`, resolves its target and extracts the executable into caller-owned storage. Synthetic tests cover descriptor sequencing, version suffixes, block padding/boundaries, malformed records, empty files, multi-extent rejection and nested executable extraction. GCC, Clang and MSVC passed workflow 51621539213.

- [x] Add user-supplied BIOS ROM storage and read-only PS1 bus mapping: accept exactly 512 KiB, copy bytes into lazily allocated bus-owned storage, expose byte/halfword/word reads through the physical 0x1FC00000 window and KSEG0/KSEG1 aliases (0x9FC00000/0xBFC00000), reject writes, and allow explicit unload. Synthetic tests cover invalid-size rejection, little-endian reads, first/last bytes, all three address windows, ROM write protection, boundary crossings and failure-safe replacement. The implementation and alias regression passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC (workflows 51624712879 and 51625343035). This maps firmware bytes only; CPU reset-state initialization and BIOS execution remain open.

- [x] Tighten the CPU store architectural-guard regression matrix: reject an invalid pending-load tuple when the valid flag names register $zero, reject stale non-zero pending-load data when the valid flag is clear, and accept a canonical no-pending-load snapshot. Commit `860cb53372995f6b9a95d380091ba9e0da5c86f6` passed GitHub Actions run `51662594959` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. This validates the pure guard helper and its regression tests only; it does not connect the helper to live interpreter store suspension.


## Latest Phase D / Phase E integration checkpoint

- [x] Add a live PsxBus regression for the external IRQ line: request a DMA3 interrupt, verify that COP0 Cause.IP2 reflects the controller line even while CPU delivery is masked, enable IEc/IM2 and verify interrupt entry at the instruction boundary, then acknowledge I_STAT and verify IP2 deasserts. The regression is in tests/test_mips_exceptions.cpp.
- [x] Extend the synthetic BIOS guest DMA3 regression with a guest exception handler that reads Cause, stores the value in uncached RAM, acknowledges only DMA3 through I_STAT, executes RFE and returns to the guest program. The guest verifies DMA3 state before/after acknowledgement and the saved Cause value. This remains a synthetic firmware program; it does not parse the disc filesystem or launch the EXE.
- [x] The above code state passed GitHub Actions workflow 51664167573 on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including the test suite and tests-disabled production build.
- [x] Integrate live CPU store suspension/resumption for queueable SB/SH/SW/SWL/SWR operations: when the four-entry W-buffer is full, the interpreter captures the decoded store and architectural snapshot, returns waiting without refetching, then retires one older FIFO entry, publishes the staged store once, releases the continuation slot and advances the guest instruction. Regressions cover a suspended fifth SW, two later stores reusing the released slot, and interrupt acceptance at the next architectural boundary. This is the live integration path, not completion of every corner case.
- [x] Complete deterministic store-continuation regressions for DCIC discard with a full W-buffer, instruction-cache-isolation stores, reset cancellation, and interrupt acceptance after a suspended store resumes. Combined with earlier coverage, tests exercise delay-slot identity, SB/SH/SW/SWL/SWR lane masks and exactly-once publication, and pending-load preservation. Workflows `51751495236`, `51752041930`, `51752146252` and `51753658474` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC (including tests-disabled production builds). Hardware retirement-timing calibration and broader exception interleavings remain open.
- [x] Add architectural-conflict regressions for a suspended store when its captured source GPR changes, and when its pending-load tuple changes before resume. Both tests verify that the interpreter reports `continuation_conflict` without advancing PC, publishing a store, draining the queue or overwriting the changed architectural state. Workflow `51758407387` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Add ISO boot-path rejection regressions for an empty path component (`DIR//GAME.EXE;1`), a trailing separator (`DIR/`), and a directory record used as the final executable file. Workflow `51758441661` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Add an ISO 9660 regression where `SYSTEM.CNF` spans multiple sectors and its `BOOT` assignment begins in the second sector; verify complete file assembly before parsing and resolving the executable path. The corrected directory-record alignment fixture passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51753567191`, including tests-disabled production builds. This validates host-side ISO file discovery only; the synthetic BIOS guest still uses fixture-known LBAs.
- [x] Extend the synthetic BIOS guest beyond the PVD smoke test: it now requests the root-directory and SYSTEM.CNF sectors, reads both sectors of a multi-sector EXE through guest-programmed CD-ROM DMA3, performs a guest-side EXE setup/payload copy and jump, then executes the payload to a deterministic RAM completion marker. The synthetic program uses fixture-known LBAs and a deliberately narrow guest-side loader; it is not a retail BIOS or a general ISO9660/SYSTEM.CNF parser.
- [x] Add an end-to-end host-loader regression for a nested `SYSTEM.CNF` target (`SUBDIR/GAME.EXE;1`): resolve the root directory entry, read the child directory, locate the executable record and load its PS-X EXE payload. The corrected synthetic directory identifier and fixture passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51756724229`, including tests-disabled production builds. This validates nested host-side ISO path traversal; the synthetic BIOS guest still uses fixture-known LBAs.
- [ ] Complete general guest BIOS boot compatibility. The synthetic guest now derives the root-directory LBA from the PVD and the current three-block regression performs three explicit guest ReadS + DMA3 transfers for a 6144-byte root extent, placing SYSTEM.CNF and the BOOT executable record in block three. The guest searches identifiers in the currently loaded block, then requests SYSTEM.CNF and the EXE through guest-issued CD-ROM/DMA3 and executes the fixture payload after header-based setup/copy. Remaining limits: PVD is still assumed at LBA 16; root blocks are explicitly requested and each replaces the previous buffer rather than being iterated from the advertised extent size; SYSTEM.CNF parsing still uses a fixture-specific text offset and fixed path component; nested guest path traversal and size-driven arbitrary EXE streaming remain incomplete; retail BIOS and RE3 boot compatibility remain unverified. Host-side ISO discovery is more general but remains separate.

- [x] Add a `PsxBootMachine::load_disc_executable()` development handoff that uses the machine-owned `DiscImageTrackSource`, CPU and bus to resolve `SYSTEM.CNF`, load the selected PS-X EXE, and reject calls when no disc is mounted. The nested, reordered-root, multi-sector `SYSTEM.CNF` CUE fixture now exercises this owning-session API end to end and steps the loaded payload. This is a direct host-side EXE handoff, not BIOS execution or retail-firmware boot.

## Latest Phase D / Phase E validation — 2026-12-25

- [x] Extend the live suspended-store architectural guard to snapshot only CP0 Status bits that affect store execution (IsC and KUc). A regression changes IsC while the W-buffer is full and verifies `continuation_conflict`, preserved architectural state and no store publication. An initial all-Status comparison incorrectly rejected an unrelated interrupt-enable update; the guard was narrowed to the semantic bits. Final workflow `51769346290` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. This does not claim full CP0 exception/timing fidelity.

- [x] Extend the suspended-store architectural guard to snapshot the delay-slot branch-taken state and target address. Add a regression that mutates the pending branch target while a store is staged, verifies `continuation_conflict`, and confirms the caller's delay-slot state and full W-buffer remain untouched. The cumulative change, including compatibility overloads for existing guard callers, passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51762603224`.
- [x] Add a suspended-store regression for a taken-to-not-taken delay-slot branch mutation while the store is staged. It verifies `continuation_conflict`, preserves the changed branch state and full W-buffer, and prevents store publication. Corrected expectation passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51764069104`.
- [x] Add a suspended-store continuation conflict regression for a mutated current PC. The test verifies `continuation_conflict`, preservation of the caller-mutated PC and next-PC, an intact full W-buffer and a still-staged continuation with no store publication. GitHub Actions workflow `51760451646` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Add a suspended-store continuation conflict regression for a mutated architectural next-PC value. The test verifies `continuation_conflict`, unchanged current PC, preservation of the caller-mutated next-PC, an intact full W-buffer and a still-staged continuation with no store publication. GitHub Actions workflow `51759532032` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Extend the real CUE/BIN integration fixture through `DiscImage::open` and `DiscImageTrackSource` with a multi-sector `SYSTEM.CNF` and nested `SUBDIR/GAME.EXE;1` target. Verify ISO-relative track mapping, nested directory traversal, PS-X EXE extraction, CPU entry state and execution of the loaded payload. GitHub Actions workflow `51759302647` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Extend the synthetic BIOS guest to extract the full 32-bit PVD root-directory extent, read that guest-discovered sector, extract the first root record's full 32-bit extent, and request SYSTEM.CNF. Add a shared guest BIOS routine that converts a 32-bit ISO LBA to BCD minute/second/frame using R3000A DIVU and the CD lead-in; the routine is exercised with LBA `80` (beyond the first 75-frame block). The program layout preserves the fixed IRQ vector. Workflow `51767870005` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Extend guest directory processing through the fixture's second root record: advance by the first record's length, compare the ten-byte filename at the fixture's `BOOT` path offset against the second record identifier, extract the second record's 32-bit extent as the executable LBA, and request that sector. Derive the following payload-sector request from executable LBA + 1. Workflows `51767238102` (BOOT-name comparison) and `51767870005` (guest LBA-to-MSF integration) passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Extend the guest boot regression to a one-minute ISO extent (`4580` → `01:03:05`) to exercise the minute field of LBA-to-MSF conversion. Workflow `51768071021` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Add host-side ISO boot-discovery regressions for reordered root-directory entries (including a nested executable target) and a root directory spanning multiple 2048-byte sectors. The multi-sector fixture places `SYSTEM.CNF` after the first sector and verifies nested-directory resolution plus executable extraction. Workflow `51776913355` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. This validates the host ISO loader only; it does not generalize the synthetic BIOS guest parser or validate retail firmware boot.
- [x] Exercise the owning boot-session handoff lifecycle: reject loading before insertion and after ejection, and verify a failed replacement CUE does not discard an already mounted disc. The real CUE/BIN integration test then successfully loads and steps the retained disc's executable. This covers host-session media transactionality, not guest BIOS boot.
- [ ] Phase E next milestone: discover the PVD by scanning the ISO volume-descriptor sequence; replace the three explicitly emitted root-sector requests with an extent-size-driven guest loop that scans records across blocks; parse `SYSTEM.CNF` independently of the fixture's fixed text offset; resolve nested guest paths; and stream the EXE payload with a size-driven CD-ROM/DMA3 loop. Then validate with a user-supplied retail BIOS and legally supplied game image.

- [x] Add R3000A signed arithmetic overflow regressions for ADD, SUB and ADDI, including destination/PC preservation on exceptions and a valid signed-boundary operation. Workflow `51787593147` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] Add unsigned arithmetic wraparound regressions for ADDU, SUBU and ADDIU, and verify ISO9660 path and directory identifiers are matched case-insensitively. Workflow `51788906782` passed Ubuntu/GCC and Ubuntu/Clang; the MSVC job was also reported successful after completion.
- [x] Add a taken branch delay-slot signed-overflow regression, checking EPC, Cause exception code, BD/BT state, target address and destination preservation. Workflow `51789011623` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] Complete the boot-session media lifecycle regression: a failed replacement CUE leaves the previous disc mounted and usable, and loading after ejection returns `disc_not_loaded`. The follow-up buffer-scope correction passed all CI jobs in workflow `51790793984` (Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC).

- [x] Verify failed PS-X EXE loading is transactional: a malformed executable discovered through a valid ISO returns `invalid_executable` without changing the CPU entry state or overwriting a pre-existing RAM marker. Workflow `51793050774` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Verify ISO boot discovery preserves caller-owned output state on preflight failures: undersized `SYSTEM.CNF` and executable buffers leave the output metadata and destination bytes unchanged. Workflow `51793580001` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Add a `SYSTEM.CNF` BOOT-path overflow regression: a path longer than the bounded 255-character destination returns `boot_path_too_long` and leaves the caller's prior `Iso9660BootConfig` unchanged. Workflow `51794091249` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Document the latest ISO boot-discovery preflight guarantees: undersized caller-owned config/executable buffers and oversized BOOT paths fail without partially publishing output state. Workflow `51793995666` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] Accept CUE metadata directives, file types and track modes without ASCII case sensitivity, and cover a mixed-case two-track sheet with a quoted filename, MODE2/2352, AUDIO and PREGAP. Workflow `51794679720` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Reject CUE `INDEX` records whose sector positions move backwards, while retaining ascending index-number validation; regression covers `INDEX 00` followed by an earlier `INDEX 01`. Corrected fixture and implementation passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51795181075`.
- [x] Resolve ISO 9660 boot-file paths that omit the conventional `;1` version suffix: retry only the final file component, preserve explicit version requests (for example `;2`), and leave caller output unchanged on a failed lookup. Regression coverage passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51805737790`.
- [x] Add DiscImage regressions for a BIN whose byte size is not sector-aligned and for a CUE `INDEX 01` at the first sector beyond the image. Both fail with their specific validation errors rather than exposing an invalid track. Workflow `51795268525` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

- [x] Harden PS-X EXE handoff entry validation: require a word-aligned entry point inside the loaded payload, reject aligned out-of-range entry points before modifying guest RAM or CPU state, and preserve the existing unmapped-memory regression by keeping its entry address inside the intended load range. The final regression and tests-disabled production build passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51811269782` (commit `22a1d425`).
- [x] Add a mounted-media I/O failure regression: open a valid CUE/BIN image, truncate the backing BIN after the image is mounted, and verify that the next sector read reports `sector_read_failed` rather than returning stale or partial sector data. Workflow `51795632260` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. This validates runtime error reporting for a backing file that changes after mount; it does not add hot-reload or media-change notification semantics.
- [x] Close the latest Phase D validation loop for external-bus timing boundaries and compiler diagnostics: exercise the maximum COM phase profile (15-cycle phases plus setup gap), make bounded phase narrowing explicit, and correct the test diagnostic newline literal. Workflows `51795492384`, `51795453097` and `51795387385` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] Extend `SYSTEM.CNF` parser coverage for tab-separated assignments, mixed-case `BOOT`/`cdrom:` tokens, CR-only line separation and a final line without a newline. This validates host-side text parsing only; the synthetic BIOS guest parser remains deliberately narrower.

- [x] Optimize `GuestMemory::can_write()` range preflight from a per-byte translation walk to checked 64-bit endpoint/segment validation. Preserve the full 8 MiB RAM mirror window, reject RAM/scratchpad boundary crossings, reject the KSEG1 scratchpad alias and 32-bit address wrap; add explicit range-boundary regressions. CI validation is tracked on the current Phase D/E branch checkpoint.

- [x] Parse ISO 9660 directory-record interleaving metadata (`file_unit_size` and `interleave_gap_size`) and reject non-zero values explicitly in the contiguous-extent reader instead of silently reading incorrect sectors. Regression verifies both metadata fields and the `unsupported_interleaving` error. Workflow `51814487778` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including the production configuration.

- [x] Expand R3000A signed DIV regression coverage to the complete sign matrix (`-7/-3`, `7/3`, existing mixed-sign cases), zero dividend and positive dividend divided by zero. Assertions verify truncation toward zero, dividend-signed remainder and the modeled positive-dividend divide-by-zero result. CI validation is tracked on commit `6fd18b8018326b74a0b4c8a33d69aff520064e98`.

- [x] Add a taken-branch delay-slot AdEL regression for a misaligned LW: verify exception code, branch EPC, BD/BT, TAR, BadVAddr publication, destination-register preservation and BEV vector entry. The test is in `tests/test_mips_exceptions.cpp`; its cross-compiler CI result is tracked by the commit that records this checkpoint.
- [x] Add a reserved-instruction delay-slot regression for a taken branch: verify RI code, EPC, BD/BT, TAR, destination-register preservation and BEV vector entry. Commit `52e49673299e98de121f2c3553f17a1ca73ca112` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51815504399`.
- [x] Complete signed R3000A DIV sign-matrix regression coverage. Commit `6fd18b8018326b74a0b4c8a33d69aff520064e98` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51815373188`.

- [x] Add R3000A exception regressions for misaligned LW (AdEL) and SW (AdES) in a taken branch delay slot. Verify EPC/BD/BT/TAR, BadVAddr, BEV vector selection and that the faulting destination/memory write is not committed. Workflows `51816126794` and `51816179463` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] Add BREAK and coprocessor-unusable (CpU) exception regressions in a taken branch delay slot. Verify exception code, delay-slot metadata and vector state; the CpU case also verifies BadVAddr is unchanged. Workflows `51816329995` and `51816389198` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

- [x] Add an ISO 9660 descriptor-scan transactionality regression: inject a sector-read failure during the bounded descriptor walk and verify the caller's previously populated volume-space and root-directory outputs remain unchanged. GitHub Actions workflow `51817197496` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. This validates failure-safe host-side descriptor discovery; guest BIOS descriptor scanning remains open.

- [x] Add an adjacent R3000A `LWL`/`LWR` same-destination regression that verifies the second merge forwards the first instruction's pending-load value, then retires the merged result exactly once. The fixture checks the intermediate pending value (`0x55BBCCDD`), merged pending value (`0x55443322`) and final GPR value. Workflow `51818782361` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including the production build.
- [x] Extend the synthetic BIOS guest path from sector delivery through a restricted guest-side PS-X EXE handoff: guest-issued ReadS + DMA3 transfers retrieve the PVD, root directory, SYSTEM.CNF, EXE header sector and following payload sector; guest code scans root records by identifier, extracts the configured 13-byte executable name at a fixture-specific BOOT offset, initializes tested GP/SP/FP and BSS state, copies the fixture payload, jumps to the entry point and executes it to a deterministic RAM marker. Workflow `51818782361` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. The guest implementation remains limited to PVD LBA 16, a one-sector root buffer, fixed-offset/fixed-length BOOT parsing and a single payload sector; general descriptors, nested guest paths, arbitrary-length EXE loading and retail BIOS/RE3 compatibility remain open.
- [x] Move the synthetic guest BIOS boot fixture's ISO root directory from LBA 4580 to LBA 4200 and verify that guest firmware reports and DMA-reads the relocated extent, with the dependent SYSTEM.CNF and executable sectors following the updated layout. This guards against a stale root-extent fixture assumption; it does not yet test PVD descriptor scanning or directory-record iteration. Code commit `18e9fd20528fcd487fe07f7d6f89f1d92b9e43bc`; workflow `51819543525` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] Resolve ISO boot-path components with the conventional `;1` version fallback, including nested directory identifiers; preserve explicit version requests (for example `DIR;2`) without silently falling back. Regression covers `DIR;1`, explicit-version rejection and failure-safe output. The fixture offsets were corrected for the longer identifier. Workflow `51821977884` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds (commit `298ff264`). Host ISO path resolution only; guest BIOS directory traversal remains fixture-specific.
- [x] Extend the synthetic BIOS guest's root-directory handling to iterate records and compare each ten-byte identifier against the BOOT filename bytes loaded from SYSTEM.CNF. The regression inserts an unrelated same-length `NOPE.EXE;1` before `GAME.EXE;1`; guest code skips the decoy, finds the requested entry, publishes its LBA and starts the guest CD-ROM ReadS + DMA3 request. Workflow `51825073052` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. **Scope:** the guest parser still assumes SYSTEM.CNF is the first root entry, uses its fixture's fixed BOOT text offset and compares a ten-byte filename; the root directory scan is limited to the already DMA-loaded one-sector buffer.


- [x] Synthetic BIOS guest root-directory lookup now searches for `SYSTEM.CNF;1` by identifier instead of assuming it is the first record; the guest then scans the same root directory for the BOOT executable identifier. The fixture deliberately orders a decoy, the executable, then SYSTEM.CNF. Workflow `51825652502` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. Scope remains bounded to a one-sector root directory and fixture-specific SYSTEM.CNF parsing; this is not retail BIOS compatibility or a complete game boot.

- [x] Record the corrected synthetic guest BIOS milestone scope and documentation validation. Commits `1cdfc6e21886242ec8819d6d8c31d45b9b42752c` and `eb95035d459374f00f5642fabd10dcff8047c35c` passed workflows `51831467508` and `51831499859` respectively, each across Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] Extend the synthetic BIOS guest fixture's executable directory-identifier comparison from the former ten-byte placeholder to the 13-byte PS-X-style identifier `SLUS_009.23;1`, keeping the SYSTEM.CNF BOOT target and root record consistent. Workflow `51830219863` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests and tests-disabled production builds. This is a more representative identifier-length regression only; the fixture name is not asserted to be Resident Evil 3's retail executable identifier, and guest BOOT parsing remains fixed-offset and fixture-specific.

- [x] Refactor host-side ISO 9660 boot discovery and nested BOOT-path resolution to search directory extents one 2048-byte logical block at a time instead of loading each complete directory into the caller's scratch buffer. Regressions cover a multi-block root with SYSTEM.CNF in its second block, a multi-block nested directory with the executable in its second block, and a boot-discovery call using only one sector of directory scratch. The search validates directory metadata and volume bounds before reading and preserves output on read failure. This is host-side ISO discovery; the synthetic BIOS guest parser remains bounded and unchanged. Implementation/test commits: `9014f4f9`, `79cbf388`, `3d4baee4`, `b2b38968`. Cross-compiler CI validation for the one-sector scratch-buffer checkpoint is recorded by the follow-up regression workflow.

- [x] Validate a second guest-side PS-X EXE payload-sector transfer through CD-ROM ReadS + DMA3. The generated guest routine derives the second payload-sector LBA from the EXE extent, issues Setloc/ReadS, configures DMA3 and verifies all 512 transferred words, including the final marker. Workflow `51841301192` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. This is a second-sector regression only: guest loading is still not a loop over the EXE header's arbitrary payload length, and the synthetic BIOS limitations above remain open.

- [x] Extend the synthetic BIOS guest EXE fixture to three 2048-byte payload sectors (0x1800 bytes). Guest code now performs separate ReadS + DMA3 transactions for the first, second and third payload sectors, and the handoff copies the staged payload into its PS-X EXE load address before transferring control. The regression checks the three-sector staging/copy boundary and the final payload marker. Workflow `51845007705` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. **Scope:** the guest requests are still explicitly generated per sector; this is not yet a generic loop driven by the EXE header's payload size, nor a validation with retail BIOS or Resident Evil 3 data.
- [x] Verify exact-length guest EXE payload copying when the header size is not divisible by four. The synthetic guest handoff copies the aligned word range, then uses byte loads/stores for the final 1–3 bytes. The 0x17FF-byte fixture checks all three trailing bytes independently after the guest copy. Workflows `51845586782`, `51845590660`, `51845710335` and `51845724995` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. This closes the guest handoff's word-alignment tail case for the tested fixture; it does not make the guest CD-ROM sector requests generic.


## Phase D / Phase E validation checkpoint — 2026-12-25 (continued)

- [x] Add a host disc-to-RAM regression for a PS-X EXE with a 0x17FF-byte payload spanning three 2048-byte sectors, including a three-byte partial-word tail. The fixture verifies the final payload bytes, executable entry handoff and BSS zero-fill through `load_psx_exe_from_disc()`. Workflow `51846401947` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including the production configuration with tests disabled. This validates the host-side loader path; it does not yet prove that the synthetic BIOS guest can stream arbitrary EXE lengths from CD-ROM.
- [x] Add R3000A exception-priority regressions for a misaligned watched LW and SW. The tests require AdEL/AdES and BadVAddr to win before the data-watchpoint comparator sets DB/DA/READ or DB/DA/WRITE. The final branch commit containing the test passed the complete GCC/Clang/MSVC matrix in workflow `51846401947`; the earlier standalone test commit failed because of a duplicate local fixture name, corrected before final validation.


- [x] Extend the host disc-to-RAM PS-X EXE regression to a 0x4003-byte payload (nine payload sectors plus a three-byte partial-word tail). The test verifies the exact tail bytes, entry handoff and BSS zero-fill through `load_psx_exe_from_disc()`. Workflow `51847193638` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. This is host-side extraction/loader coverage; the synthetic guest BIOS still uses explicitly emitted sector requests and is not yet a generic size-driven CD-ROM loader.

- [x] Add R3000A data-watchpoint priority regressions for misaligned LW and SW in a taken branch delay slot. The tests verify AdEL/AdES rather than a data-break exception, preserve branch EPC plus BD/BT/TAR and BadVAddr, and confirm the read/write watchpoint status bits remain clear. Commit `a924f2d0474f55c2fafcca4d8aa5742a2fc63024` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51847766973`, including tests-disabled production builds. This covers the tested alignment-fault priority cases; it does not claim complete DCIC lane or timing equivalence.


## Diagnostic launcher checkpoint — 2026-12-25

- [x] Add the `nemesis_boot` command-line diagnostic executable for Linux/Windows builds. It accepts a user-supplied CUE image and either a user-supplied 512 KiB PS1 BIOS (`--bios`) or the explicit development-only direct PS-X EXE loader (`--direct-exe`), with a bounded instruction budget (`--steps`). It reports boot/load errors and the CPU stop state. No BIOS, disc image, game executable or copyrighted game data is bundled.
- [x] Add CTest smoke coverage for help output, required/mutually-exclusive boot modes, and acceptance of both valid mode argument shapes before media loading. Workflow `51849678402` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC for invalid-mode cases; workflow `51849720790` passed all three for accepted-mode cases. Both workflows also completed tests-disabled production builds successfully.

**Scope boundary:** this is a diagnostic entry point, not a finished game launcher. BIOS mode executes the current CPU/bus/device implementation for a bounded instruction count; direct-EXE mode intentionally bypasses BIOS firmware. Neither mode provides the GPU renderer, audio output, game controls, nor proof of Resident Evil 3 boot compatibility. The guest BIOS test fixture still has bounded ISO-directory and CD-ROM payload-loading behavior described below.


## Guest BIOS multi-block root-directory checkpoint — 2026-12-25

- [x] Extend the synthetic BIOS guest sequence to issue a second guest-side CD-ROM `Setloc`/`ReadS` + DMA3 request for root-directory LBA + 1. The fixture advertises a 4096-byte root extent, keeps its first logical block separate, and places `SYSTEM.CNF;1` plus the BOOT executable record in the second block. The guest fetches that block into its bounded directory buffer before its identifier scan, then continues with guest-issued SYSTEM.CNF and EXE reads. This is a second-block integration checkpoint, not yet a generic loop across every root-directory sector: the synthetic guest currently fetches one additional block explicitly and scans that buffer. GCC and Clang test suites and tests-disabled production builds passed workflow `51850707726`; Windows/MSVC was still running when this entry was recorded.

**Remaining guest boot gaps:** iterate over arbitrary root-directory extents, preserve/scan records across all blocks rather than replacing the buffer, parse SYSTEM.CNF without a fixture-specific text offset, resolve nested guest paths, and stream an arbitrary EXE payload length with a size-driven CD-ROM/DMA loop. Retail BIOS and Resident Evil 3 boot compatibility remain unverified.


## CD-ROM ReadN/ReadS command and data IRQ ordering — 2026-12-25

- [x] Model the ReadN/ReadS command response as INT3 before the first sector-ready INT1. The first sector still arrives on the cycle-paced sector boundary; if INT3 remains pending at that point, the data-ready interrupt is retained and promoted to INT1 after INT3 is acknowledged.
- [x] Clear a deferred data-ready interrupt when Init resets the drive state or a command error aborts the stream.
- [x] Add controller regression coverage for a sector arriving while ReadS INT3 remains pending, then verify INT1 is exposed only after the command response is acknowledged. Update sector-stream, DMA, XA-filter, arbitration and ReadS/ReadN tests to acknowledge command responses explicitly.
- Workflow `51851913236` completed successfully on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds. This change improves the CD-ROM command/sector event sequence but does not model all drive latency, seek, decoder or interrupt edge cases.


## Guest BIOS three-block root-directory checkpoint — 2026-12-25

- [x] Extend the synthetic BIOS guest root-directory fixture from two to three logical blocks (6144 bytes). The guest issues a third explicit Setloc/ReadS + DMA3 request for root LBA + 2; SYSTEM.CNF and the executable directory record exist only in the third block. The test verifies the full third-sector transfer before the guest identifier scanner discovers SYSTEM.CNF and proceeds through the existing EXE handoff path. Commit `7b90dfed077a03636b43e00c91bd40c7a1801eb2` passed workflow `51852677941` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Scope boundary:** this is a three-block integration regression, not an arbitrary extent loop. The guest still explicitly fetches each of the three blocks into the same 2048-byte buffer, and the SYSTEM.CNF parser, nested path resolution, descriptor discovery and arbitrary-length CD-ROM EXE streaming remain open.


## Host ISO root-directory scan with partial final block — 2026-12-25

- [x] Verify the host-side `load_psx_exe_from_disc()` path can discover `SYSTEM.CNF;1` and the executable when the PVD root extent is 5000 bytes: three logical sectors with only 904 bytes valid in the final sector. The fixture keeps the directory scratch at one logical sector and places the boot records in the third block.
- [x] Preserve the expected executable size, entry PC, GP value and execution marker after boot discovery and loading.
- [x] Workflow `51853634400` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [ ] This validates the host ISO scanner and loader only. It does not turn the synthetic guest BIOS's three explicit root-sector requests into an extent-size-driven loop, and it does not validate retail BIOS or Resident Evil 3 boot compatibility.


## Transactional failure during multi-sector PS-X EXE disc loading — 2026-12-26

- [x] Add a regression that fails the final sector read of a multi-sector executable after earlier sectors have been read successfully.
- [x] Verify the disc loader reports ISO sector-read failure and does not publish a partial CPU handoff: PC and a sentinel GPR remain unchanged.
- [x] Verify guest RAM and the caller-owned executable buffer retain their pre-call contents after the failed load.
- [x] Workflow `51915927636` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [ ] This validates host-side transactional failure handling. It does not implement a generic guest BIOS CD-ROM/DMA3 payload loop or establish retail-game compatibility.


## Guest SYSTEM.CNF BOOT-token scan — 2026-12-26

- [x] Change the synthetic guest MIPS test program to search the loaded SYSTEM.CNF buffer for the complete `BOOT = cdrom:\\` prefix instead of assuming the BOOT assignment begins at a fixed byte offset.
- [x] Place a `TITLE` line before the BOOT assignment in the guest fixture, so the test proves the scanner can find the token after preceding configuration text.
- [x] Raise the guest program's bounded instruction budget to 100000 steps so the scan can traverse the full 2048-byte configuration buffer.
- [x] Workflow `51917486817` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [ ] The guest scanner still requires the exact prefix and is not a complete SYSTEM.CNF grammar parser. Root-directory reads remain three explicit guest transactions into one reused sector buffer; nested guest path traversal and size-driven arbitrary EXE CD-ROM/DMA3 streaming remain incomplete. This is synthetic firmware test coverage, not retail BIOS or Resident Evil 3 boot validation.


## Guest BIOS PVD-bounded root-directory scanning — 2026-12-26

- [x] Extract the 32-bit little-endian root-directory data length from the PVD root directory record (byte offsets 166–169 / 0xA6–0xA9) in a separate synthetic guest MIPS routine, keeping the routine outside the BIOS exception-vector area.
- [x] Publish the parsed extent length to guest RAM at physical address 0x9004. The SYSTEM.CNF and executable directory scanners calculate the root extent end from this value rather than assuming a fixed 6144-byte directory.
- [x] Bound each scanner: the current record pointer must remain below the extent end, and each record end must not exceed the advertised extent end. Validate the minimum record size only after the identifier length matches the target, so unrelated shorter valid records are skipped rather than rejected.
- [x] Exercise a 5000-byte root extent (three sectors, with 904 valid bytes in the last sector), with target records in the final partial block. Workflow `51921953921` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Limitations:** the synthetic guest still issues three explicitly generated root-sector reads; it does not yet loop over an arbitrary number of sectors from the PVD length. The guest SYSTEM.CNF scanner still recognizes the exact `BOOT = cdrom:\\` prefix, and nested guest directory traversal plus size-driven arbitrary EXE CD-ROM/DMA3 streaming remain incomplete. This is generated guest test firmware, not retail BIOS or Resident Evil 3 boot validation.


## Host ISO directory streaming and nested path regressions — 2026-12-26

- [x] Extend the host-side directory-entry streaming test to a 8704-byte root extent: five logical sectors, with only 512 bytes valid in the final sector. The target record exists only in that partial final block; the test verifies all five reads and the discovered record metadata.
- [x] Inject failure on the fifth sector read and verify the scanner reports `sector_read_failed`, counts the failed attempt, and preserves the caller's previous output record.
- [x] Add path-resolution coverage for two nested directory components (`DIR;1/SUB;1/GAME.EXE;1`), using independent extents and a one-sector scratch buffer.
- [x] Workflows for commits `16f787d4` and `dd68a4d1` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Scope:** these are host-side ISO scanner/path resolver regressions. They do not change the synthetic guest BIOS's three explicit root-sector CD-ROM/DMA3 requests, nor establish retail BIOS or Resident Evil 3 boot compatibility.


## Nested ISO boot-discovery integration — 2026-12-26

- [x] Add an end-to-end host-side boot-discovery regression where `SYSTEM.CNF;1` is located at the root and its `BOOT` path resolves through two nested directory extents (`DIR;1/SUB;1/GAME.EXE;1`). The fixture includes CRLF configuration text with a title line before `BOOT`, ensuring the host parser does not rely on the first line or a fixed byte offset.
- [x] Validate the final fixture correction on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. Workflow `51924566383` passed all three jobs.

**Scope:** this closes the host-side integration path for nested ISO boot discovery. It does not extend the generated guest BIOS parser or its three explicit root-sector reads; guest nested-directory traversal and arbitrary-length CD-ROM/DMA3 EXE streaming remain open.


## CD-ROM DMA pre-armed and multi-sector continuation regressions — 2026-12-26

- [x] Verify a guest can arm manual DMA3 before the first ReadN sector becomes ready: the channel remains busy without modifying destination RAM before the sector deadline, then transfers the sector when data becomes available.
- [x] Extend the scenario to a single 1024-word DMA3 request spanning two ReadN sectors. After the first 2048-byte buffer drains, reassert BFRD without rewriting CHCR; the still-active DMA3 request resumes at the next RAM address when the second sector arrives.
- [x] Verify the second sector's full 2048-byte payload, final CHCR completion and DICR channel/master flags.
- [x] Workflow `51928503545` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.
- [x] The follow-up multi-sector continuation regression is committed as `101e59c7`; workflow `51928630870` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Scope:** this exercises the existing CD-ROM FIFO and DMA3 scheduler using a real CUE/BIN-backed `DiscImageTrackSource`. It validates a bounded two-sector transfer sequence, not arbitrary-size guest BIOS boot, full CD-ROM hardware accuracy, or Resident Evil 3 compatibility.


## CD-ROM DMA continuation and TOC-driven sector decoding — 2026-12-26

- [x] Confirm the single-request DMA3 continuation regression (`101e59c7`): one 1024-word transfer spans two sequential ReadN sectors, preserves the active channel across the first sector boundary, resumes at the next RAM address, and completes with the expected channel/master interrupt flags. Workflow `51928630870` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] Add TOC-driven sector-mode switching coverage (`5ccf32d4`): a CUE/BIN fixture places MODE1/2352 and MODE2/2352 tracks at consecutive absolute LBAs; the default TOC-selected source decodes each sector according to its owning track and exposes the expected second-track header/subheader metadata.
- [x] Workflow `51929217368` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Scope:** these tests validate bounded DMA3 continuation and track-aware sector decoding. They do not establish full CD-ROM controller accuracy or retail-game boot compatibility. The generated guest BIOS still has explicitly emitted root-directory sector requests and fixed-size payload read stages; arbitrary-length, PVD-driven guest directory streaming and nested guest path traversal remain open.


## CD-ROM TOC first-track position and invalid-track handling — 2026-12-26

- [x] Verify `GetTD` reports the first track's start position as BCD MSF (00:02:00 for the synthetic first-track fixture).
- [x] Verify a syntactically valid but absent track number is rejected with INT5 and the documented error response rather than being treated as a valid TOC entry.
- [x] Workflow `51930156830` (first-track position) passed Ubuntu/GCC and Ubuntu/Clang; the follow-up workflow `51930201215` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Scope:** these are deterministic TOC command regressions. They do not establish full CD-ROM command timing, complete TOC/session behavior, BIOS-mediated retail-disc boot, or game compatibility.


### 2026-12-26 — GTE OP and automatic disc data-track selection

- [x] Decode and execute the GTE `OP` command (`function 0x0C`) with CU2 gating. The implementation uses the diagonal rotation-matrix elements R11/R22/R33, computes the three signed IR cross-product components, applies SF scaling and LM-dependent IR saturation, writes MAC1–3/IR1–3, and updates the IR saturation FLAG bits. A deterministic interpreter regression checks positive and negative components. This is a bounded command implementation; it does not imply full GTE support or validate RTPS/MVMVA.
- [x] Add a disc-loader overload that selects the first readable data track from the TOC and a matching `PsxBootMachine` entry point, while preserving the explicit-track API. A synthetic TOC regression selects the second track when the first candidate has no readable data sector. The final workflow `51934270184` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC for the preceding automatic-track change.
- [ ] Continue replacing fixture-oriented guest BIOS boot sequences with dynamic PVD descriptor scanning, arbitrary root-directory extent loops, nested path traversal and EXE-size-driven CD-ROM/DMA3 streaming.


### 2026-12-26 — Mixed-mode CUE/BIN boot-source regression

- [x] Validate automatic data-track selection against a mixed-mode CUE/BIN image with a data track followed by an audio track stored in a separate BIN file. The data track has a two-sector pregap; the audio track begins in its own file. Both the explicit-track and TOC-driven automatic-track loader paths resolve the data track and load the synthetic PS-X EXE.
- [x] Workflow `51938046331` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.
- [x] The current R3000A/GTE regression batch, including the bounded MVMVA/GPL changes, passed workflow `51940069762` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Remaining Phase E work:** the guest BIOS test firmware still reads the PVD at fixed ISO LBA 16 and emits three explicit root-directory sector transactions. The next implementation target remains guest-side volume-descriptor scanning and a root-directory read loop driven by the PVD extent length, followed by general SYSTEM.CNF parsing, nested guest directory traversal and EXE-size-driven CD-ROM/DMA3 streaming. Host-side ISO discovery and loading must not be confused with a complete guest BIOS boot path.


### 2026-12-26 — GTE RTPS single-vertex transform

- [x] Decode the GTE RTPS command (function 0x01) with CU2 gating.
- [x] Implement the single-vertex rotation/translation stage, signed 44-bit MAC accumulation, SF/LM IR saturation, SZ FIFO, perspective reciprocal saturation, screen XY FIFO, MAC0 and IR0 depth-cue output.
- [x] Add an identity-matrix regression for V0=(100,200,1000), H=1000, checking MAC1–3, IR1–3, SZ3, SXY2/SXY2 alias, IR0 and FLAG.
- [x] Replace exact integer division with the documented 257-entry GTE UNR reciprocal-table formula and Newton-Raphson refinement; add a regression vector (H=1000, SZ3=501) that distinguishes the hardware approximation from exact division. The generated table formula is derived from the published table equation rather than copied as a literal 257-byte array.
- [x] Add RTPS IR3 saturation coverage: with LM=1, stored negative IR3 clamps to zero while FLAG.22 is evaluated with LM=0.
- [x] Decode and implement RTPT (function 0x30) by applying the RTPS transform to V0, V1 and V2, pushing three SXY/SZ results, retaining V2 in MAC/IR and computing depth cueing from V2. A triple-vertex FIFO regression covers the identity-matrix path.
- [ ] The color/lighting command families remain unimplemented. This is not full GTE support or Resident Evil 3 boot validation.


- [x] Add an RTPS near-plane boundary regression: with H=1000 and SZ3=500, the reciprocal is saturated and FLAG bit 17 plus the summary bit are asserted.
- [x] Add RTPS screen-coordinate saturation coverage for +32767 and -32768 projected inputs, verifying the asymmetric +1023/-1024 clamps and FLAG bits 14/13.
- [x] Add RTPS LM=1 coverage proving a negative transformed IR component clamps to zero and sets IR1 saturation plus the FLAG summary bit.
