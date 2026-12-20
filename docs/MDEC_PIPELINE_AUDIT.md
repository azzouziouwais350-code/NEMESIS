# MDEC Pipeline Audit

Status: **RLE block expansion and dequantization are implemented and connected to the controller input FIFO. The image reconstruction pipeline is incomplete.**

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
- Regression tests cover decoder edge cases and the controller-to-decoder FIFO path.

## Explicitly incomplete

1. **IDCT:** the MDEC(3) scale table is retained but not yet used to transform frequency coefficients into spatial samples. The exact integer rounding, intermediate precision and saturation points must be established before claiming hardware equivalence.
2. **Macroblock sequencing:** no autonomous six-block Y/Cb/Cr scheduler coordinates the four luma blocks and two chroma blocks for a macroblock.
3. **Color reconstruction:** no YUV-to-RGB conversion, chroma reconstruction, clipping or output-format packing is implemented.
4. **Output production:** no completed macroblock path pushes reconstructed pixels into the output FIFO. The FIFO API and DMA1 drain exist, but a decoder producer is still missing.
5. **Command/FIFO timing:** command busy/count behavior is simplified. In particular, accepted input words and buffered-but-not-yet-decoded halfwords are not yet modeled as a hardware-accurate processing pipeline.
6. **Backpressure and IRQ behavior:** exact input/output FIFO thresholds, DREQ transitions, completion timing and any MDEC interrupt behavior need independent validation.

## Acceptance criteria for the next MDEC milestone

- Implement an integer IDCT using the loaded scale table, with explicit fixed-width intermediate arithmetic and documented rounding.
- Add independent golden coefficient-to-sample vectors, including DC-only, impulse, negative coefficient and saturation cases.
- Implement six-block macroblock assembly and verify Y/Cb/Cr block ordering.
- Implement the documented output depths and signed/bit-15 options, with byte/word packing tests.
- Feed the output FIFO from the completed pixel pipeline and verify DMA1 drains the expected words under backpressure.
- Keep command BUSY, word count and DREQ state coherent while data is buffered, decoded and emitted.
- Run the full CI matrix before marking any stage complete.

## Reference material

- PSX-SPX MDEC register, command, RLE and output-format documentation: https://psx-spx.consoledev.net/macroblockdecodermdec/
- The implementation must distinguish documented behavior from inferred fixed-point details; uncertain rounding or timing must remain explicitly provisional until supported by independent vectors or hardware traces.

No claim of a complete or cycle-accurate MDEC implementation is made.
