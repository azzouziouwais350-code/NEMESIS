# MDEC Pipeline Audit

Status: **The software MDEC block-to-output pipeline is integrated for 4/8-bit monochrome and 15/24-bit RGB, including DMA0 input, six-block macroblock reconstruction, bounded output staging and DMA1 output. IDCT/YUV precision, command timing and FIFO/DREQ behavior remain provisional and are not hardware-validated.**

## Verified implementation

- CPU-visible MDEC0 data and MDEC1 control/status register mapping through `PsxBus`.
- MDEC(1), MDEC(2) and MDEC(3) command parameter counts.
- MDEC(2) storage for 64-byte luma and optional 64-byte chroma quantization tables.
- MDEC(3) storage for 64 signed 16-bit scale coefficients.
- Bounded input FIFO containing little-endian 16-bit MDEC(1) halfwords.
- Bounded output FIFO with a producer API and DMA1 drain path. The MDEC(1) processing path now decodes monochrome 8-bit blocks and colored six-block macroblocks, converts them to samples, packs 4/8/15/24-bit words, and incrementally feeds the output FIFO. A bounded 192-word staging buffer preserves the remainder when the 32-word FIFO applies backpressure.
- DMA0 input endpoint checks capacity before accepting packed words; request-mode DREQ follows available input capacity.
- `MdecRleDecoder` expands one 8×8 coefficient block, handles signed 10-bit DC/AC values, run lengths, EOB, qscale-zero linear ordering, quantization, signed 11-bit saturation and zig-zag placement.
- `MdecController::decode_next_block()` passes buffered halfwords and the selected quantization table to the RLE decoder, then consumes only the halfwords reported as consumed. Colored block status/quantization selection follows the documented input sequence Cr (status 4), Cb (status 5), Y1..Y4 (status 0..3); monochrome remains at block 4. Regression vectors distinguish chroma and luma quantization tables and verify all six status transitions.
- `MdecIdct` implements the documented two-pass matrix structure using the MDEC(3) table's signed upper 13 bits, 64-bit accumulators, and the published provisional `(sum + 0x0FFF) / 0x2000` rounding. `MdecController::decode_next_block_samples()` connects the RLE/dequantization stage to this transform.
- `MdecColorConverter` implements the documented YUV-to-RGB equations with explicit Q16 coefficients and signed/unsigned output handling, plus monochrome signed-9-bit wrapping and signed-8-bit saturation. The source documents the decimal matrix but says the hardware's exact fixed-point precision is unknown; this implementation is therefore provisional, not bit-exact.
- `MdecMacroblockAssembler` assembles Cr/Cb plus Y1..Y4 into a row-major 16×16 RGB pixel array, reusing each chroma sample for its corresponding 2×2 luma pixels. It also converts one monochrome 8×8 block to signed/unsigned 8-bit samples.
- `MdecOutputPacker` packs RGB pixels into the documented PS1 15-bit channel layout with optional bit 15, rounds 8-bit RGB components to 5-bit channels before clamping, emits RGB24 bytes in component order, preserves monochrome 8-bit samples, and packs eight monochrome 4-bit pixels per word using high-nibble reduction and low-nibble-first ordering. The rounding and 4-bit nibble order are cross-checked against an established emulator implementation; physical-hardware equivalence remains unverified.
- `MdecController::service_decode_pipeline()` now consumes complete RLE blocks as input arrives, stores Cr/Cb/Y1..Y4 in sequence, assembles each colored macroblock, and stages packed output words. The 192-word staging array feeds the 32-word output FIFO incrementally; reads pump more staged words, so DMA1 can drain large RGB24 macroblocks without dropping output. Monochrome 4-bit and 8-bit blocks use the same staged-FIFO path, with 8 and 16 output words respectively.
- Deterministic IDCT tests cover zero, DC-only, sparse positive and negative impulse responses, and a mixed two-coefficient vector. These validate the implemented arithmetic path, not physical-console equivalence.
- Color conversion tests cover neutral chroma, signed/unsigned output, red/blue clipping, monochrome 9-bit wrap and signed-byte saturation.
- Macroblock tests cover Y1..Y4 quadrant placement, 2×2 chroma reuse and monochrome sample conversion.
- Output-packing tests cover 15-bit R/G/B lanes, optional bit 15, RGB555 rounding/clamping, RGB24 byte order, monochrome 8-bit passthrough and 4-bit high-nibble/low-first word packing.
- Full bus integration test programs MDEC(2)/(3), transfers twelve compressed blocks through DMA0, and verifies two 192-word RGB24 macroblocks are streamed through the 32-word output FIFO and DMA1 into guest RAM. The transfer is deliberately split into 32-word and 352-word DMA1 requests to verify FIFO refill, DREQ1 staying asserted during backpressure, resume, second-macroblock boundary, DMA completion and final FIFO empty/DREQ1 clear states.
- End-to-end controller tests load quantization and scale tables, feed six RLE blocks, validate RGB24 output and drain all 192 words through the bounded FIFO. Bus-level DMA0→MDEC→DMA1 tests cover RGB24 across two macroblocks, RGB15 across 128 words, and monochrome 4-bit/8-bit output, checking RAM contents, FIFO empty state and DMA completion.
- Regression tests cover decoder edge cases, the controller-to-decoder FIFO path, colored block order, IDCT zero/DC/positive-impulse/negative-impulse/mixed-coefficient vectors, color conversion boundaries, input DREQ0 deassertion at full FIFO capacity followed by reassertion after one block is consumed, and DMA0 request-mode pause/resume against the real MDEC input endpoint.

