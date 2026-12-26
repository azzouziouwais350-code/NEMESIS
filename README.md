# NEMESIS

**Native reimplementation and recompilation research project for Resident Evil 3: Nemesis (original PlayStation release).**

> This repository contains project code and documentation only. It does not include the original game, game executable, disc image, copyrighted assets, or extracted proprietary data. Users are responsible for obtaining and using any game copy lawfully.

## Project goals

NEMESIS investigates a native implementation of the original PlayStation release. Desktop platforms are the initial development target; mobile platforms may be considered later.

The goal is not to wrap an emulator. The project aims to reconstruct the required runtime systems and translate supported MIPS code into host-native code where technically and legally appropriate.

## Platform targets

The initial desktop targets are **Linux and Windows**:

- **Linux:** Ubuntu is the primary reference distribution; other mainstream Linux distributions are intended where their toolchains and system dependencies are compatible. GCC and Clang are covered by the main CI matrix.
- **Windows:** MSVC is covered by the main CI matrix.
- **macOS:** support is postponed to a later stage. macOS is not part of the current required CI gate; its platform work and AppleClang validation will be reintroduced when macOS support is scheduled.

Platform-neutral interfaces should remain portable. Deferring macOS validation is a prioritization decision, not a decision to make the architecture Linux/Windows-only.

## Planned architecture

| Component | Responsibility |
| --- | --- |
| `recompiler/` | MIPS analysis, translation and generated host code |
| `engine/` | Runtime, memory model and game-facing systems |
| `disc/` | Disc-image access, tracks and filesystem abstraction |
| `graphics/` | PlayStation GPU command processing and host renderer |
| `audio/` | SPU, XA and CD-audio pipeline |
| `input/` | Controller and keyboard input |
| `assets/` | Resource identification and optional replacement-asset pipeline |
| `platform/` | OS, filesystem, timing and platform services |
| `launcher/` | Application entry point and configuration |
| `tests/` | Unit, integration and compatibility tests |
| `tools/` | Development and validation utilities |
| `third_party/` | External dependencies with their original notices and licenses |

This is a planned architecture, not a claim that every subsystem is implemented.

## Development principles

- Keep original game data separate from source code and generated build output.
- Never commit disc images, executables, extracted proprietary assets, or personal save data.
- Preserve third-party license files, copyright notices and provenance.
- Prefer reproducible builds and automated tests.
- Record platform compatibility only after it has been tested.
- Clearly distinguish verified behavior, recommendations and hypotheses.

## Current status

The project has progressed beyond initial repository setup. The current engineering work is focused on the PlayStation CPU/runtime foundations, including MIPS R3000A execution support, shared-clock timing, bus arbitration, DMA behavior, write-buffer ordering, and deferred-load lifecycle infrastructure.

Phase D (shared-clock timing and bounded differential regression work) is complete on the active development branch within the explicitly documented regression scope. Linux GCC, Linux Clang and Windows MSVC build-and-test jobs passed for the final Phase D code state. This is not a claim of exhaustive physical-console equivalence; remaining hardware-characterization limits are recorded under `docs/`.

Phase E has progressed from coordinator tests to a production RAM/scratchpad deferred-load path in the bus-backed interpreter. The interpreter captures a load once, returns `StepResult::waiting` when the live DMA controller denies a main-RAM grant, and resumes the same instruction on the next call without refetching. W-buffer read ordering, the delayed-load pipeline, branch-delay metadata, and shared-clock accounting are retained; instruction/base cycles are charged once at retirement, while each denied grant advances one wait cycle. The MMIO/BIOS/expansion path remains synchronous, and isolated instruction-cache accesses bypass this deferred path.

