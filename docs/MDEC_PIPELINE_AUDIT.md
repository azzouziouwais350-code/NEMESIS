# MDEC Pipeline Audit

Status: **RLE block expansion/dequantization and a provisional two-pass matrix IDCT are implemented. The image reconstruction pipeline is incomplete; IDCT rounding is not yet hardware-validated.**

## Verified implementation

- CPU-visible MDEC0 data and MDEC1 control/status register mapping through `PsxBus`.
- MDEC(1), MDEC(2) and MDEC(3) command parameter counts.
- MDEC(2) storage for 64-byte luma and optional 64-byte chroma quantization tables.
- MDEC(3) storage for 64 signed 16-bit scale coefficients.
- Bounded input FIFO containing little-endian 16-bit MDEC(1) halfwords.
- Bounded output FIFO with a producer API and DMA1 drain path. The MDEC(1) processing path now decodes monochrome 8-bit blocks and colored six-block macroblocks, converts them to samples, packs 8/15/24-bit words, and incrementally feeds the output FIFO. A bounded 192-word staging buffer preserves the remainder when the 32-word FIFO applies backpressure.
- DMA0 input endpoint checks capacity before accepting packed words; request-mode DREQ follows available input capacity.
- `MdecRleDecoder` expands one 8×8 coefficient block, handles signed 10-bit DC/AC values, run lengths, EOB, qscale-zero linear ordering, quantization, signed 11-bit saturation and zig-zag placement.
- `MdecController::decode_next_block()` passes buffered halfwords and the selected quantization table to the RLE decoder, then consumes only the halfwords reported as consumed. Colored block status/quantization selection follows the documented input sequence Cr (status 4), Cb (status 5), Y1..Y4 (status 0..3); monochrome remains at block 4. Regression vectors distinguish chroma and luma quantization tables and verify all six status transitions.
- `MdecIdct` implements the documented two-pass matrix structure using the MDEC(3) table's signed upper 13 bits, 64-bit accumulators, and the published provisional `(sum + 0x0FFF) / 0x2000` rounding. `MdecController::decode_next_block_samples()` connects the RLE/dequantization stage to this transform.
- `MdecColorConverter` implements the documented YUV-to-RGB equations with explicit Q16 coefficients and signed/unsigned output handling, plus monochrome signed-9-bit wrapping and signed-8-bit saturation. The source documents the decimal matrix but says the hardware's exact fixed-point precision is unknown; this implementation is therefore provisional, not bit-exact.
- `MdecMacroblockAssembler` assembles Cr/Cb plus Y1..Y4 into a row-major 16×16 RGB pixel array, reusing each chroma sample for its corresponding 2×2 luma pixels. It also converts one monochrome 8×8 block to signed/unsigned 8-bit samples.
- `MdecOutputPacker` packs RGB pixels into the documented PS1 15-bit channel layout with optional bit 15, rounds 8-bit RGB components to 5-bit channels before clamping, emits RGB24 bytes in component order, preserves monochrome 8-bit samples, and packs eight monochrome 4-bit pixels per word using high-nibble reduction and low-nibble-first ordering. The rounding and 4-bit nibble order are cross-checked against an established emulator implementation; physical-hardware equivalence remains unverified.
- `MdecController::service_decode_pipeline()` now consumes complete RLE blocks as input arrives, stores Cr/Cb/Y1..Y4 in sequence, assembles each colored macroblock, and stages packed output words. The 192-word staging array feeds the 32-word output FIFO incrementally; reads pump more staged words, so DMA1 can drain large RGB24 macroblocks without dropping output. Monochrome 4-bit and 8-bit blocks use the same staged-FIFO path, with 8 and 16 output words respectively.
- Deterministic IDCT tests cover a DC-only vector and a zero vector. These validate the implemented arithmetic path, not physical-console equivalence.
- Color conversion tests cover neutral chroma, signed/unsigned output, red/blue clipping, monochrome 9-bit wrap and signed-byte saturation.
- Macroblock tests cover Y1..Y4 quadrant placement, 2×2 chroma reuse and monochrome sample conversion.
- Output-packing tests cover 15-bit R/G/B lanes, optional bit 15, RGB555 rounding/clamping, RGB24 byte order, monochrome 8-bit passthrough and 4-bit high-nibble/low-first word packing.
- Full bus integration test programs MDEC(2)/(3), transfers twelve compressed blocks through DMA0, and verifies two 192-word RGB24 macroblocks are streamed through the 32-word output FIFO and DMA1 into guest RAM, including the second macroblock boundary, DMA1 completion and FIFO empty state.
- End-to-end controller tests load quantization and scale tables, feed six RLE blocks, validate RGB24 output and drain all 192 words through the bounded FIFO. Bus-level DMA0→MDEC→DMA1 tests cover RGB24 across two macroblocks, RGB15 across 128 words, and monochrome 4-bit/8-bit output, checking RAM contents, FIFO empty state and DMA completion.
- Regression tests cover decoder edge cases, the controller-to-decoder FIFO path, colored block order, IDCT smoke vectors and color conversion boundaries.

