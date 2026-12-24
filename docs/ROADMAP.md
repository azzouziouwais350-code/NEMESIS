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
- [ ] Reconcile CPU load timing and write-buffer retirement with hardware measurements. Timed CPU SB/SH/SW/SWL/SWR queueing, dependent-read retirement, KSEG1 drains, full-queue retirement and CPU-issued DMA CHCR/DPCR ordering are implemented; live DMA-grant coupling, reset/exception edge cases and timing calibration remain open. See `docs/WRITE_QUEUE_INTEGRATION_AUDIT.md`.
- [x] Add an explicit CPU-owned store-continuation lifecycle (`captured → validated → payload_staged → enqueued → retired`) that retains the decoded store operation and captured GPR/effective-address snapshot. Payload staging derives SB/SH/SW/SWL/SWR lane masks and shifted values from that snapshot, rejects misaligned SH/SW before publication, and tests exactly-once transitions, cancellation boundaries and reset. W-buffer entries receive stable 64-bit identities; `publish_cpu_store_continuation` atomically attempts publication with that identity and leaves a full-queue continuation in `payload_staged` for retry. `release_cpu_store_continuation_after_enqueue` now frees the single instruction-continuation slot immediately after publication; tests publish a second store before the first retires and prove older FIFO retirement cannot acknowledge the newer continuation. This remains a lifecycle/publication foundation; live interpreter suspension/resumption is still open. See `engine/include/nemesis/mips/cpu_store_continuation.hpp`, `engine/include/nemesis/mips/write_queue.hpp` and `docs/CPU_STORE_CONTINUATION_DESIGN.md`.
- [ ] Integrate guest-store continuation into the live interpreter: current full-queue stores still retire synchronously inside `CpuBusMemory::enqueue_store()`, and `step_instruction(CpuState&, PsxBus&)` resumes only internal-memory loads before fetching. The prerequisite store lifecycle is now in place: SB/SH/SW/SWL/SWR payloads are staged from captured instruction/GPR state, publication records a stable W-buffer entry ID, and the instruction-continuation slot is released immediately after enqueue so later guest stores are not blocked by older queued entries. Remaining work is to introduce a dedicated pre-enqueue wait/resume driver, return `StepResult::waiting` without refetch or architectural retirement, and preserve exception, delay-slot, pending-load, DCIC-discard, cache-isolation and reset semantics. See `docs/CPU_STORE_CONTINUATION_DESIGN.md` and `docs/WRITE_QUEUE_INTEGRATION_AUDIT.md`.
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
- [x] Add `load_psx_exe_from_disc()`: select a data track through `CdromSectorSource`, map ISO-relative LBAs from the track's INDEX 01 start, discover/read the `SYSTEM.CNF` BOOT target and pass the extracted PS-X EXE to the existing `PsxBus` loader. A synthetic source fixture verifies CPU entry/GP initialization, execution of the loaded program, missing-track rejection and undersized-buffer handling. This is a direct development handoff and explicitly bypasses BIOS firmware; it is not BIOS boot. GCC, Clang and MSVC passed workflow 51621755611.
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
- [ ] Complete the full store-continuation matrix: delay-slot stores under full-queue contention, all five store opcodes under suspension, pending-load interactions, DCIC discard, cache isolation, reset and exception edge cases; validate retirement timing against hardware.
- [x] Extend the synthetic BIOS guest beyond the PVD smoke test: it now requests the root-directory and SYSTEM.CNF sectors, reads both sectors of a multi-sector EXE through guest-programmed CD-ROM DMA3, performs a guest-side EXE setup/payload copy and jump, then executes the payload to a deterministic RAM completion marker. The synthetic program uses fixture-known LBAs and a deliberately narrow guest-side loader; it is not a retail BIOS or a general ISO9660/SYSTEM.CNF parser.
- [ ] Phase E firmware-driven boot remains open: replace fixture-known LBAs with guest-side ISO9660 descriptor/directory/SYSTEM.CNF BOOT-path discovery, then validate the same flow with a user-supplied retail BIOS and a legally supplied game image. Host-side load_psx_exe_from_disc() remains a development handoff, not proof of retail BIOS boot.