## Explicitly incomplete

1. **IDCT fidelity:** the provisional two-pass matrix transform is present, and deterministic zero/DC/positive-impulse/negative-impulse/mixed-coefficient vectors now exercise its software arithmetic. The reference explicitly describes its rounding as approximate; overflow/saturation vectors and comparison against hardware or a trusted emulator remain open. Do not claim pixel-exact output.
2. **Macroblock sequencing:** the command pipeline now decodes and assembles six blocks in Cr/Cb/Y1..Y4 order. The pipeline is still a functional block-level model, not a cycle-accurate MDEC state machine.
3. **Macroblock color reconstruction:** six-block assembly, 2×2 chroma reuse, 16×16 pixel rasterization and monochrome conversion are integrated into MDEC(1) output generation. Exact color precision remains provisional and requires hardware/reference vectors.
4. **Output production:** the command pipeline streams packed 4-bit/8-bit monochrome, 15-bit RGB and 24-bit RGB words through a staging buffer into the output FIFO. RGB24 has a two-macroblock DMA1-to-RAM integration test split across two DMA1 requests to exercise refill/resume; RGB15 and 4-bit/8-bit monochrome have direct DMA1 end-to-end coverage. Four-bit nibble order and byte/word order are emulator-cross-checked, not hardware-verified.
5. **Command/FIFO timing:** command busy/count behavior is simplified. In particular, accepted input words and buffered-but-not-yet-decoded halfwords are not yet modeled as a hardware-accurate processing pipeline.
6. **Backpressure and IRQ behavior:** software tests now cover input DREQ0 deassertion at full FIFO capacity and reassertion after a decoded block frees space, DMA0 request-mode pause/resume against the real MDEC endpoint, and staged-output refill across two DMA1 requests with DREQ1 asserted/cleared states. Exact hardware FIFO thresholds, DREQ transition timing and any MDEC interrupt behavior still need independent validation.

## Acceptance criteria for the next MDEC milestone

- Extend IDCT vectors with overflow/saturation boundaries and compare the provisional arithmetic against hardware captures or a trusted emulator; refine rounding only when supported by evidence.
- Keep the two-macroblock RGB24 split-request DMA1 test, RGB15 DMA1 integration test, 4-bit/8-bit monochrome DMA1-to-RAM tests, direct input DREQ0 capacity/resume test and full DMA0 request-mode starvation/resume integration test green; validate the same thresholds and transitions against hardware traces.
- Validate 4-bit monochrome nibble order and byte/word order for all output depths against hardware or trusted reference traces; current emulator cross-checks are not hardware proof.
- Compare output words for all four depths against independent hardware captures or trusted reference traces, including color-channel and byte-order boundaries.
- Keep command BUSY, word count and DREQ state coherent while data is buffered, decoded and emitted.
- Run the full CI matrix before marking any stage complete.

## Reference material

- PSX-SPX MDEC register, command, RLE and output-format documentation: https://psx-spx.consoledev.net/macroblockdecodermdec/
- The implementation must distinguish documented behavior from inferred fixed-point details; uncertain rounding or timing must remain explicitly provisional until supported by independent vectors or hardware traces.

No claim of a complete or cycle-accurate MDEC implementation is made.


## IDCT signed-rounding ambiguity (audit finding)

The current `MdecIdct::transform()` computes each pass as:

```cpp
(sum + 0x0FFF) / 0x2000
```

In C++, signed integer division truncates toward zero. A signed arithmetic right shift instead rounds negative non-integral values toward negative infinity. These operations can differ by one output unit when the biased accumulator is negative; for example, `-4097 / 8192` evaluates to zero with C++ division, while floor division yields -1.

PSX-SPX describes the corresponding fixed-point operation as `(sum + 0x0FFF) / 0x2000`, but labels the algorithm approximate ("or so?") and explicitly says the hardware results are not fully explained. The available description does not establish whether the intended negative-value behavior is truncation toward zero, arithmetic shift, or another internal rounding rule. DuckStation's newer IDCT uses a different matrix scaling and rounding path, so it is a useful independent software comparison but not a hardware oracle.

**Decision:** do not change production rounding based on inference alone. Keep the existing implementation provisional, add negative-boundary vectors only when their expected behavior is explicitly labelled as software-contract characterization, and require a hardware capture or a trusted independently measured reference before selecting a hardware-fidelity rule. Do not mark IDCT precision complete.

Evidence:
- PSX-SPX MDEC IDCT description: https://psx-spx.consoledev.net/macroblockdecodermdec/
- DuckStation MDEC implementation (independent emulator implementation, not hardware evidence): https://github.com/stenzek/duckstation/blob/master/src/core/mdec.cpp

## CI verification — 2026-12-22

[V] The current branch head containing this audit update passed GitHub Actions workflow `51180434963` on Ubuntu/GCC, Ubuntu/Clang, and Windows/MSVC. Each environment completed configure, build, and tests, followed by a separate production configuration with tests disabled and a successful production build. This validates compilation and the repository's software regression suite for that commit; it does not resolve the IDCT signed-rounding ambiguity or establish physical MDEC hardware equivalence.
