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
- [ ] Complete GPU command processing and VRAM behavior.
- [x] Initial PS1 GPU VRAM/GP0 subset: fill, VRAM copy, CPU↔VRAM transfer, IRQ1 and GP1(00h-08h).
- [x] First flat opaque untextured triangle/quad rasterizer with E3/E4 clipping, E5 offsets and E6 mask handling (coverage convention still approximate).
- [x] Flat opaque untextured variable-size and fixed 1x1/8x8/16x16 rectangles with clipping and E6 mask handling.
- [x] Opaque flat line and polyline primitives with signed 16-bit coordinates, clipping, offsets and E6 mask handling (coverage approximation).
- [x] Opaque untextured Gouraud triangles and quadrilaterals with integer RGB interpolation (precision/coverage approximation).
- [x] GP0(E1h) ordered 4x4 dithering for Gouraud polygons and opaque lines.
- [x] Opaque single Gouraud line with RGB888 endpoint interpolation.
- [x] Opaque Gouraud polylines with per-vertex RGB888 interpolation, shared-vertex continuity and bounded packet state (coverage approximation).
- [x] PS1 texture sampling for 4-bit/8-bit CLUT-indexed and 15-bit direct-color texels, including GP0(E2h) texture-window U/V masking.
- [x] Opaque textured rectangles GP0(64h/6Ch/74h/7Ch) with E1 texture-page selection, UV/CLUT lookup, RGB modulation, clipping and E6 mask handling (nearest-neighbor approximation).
- [x] Opaque flat-textured triangles GP0(24h/26h) and quads GP0(2Ch/2Eh), with affine UV interpolation, CLUT/TPAGE decoding, raw/modulated texture modes and E6 mask handling (raster coverage and interpolation remain approximate).
- [x] Four RGB555 semitransparency blend equations (average, saturated add, background-minus-foreground, add-quarter) integrated into correctly encoded flat untextured triangles/quads, rectangles, lines/polylines and Gouraud polygons/lines; primitive coverage and hardware conformance remain unverified.
- [x] Textured primitive semitransparency for flat textured polygons/rectangles, gated by source texel STP; raw/modulated texture paths and E6 mask handling retained (hardware conformance remains unverified).
- [x] Gouraud-textured triangles (GP0(34h-37h)) and quads (GP0(3Ch-3Fh)) with per-vertex RGB modulation, UV/CLUT/TPAGE interpolation, raw-texture bypass and STP-gated semitransparency (affine interpolation and raster coverage remain approximate).
- [x] GP1(10h-1Fh) GPU internal-register queries through a persistent GPUREAD latch: texture window, drawing-area bounds, drawing offset, v2 GPU version and reserved-index latch preservation.
- [x] Initial three-channel PS1 timer register model: 16-bit counters/targets, target reset, target/overflow flags, IRQ4-IRQ6 requests, system/dot/HBlank/system-div8 clock pulse inputs and bus mapping. Synchronization modes and video-derived clock generation remain deferred.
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
