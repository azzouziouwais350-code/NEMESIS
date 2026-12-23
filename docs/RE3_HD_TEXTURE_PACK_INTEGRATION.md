# Resident Evil 3 HD texture-pack integration design

Date: 2026-12-23
Status: design only; no pack assets or runtime replacement code are included.

## Goal

Allow NEMESIS to use the community Resident Evil 3: Nemesis HD texture pack as an optional presentation layer while the user supplies their own legally obtained game disc image. The original PS1 data and emulated 1 MiB VRAM remain authoritative for CPU/GPU behavior.

The reference pack is the GBAtemp thread:
https://gbatemp.net/threads/resident-evil-3-nemesis-duckstation-hd-textures.671314/

The thread links an archive named `REvil_3_HD_10023.rar`, reported by Google Drive as 3.3 GB. The post says DuckStation requires both Texture Replacement and VRAM Write Replacement. The post also warns that some backgrounds, fonts and effects remain unimproved and that some upscaled images contain line/square artifacts.

## Verified facts and unresolved items

[V] DuckStation's published texture-replacement documentation describes two distinct replacement paths:
- Texture-upload replacements, identified from uploaded texture data, palette data, source upload dimensions, sub-texture offset/dimensions and palette range.
- VRAM-write replacements, which replace a VRAM upload by matching its source data.

[V] DuckStation's texture-upload filename convention includes a pixel/index hash, optional palette hash, original upload size, sub-texture offset, expanded dimensions and palette range. Supported replacement image formats listed by DuckStation are PNG, JPEG and WebP.

[V] DuckStation documents that PS1 texture replacement has game-specific edge cases and is not universally compatible.

[V] Current NEMESIS source has a software `GpuVram` (1024x512 16-bit pixels) and a functional-subset `PsxGpu` command processor. The graphics module README is still a reservation for the GPU command processor, VRAM model and host renderer. There is not yet a production host-renderer texture replacement path.

[H] The archive likely contains DuckStation-named texture-upload and/or VRAM-write replacement images, but its internal file listing has not been inspected. Do not assume its exact directory layout, game serial, region, image count, or hash coverage.

[H] The forum post's title does not prove which Resident Evil 3 disc revisions are supported. NEMESIS must identify the user's disc serial/revision from the supplied image and report a clear pack compatibility result; do not silently apply a pack to a different revision.

## Legal and distribution boundary

- Do not add the original game executable, disc data, BIOS, or extracted game content to NEMESIS.
- Do not bundle the third-party HD pack in NEMESIS releases until its author/license explicitly permits redistribution and modification.
- The implementation may support a user-provided local pack or a separately installed pack. A future release can bundle the pack only after permission and provenance are verified.
- Keep pack loading opt-in and separate from the original disc image.

## Proposed architecture

### A. Disc identity and pack selection

1. Read the disc's existing TOC/track data and identify the game serial/revision using validated disc metadata.
2. Resolve a pack directory by exact serial/revision, not by fuzzy game-title matching.
3. Display one of: compatible, unsupported revision, pack missing, or malformed pack.
4. Never change emulated disc sectors or CPU-visible memory to make a texture pack fit.

### B. Read-only pack index

Add an asset-layer index which:
- Recursively enumerates supported image files without extracting or rewriting the archive at runtime.
- Parses DuckStation replacement filenames into typed keys.
- Rejects malformed dimensions, offsets, palette ranges, hash strings and unsupported extensions.
- Detects duplicate keys and reports deterministic diagnostics.
- Stores canonical relative paths only; never trusts archive-provided absolute paths or parent traversal.
- Uses bounded image dimensions, decoded byte budgets and cache budgets to avoid unbounded memory use.
- Loads images lazily and keeps decoded images in a bounded cache.

### C. Replacement matching

Implement two independent lookup paths:

