# MDEC Pipeline Audit

Status: **RLE block expansion/dequantization and a provisional two-pass matrix IDCT are implemented. The image reconstruction pipeline is incomplete; IDCT rounding is not yet hardware-validated.**

## Verified implementation

- CPU-visible MDEC0 data and MDEC1 control/status register mapping through `PsxBus`.
- MDEC(1), MDEC(2) and MDEC(3) command parameter counts.
- MDEC(2) storage for 64-byte luma and optional 64-byte chroma quantization tables.
- MDEC(3) storage for 64 signed 16-bit scale coefficients.
- Bounded input FIFO containing little-endian 16-bit MDEC(1) halfwords.
- Bounded output FIFO with a producer API and DMA1 drain path.
- DMA0 input endpoint checks capacity before accepting packed words; request-mode DREQ follows available input capacity.
- `MdecRleDecoder` expands one 8×8 coefficient block, handles signed 10-bit DC/AC values, run lengths, EOB, qscale-zero linear ordering, quantization, signed 11-bit saturation and zig-zag placement.
- `MdecController::decode_next_block()` passes buffered halfwords and the selected quantization table to the RLE decoder, then consumes only the halfwords reported as consumed. Colored block status/quantization selection follows the documented input sequence Cr (status 4), Cb (status 5), Y1..Y4 (status 0..3); monochrome remains at block 4. Regression vectors distinguish chroma and luma quantization tables and verify all six status transitions.
- `MdecIdct` implements the documented two-pass matrix structure using the MDEC(3) table's signed upper 13 bits, 64-bit accumulators, and the published provisional `(sum + 0x0FFF) / 0x2000` rounding. `MdecController::decode_next_block_samples()` connects the RLE/dequantization stage to this transform.
- `MdecColorConverter` implements the documented YUV-to-RGB equations with explicit Q16 coefficients and signed/unsigned output handling, plus monochrome signed-9-bit wrapping and signed-8-bit saturation. The source documents the decimal matrix but says the hardware's exact fixed-point precision is unknown; this implementation is therefore provisional, not bit-exact.
- `MdecMacroblockAssembler` assembles Cr/Cb plus Y1..Y4 into a row-major 16×16 RGB pixel array, reusing each chroma sample for its corresponding 2×2 luma pixels. It also converts one monochrome 8×8 block to signed/unsigned 8-bit samples.
- `MdecOutputPacker` packs RGB pixels into the documented PS1 15-bit channel layout with optional bit 15, emits RGB24 bytes in component order, and preserves monochrome 8-bit samples. Four-bit nibble packing is intentionally not implemented until its ordering is independently verified.
- Deterministic IDCT tests cover a DC-only vector and a zero vector. These validate the implemented arithmetic path, not physical-console equivalence.
- Color conversion tests cover neutral chroma, signed/unsigned output, red/blue clipping, monochrome 9-bit wrap and signed-byte saturation.
- Macroblock tests cover Y1..Y4 quadrant placement, 2×2 chroma reuse and monochrome sample conversion.
- Output-packing tests cover 15-bit R/G/B lanes, optional bit 15, RGB24 byte order and monochrome 8-bit passthrough.
- Regression tests cover decoder edge cases, the controller-to-decoder FIFO path, colored block order, IDCT smoke vectors and color conversion boundaries.

## Explicitly incomplete

1. **IDCT fidelity:** the provisional two-pass matrix transform is present, but the reference explicitly describes its rounding as approximate. Independent vectors are still needed for negative coefficients, impulses, mixed frequencies, overflow/saturation and comparison against hardware or a trusted emulator. Do not claim pixel-exact output.
2. **Macroblock sequencing:** the standalone assembler accepts six already-decoded blocks and rasterizes them, but no autonomous six-block input scheduler currently decodes Cr, Cb and Y1..Y4 as a single command.
3. **Macroblock color reconstruction:** six-block assembly, 2×2 chroma reuse, 16×16 pixel rasterization and monochrome sample conversion are implemented as standalone helpers. Exact color precision and integration into the command/FIFO execution path remain open.
4. **Output production:** pixel assembly and 8/15/24-bit sample packing helpers exist, but no autonomous command pipeline streams packed macroblocks into the output FIFO. Four-bit packing, DMA1 word packing/reordering and FIFO producer integration remain open.
5. **Command/FIFO timing:** command busy/count behavior is simplified. In particular, accepted input words and buffered-but-not-yet-decoded halfwords are not yet modeled as a hardware-accurate processing pipeline.
6. **Backpressure and IRQ behavior:** exact input/output FIFO thresholds, DREQ transitions, completion timing and any MDEC interrupt behavior need independent validation.

## Acceptance criteria for the next MDEC milestone

- Validate the provisional integer IDCT against independent coefficient-to-sample vectors, including DC-only, impulse, negative coefficient, mixed-frequency and saturation cases; refine rounding only when supported by evidence.
- Integrate the six-block assembler into an autonomous MDEC command pipeline, preserving Cr/Cb/Y1..Y4 order and block-boundary status.
- Verify 4-bit monochrome nibble ordering, then implement it; integrate 8/15/24-bit pixel packing with MDEC output FIFO and DMA1 word packing/reordering.
- Feed the output FIFO from the completed pixel pipeline and verify DMA1 drains the expected words under backpressure.
- Keep command BUSY, word count and DREQ state coherent while data is buffered, decoded and emitted.
- Run the full CI matrix before marking any stage complete.

## Reference material

- PSX-SPX MDEC register, command, RLE and output-format documentation: https://psx-spx.consoledev.net/macroblockdecodermdec/
- The implementation must distinguish documented behavior from inferred fixed-point details; uncertain rounding or timing must remain explicitly provisional until supported by independent vectors or hardware traces.

No claim of a complete or cycle-accurate MDEC implementation is made.