## Explicitly incomplete

1. **IDCT fidelity:** the provisional two-pass matrix transform is present, but the reference explicitly describes its rounding as approximate. Independent vectors are still needed for negative coefficients, impulses, mixed frequencies, overflow/saturation and comparison against hardware or a trusted emulator. Do not claim pixel-exact output.
2. **Macroblock sequencing:** the command pipeline now decodes and assembles six blocks in Cr/Cb/Y1..Y4 order. The pipeline is still a functional block-level model, not a cycle-accurate MDEC state machine.
3. **Macroblock color reconstruction:** six-block assembly, 2×2 chroma reuse, 16×16 pixel rasterization and monochrome conversion are integrated into MDEC(1) output generation. Exact color precision remains provisional and requires hardware/reference vectors.
4. **Output production:** the command pipeline streams packed 4-bit/8-bit monochrome, 15-bit RGB and 24-bit RGB words through a staging buffer into the output FIFO. RGB24 has a two-macroblock DMA1-to-RAM integration test; RGB15 and 4-bit/8-bit monochrome have direct DMA1 end-to-end coverage. Four-bit nibble order and byte/word order are emulator-cross-checked, not hardware-verified.
5. **Command/FIFO timing:** command busy/count behavior is simplified. In particular, accepted input words and buffered-but-not-yet-decoded halfwords are not yet modeled as a hardware-accurate processing pipeline.
6. **Backpressure and IRQ behavior:** exact input/output FIFO thresholds, DREQ transitions, completion timing and any MDEC interrupt behavior need independent validation.

## Acceptance criteria for the next MDEC milestone

- Validate the provisional integer IDCT against independent coefficient-to-sample vectors, including DC-only, impulse, negative coefficient, mixed-frequency and saturation cases; refine rounding only when supported by evidence.
- Keep the two-macroblock RGB24 DMA1 test and the new 4-bit/8-bit monochrome DMA1-to-RAM tests green; add a direct RGB15 DMA1 integration test and explicit FIFO backpressure/resume coverage.
- Validate 4-bit monochrome nibble order and byte/word order for all output depths against hardware or trusted reference traces; current emulator cross-checks are not hardware proof.
- Feed the output FIFO from the completed pixel pipeline and verify DMA1 drains the expected words under backpressure.
- Keep command BUSY, word count and DREQ state coherent while data is buffered, decoded and emitted.
- Run the full CI matrix before marking any stage complete.

## Reference material

- PSX-SPX MDEC register, command, RLE and output-format documentation: https://psx-spx.consoledev.net/macroblockdecodermdec/
- The implementation must distinguish documented behavior from inferred fixed-point details; uncertain rounding or timing must remain explicitly provisional until supported by independent vectors or hardware traces.

No claim of a complete or cycle-accurate MDEC implementation is made.