Live-interpreter differential tests now exercise all seven implemented load opcodes (`LB/LBU/LH/LHU/LW/LWL/LWR`) against both main RAM and scratchpad, comparing the synchronous reference's architectural state and timer progression, including prior delayed loads and a branch-delay-slot case. The corrected full two-region matrix, including `LWR` on main RAM as well as scratchpad, is implemented in commit `1d6547c1a6a8126b960bbce28e654c938f256adc` and passed workflow `51171039050` on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. Each job completed Build, Test, and the tests-disabled production configure/build. The subsequent comment-only clarification is commit `68da19956622b5837e3a6ce8dc4c2c415cfa76f5`. Production regressions also cover DMA6 OTC suspension/resumption, W-buffer FIFO read ordering and KSEG1 full-drain behavior, Timer 0 IRQ synchronization during a live wait, interrupt acceptance after the suspended load retires, and a DMA4/SPU retirement-conflict recovery: after a successful sample, a deliberately changed CPU snapshot produces `StepResult::continuation_conflict`; restoring the captured PC allows retirement to complete without re-sampling. Pre-sample failures are cancelled only while the transaction remains coherent and unsampled, then surface as a data-bus exception. Sampled failures are never silently cancelled or replayed. The sampled retirement-conflict recovery commit `dd39f353a30eb310184f0a83e49cf2b6ca5cd7bd` passed workflow `51161997407` on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. The subsequent production fault-injection regression adds a deterministic `PsxBus` RAM-read failure seam and injects one failure at the actual 32-bit RAM sample of a DMA4/SPU-stalled `LW` in a branch delay slot. It verifies safe cancellation before sampling, a `data_bus_error` exception with the branch EPC and `Cause.BD`, unchanged destination/load-delay state, an idle transaction afterward, and no extra DMA-wait cycle after the failed sample; the load's normal instruction-cycle budget is still charged exactly once when the data-bus exception is staged. The cycle-accounting regression passed workflow `51172289190` on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC, including Build, Test, and tests-disabled production builds. A follow-up ordering fix charges the retained instruction-cycle budget before entering the data-bus exception; commit `9e1728a83e2491e3b56d610440ec7a65cc710c56` passed workflow `51173159474` on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC, including Build, Test, and tests-disabled production builds. The production fault-injection regression also arms Timer 0 target IRQ during the DMA4/SPU wait and verifies that the interrupt remains pending and COP0 Cause.IP2 remains asserted when the DBE is staged; commit `4c34f39c1dab2175191b48da4e62e823137c46c5` passed workflow `51173290435` on the same three configurations, including production builds. These are bounded software regressions, not physical-console timing proof. Commit `0023b1d1e05a32eb874b9110cce74a057e86bff4` passed workflow `51166853514`: Build and Test succeeded on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. The injector is available only when `NEMESIS_BUILD_TESTS` and `BUILD_TESTING` are enabled: CMake defines `NEMESIS_ENABLE_TEST_HOOKS` for the test build, and the callback fields, setter, helper, and read-path checks are excluded entirely from production builds. CI workflow `51168664633` passed Build, Test, and a separate `NEMESIS_BUILD_TESTS=OFF` production configure/build on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. This validates the software regression matrix, not physical-console equivalence or every hardware failure mode. Phase E remains in progress; broader hardware characterization and further error-boundary review remain. No complete native port or playable build is currently claimed.

The DMA arbitration regression suite also includes a live DMA2 linked-list / DMA6 OTC overlap in both DPCR priority orders, with clock-by-clock comparison against an independently replayed bus. A proposed fixed-cycle DMA4/SPU plus DMA6/OTC coincidence fixture was removed because its register-access timing did not prove simultaneous eligibility; no production arbitration behavior was changed for that experiment. The cleanup commit `45d444e86d320889375ded9dbe7aad702d0df75b` passed workflow `51177897900` on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC, including tests-disabled production builds. This validates the current software regression suite, not a physical-console proof of all channel pairings.

The graphics/timing foundation also now contains a region-aware rational CPU-to-video clock bridge, GP1-derived dot-clock conversion, and a shared integer CPU/GPU timestamp model with exact dot-edge enumeration. These components preserve fractional phase and deterministic event ordering, but they do **not** yet generate calibrated HBlank/VBlank edges, raster scanlines, interlace field progression, GPU IRQ0, or a hardware-qualified reset phase. The timer/video audit records these boundaries explicitly; no cycle-accurate raster or playable-game claim follows from this work.

The required desktop CI matrix currently validates Ubuntu with GCC and Clang, and Windows with MSVC. macOS validation is deferred.

## Boot diagnostic launcher

The `nemesis_boot` executable is a command-line integration harness for the current BIOS/disc boot foundations. It is not yet a graphical game launcher and does not imply that the game is playable.

Build it with the normal CMake configuration:

```sh
cmake -S . -B build -DNEMESIS_BUILD_TESTS=ON
cmake --build build --target nemesis_boot
```

Run the user-supplied BIOS path:

```sh
./build/nemesis_boot --bios /path/to/ps1-bios.bin --disc /path/to/game.cue --steps 100000
```

Or exercise the development ISO 9660 / SYSTEM.CNF / PS-X EXE direct-handoff path without BIOS execution:

```sh
./build/nemesis_boot --direct-exe --disc /path/to/game.cue --track 1 --steps 100000
```

The BIOS must be exactly 512 KiB. Direct-EXE mode defaults to data track 1; pass `--track N` to select another data track when a CUE image has a different track layout. This option is only used by direct-EXE mode. The direct-EXE mode deliberately bypasses BIOS execution; it is a development diagnostic, not equivalent to a retail boot. The launcher reports the guest PC and stops on unsupported execution results. No BIOS, disc image, executable or copyrighted game asset is bundled.

## Licensing

Original NEMESIS project contributions are licensed under the [PolyForm Noncommercial License 1.0.0](LICENSE).

This license does not relicense third-party dependencies or grant rights to the original game, its code, trademarks, disc images, music, or other copyrighted content. Each dependency retains its own license and notices. No original game content is distributed by this repository.

## Disclaimer

NEMESIS is an independent fan research project and is not affiliated with, endorsed by, or sponsored by Capcom. All third-party names and marks belong to their respective owners.
