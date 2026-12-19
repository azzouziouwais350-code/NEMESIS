# NEMESIS Roadmap

This roadmap is a sequence of validation gates, not a claim that work is complete.

## Gate 0 — Repository and build foundation
- [x] Establish repository documentation and licensing baseline.
- [x] Add a minimal CMake/C++20 build and smoke test.
- [ ] Run builds on Linux, Windows and macOS CI.
- [ ] Record compiler versions and test results.

## Gate 1 — Executable and disc inspection
- [ ] Verify the PS-X EXE header parser against known samples.
- [ ] Implement safe executable loading and bounds validation.
- [ ] Define a disc abstraction for tracks, sectors and data modes.
- [ ] Add regression fixtures that contain no copyrighted game data.

## Gate 2 — MIPS analysis and translation
- [ ] Specify the exact guest CPU model and instruction semantics.
- [ ] Validate decoder coverage against R3000A/MIPS-I behavior.
- [ ] Implement control-flow and delay-slot analysis.
- [ ] Define runtime helpers for exceptions and memory-mapped I/O.
- [ ] Compare translated execution against a trusted reference.

## Gate 3 — Runtime and hardware systems
- [ ] Guest memory map and bus behavior.
- [ ] Interrupt controller, timers and DMA.
- [ ] GPU command processing and VRAM behavior.
- [ ] SPU, XA and CD-audio behavior.
- [ ] Controller and memory-card interfaces.

## Gate 4 — Game boot and compatibility
- [ ] Boot to a reproducible milestone.
- [ ] Validate scenes, video, audio and input independently.
- [ ] Add regression tests for every fixed issue.
- [ ] Publish a compatibility report with known limitations.

## Gate 5 — Platform expansion
- [ ] Desktop renderer and input backends.
- [ ] Android feasibility and ABI validation.
- [ ] iOS feasibility, signing and execution-model validation.
- [ ] Performance profiling and optimization.

## Release rule
A milestone is complete only when acceptance criteria, test evidence and known limitations are recorded.
