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

Live-interpreter tests cover all seven implemented load opcodes against the synchronous reference, including scratchpad aliasing, a prior delayed load, and a branch-delay-slot case. Production regressions also cover DMA6 OTC suspension/resumption, W-buffer FIFO read ordering and KSEG1 full-drain behavior, Timer 0 IRQ synchronization during a live wait, interrupt acceptance after the suspended load retires, and a DMA4/SPU retirement-conflict recovery: after a successful sample, a deliberately changed CPU snapshot produces `StepResult::continuation_conflict`; restoring the captured PC allows retirement to complete without re-sampling. Pre-sample failures are cancelled only while the transaction remains coherent and unsampled, then surface as a data-bus exception. Sampled failures are never silently cancelled or replayed. The sampled retirement-conflict recovery commit `dd39f353a30eb310184f0a83e49cf2b6ca5cd7bd` passed workflow `51161997407` on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. The subsequent production fault-injection regression adds a deterministic `PsxBus` RAM-read failure seam and injects one failure at the actual 32-bit RAM sample of a DMA4/SPU-stalled `LW` in a branch delay slot. It verifies safe cancellation before sampling, a `data_bus_error` exception with the branch EPC and `Cause.BD`, unchanged destination/load-delay state, an idle transaction afterward, and no extra scheduler cycle on failure. Commit `0023b1d1e05a32eb874b9110cce74a057e86bff4` passed workflow `51166853514`: Build and Test succeeded on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. The injector is available only when `NEMESIS_BUILD_TESTS` and `BUILD_TESTING` are enabled: CMake defines `NEMESIS_ENABLE_TEST_HOOKS` for the test build, and the callback fields, setter, helper, and read-path checks are excluded entirely from production builds. CI workflow `51168664633` passed Build, Test, and a separate `NEMESIS_BUILD_TESTS=OFF` production configure/build on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. This validates the software regression matrix, not physical-console equivalence or every hardware failure mode. Phase E remains in progress; broader hardware characterization and further error-boundary review remain. No complete native port or playable build is currently claimed.

The required desktop CI matrix currently validates Ubuntu with GCC and Clang, and Windows with MSVC. macOS validation is deferred.

## Licensing

Original NEMESIS project contributions are licensed under the [PolyForm Noncommercial License 1.0.0](LICENSE).

This license does not relicense third-party dependencies or grant rights to the original game, its code, trademarks, disc images, music, or other copyrighted content. Each dependency retains its own license and notices. No original game content is distributed by this repository.

## Disclaimer

NEMESIS is an independent fan research project and is not affiliated with, endorsed by, or sponsored by Capcom. All third-party names and marks belong to their respective owners.

A bus-backed delay-slot regression exercises an unmapped address through the synchronous fallback and verifies data-bus exception metadata. Separately, a production deferred-load regression injects a one-shot failure at the actual RAM sample after a DMA4/SPU wait and verifies safe pre-sample cancellation, branch EPC/`Cause.BD`, unchanged load state, and exact cycle accounting. The test hook is now compile-time excluded from production builds. The latest CI workflow `51168664633` validates both test-enabled and tests-disabled production builds on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC.