1. **Texture-upload replacement**
   - Derive the PS1 source texture from VRAM using the texture page mode, CLUT, UV rectangle and original upload tracking.
   - Reproduce the exact documented hash inputs and byte ordering.
   - Match source hash, palette hash, upload geometry, sub-texture offset and palette range.
   - Preserve original CLUT/STP/semitransparency behavior where the replacement format requires it.
   - Do not assume an HD image can replace a texture if its source hash or palette does not match.

2. **VRAM-write replacement**
   - Track the relevant CPU-to-VRAM upload and VRAM-copy provenance.
   - Match the original upload content using the compatible hash algorithm.
   - Apply the replacement to the presentation-side texture representation only; preserve the guest-visible 16-bit VRAM contents and all CPU/GPU readback semantics.
   - Define behavior for partial overwrites and overlapping writes before enabling this path for the game.

### D. Renderer boundary

The replacement system must not be embedded in the PS1 command decoder as a shortcut. Keep three layers separate:
- Emulated PS1 VRAM and GP0/GP1 behavior.
- Replacement metadata, hashing, pack index and image cache.
- Host renderer that samples replacement images when drawing a matching texture.

The software GPU remains the correctness oracle for VRAM state. A host renderer may use replacement images without changing the emulated VRAM bytes.

### E. Configuration and fallback

- HD replacement disabled by default until the renderer path is validated.
- Per-game setting: enabled/disabled.
- Missing or invalid replacement falls back to original PS1 texture.
- Cache budget configurable and conservative by default, especially for integrated/mobile GPUs.
- Log replacement hit/miss counts and reasons without logging every draw call.
- Pack errors must never prevent the original game from booting.

## Implementation sequence

1. **Pack inspection**: obtain an archive file listing and metadata (relative paths, file sizes, image dimensions, extension counts, serial folder names). Do not commit any images.
2. **Format parser**: unit-test filename parsing and key canonicalization using synthetic names.
3. **Hash compatibility**: implement the exact documented hash only after validating byte order and hash width against known DuckStation test vectors or a controlled dump.
4. **VRAM provenance**: add tracking for uploads, copies, partial overwrites and CLUT dependencies; do not replace data yet.
5. **Image decoder/cache**: bounded PNG/JPEG/WebP decoding and resource lifetime tests.
6. **Renderer integration**: add replacement sampling to the host renderer, leaving emulated VRAM untouched.
7. **Game qualification**: test title screen, menus, characters, backgrounds, effects, palette changes, save/load, and scenes with partial VRAM updates against the exact supported disc revision.
8. **Performance and regression**: measure CPU hash cost, image decode stalls, GPU memory, cache eviction and frame pacing on Linux and Windows.

## Required tests

- Filename parser accepts documented indexed/paletted and direct-texture forms and rejects malformed values.
- Hash keys are deterministic across GCC, Clang and MSVC.
- Palette changes invalidate only the relevant palette-dependent lookup.
- VRAM upload and copy operations retain correct emulated pixel data.
- Partial writes invalidate or update affected replacement provenance.
- Missing/corrupt images fall back to original VRAM data.
- Duplicate filenames produce stable diagnostics.
- Oversized dimensions and cache pressure cannot cause unbounded allocations.
- Save states preserve guest-visible VRAM behavior independently of replacement cache state.
- Headless/CI tests cover parser, hashing and tracking without requiring a GPU.

## Current decision

[R] Build a DuckStation-compatible *loader and renderer integration*, not a converter that rewrites the user's disc image. Keep the pack external until redistribution permission is established. The exact pack serial/revision and internal archive structure remain unknown, so no hard-coded compatibility claim is made.

## References

1. GBAtemp pack thread:
   https://gbatemp.net/threads/resident-evil-3-nemesis-duckstation-hd-textures.671314/
2. DuckStation Texture Replacement documentation:
   https://github.com/stenzek/duckstation/wiki/Texture-Replacement
3. DuckStation GPU texture-cache implementation (reference for matching semantics; do not copy code):
   https://github.com/stenzek/duckstation/blob/master/src/core/gpu_hw_texture_cache.cpp
