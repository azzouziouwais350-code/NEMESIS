# MDEC timing model audit

Status: functional decode and DMA interaction are implemented; hardware-accurate MDEC processing latency and request timing are not yet established.

## Verified implementation boundaries

The current MDEC controller is implemented inline in `engine/include/nemesis/mips/mdec_controller.hpp`.

- `MdecController::reset()` enables automatic decoding by default.
- `write_input()` accepts a DMA0 input word, updates the input FIFO/command accounting, then calls `service_decode_pipeline()` synchronously.
- `read_output()` removes a DMA1 output word, then calls `service_decode_pipeline()` synchronously to refill staged output.
- `service_decode_pipeline()` performs RLE expansion, dequantization, IDCT, macroblock conversion and output staging as part of those FIFO access paths.
- The output FIFO has a capacity of 32 words; the compressed-input FIFO has a capacity of 64 halfwords.
- The current DMA request predicate is level-based: DMA0 asks `can_accept_input()`; DMA1 asks `has_output()`. The current DMA0 input predicate requires at least two free halfword slots for one 32-bit word. DMA1 requires at least one output word.
- MDEC status FIFO0 bit 30 now asserts when the 64-halfword input FIFO is full or when the final command word has been received. A focused regression fills the FIFO with automatic decoding disabled, checks DREQ0 deassertion, and verifies that an additional input word is rejected. This matches the documented full-or-last-word status meaning; it does not validate every silicon timing edge.
- The DMA controller can release the current MDEC bus grant when the selected channel's request predicate becomes false, then arbitrate again on a later bus clock.

These are facts about the current software implementation. They are not, by themselves, proof of PS1 hardware FIFO thresholds, decoder throughput, processing latency, or exact DREQ edge timing.

## External hardware evidence reviewed

The following references are useful evidence, but they have different confidence levels and must not be conflated:

- PSX-SPX MDEC register documentation: https://psx-spx.consoledev.net/macroblockdecodermdec/
  - Status bit 28 is DREQ0 and is described as asserted when DMA0 is enabled and the MDEC can receive data.
  - Status bit 27 is DREQ1 and is described as asserted when DMA1 is enabled and data is ready.
  - The control register enables the two request outputs independently.
  - The text explicitly notes that DREQ1 is asserted when a block becomes available, then clears after the first few words are read, while the rest of the block remains readable until FIFO-empty.
  - DMA0 and DMA1 are commonly used with 0x20-word blocks; compressed input can be padded with FE00h halfwords to match that size.
- PSX.Wiki MDEC hardware description: https://psx.wiki/hardware/mdec/
  - Independently repeats the DREQ1 behavior: request asserts when a block is ready and clears after the first words, while the rest of that block remains readable.
  - Describes MDEC as asynchronous relative to main-memory transfers.
- PSX.Wiki MDEC output measurements: https://psx.wiki/tests/mdecout/
  - Reports successful DMA0/DMA1 transfers using 0x20-word blocks and measured end-to-end times on a SCPH-5501.
  - Reports that 1-word and 0x40-word DMA1 block sizes did not finish in those test cases. This is a result for the tested console/program, not a universal proof for every revision or stream.
- PSX.Wiki MDEC status/decode timing measurements: https://psx.wiki/tests/mdec-status-decode-timing/
  - Reports DMA0 timing measurements for table and decode input words and DMA1 timings for monochrome blocks. These measurements demonstrate that processing and transfer progress are not instantaneous, but should not be converted into a universal fixed per-block latency without examining the exact test setup.
- PSX.Wiki MDEC input FIFO measurement: https://psx.wiki/tests/dma-interrupt-latency/
  - In the documented test, a decode command accepted 32 input words; status bit 30 asserted on the 32nd word, and further writes did not change the status. This supports a 32-word input FIFO observation for that test hardware.

## Additional measured DREQ and block-boundary evidence

A more detailed hardware test set is now available and narrows the next implementation gate:

- PSX.Wiki MDEC block counter measurements: https://psx.wiki/tests/mdec-counter/
  - Input is accepted in groups of 32 DMA words in the tested setup.
  - DREQ0 drops while such a group is being held for processing.
  - The first DREQ1 assertion in the recorded scenario occurred at 9,012 system clocks, when the current-block field had reached Y2.
  - The same trace records later block-field and FIFO/request transitions, demonstrating that DREQ0/DREQ1 and the current-block field evolve asynchronously.
- PSX.Wiki MDEC block timing measurements: https://psx.wiki/tests/mdec-block-timing/
  - In the recorded 24-bit test, DREQ1 cleared after 23 words had been read from the available block.
  - In the recorded 15-bit test, DREQ1 cleared after 7 words.
  - The first block's decode/status transitions occur hundreds to thousands of clocks after the input group, and later block intervals differ by output depth.
- PSX.Wiki MDEC output tests: https://psx.wiki/tests/mdecout/
  - On the tested SCPH-5501, DMA1 block sizes from 2 through 32 words completed with matching output, while 1-word and 64-word cases did not complete in those test programs.
  - Complete DMA0-to-DMA1 frame transfers took roughly 92,720–92,752 clocks for the tested 30-macroblock streams. This is a measurement of those exact streams and setup, not a universal macroblock latency.

These measurements are materially more useful than the earlier qualitative phrase "first few words", but they remain tied to the cited test programs, streams, and console revision. They must not be generalized to all output depths or hardware revisions without corroboration.

## Implementation implications from the measurements

The current software representation is too coarse to reproduce these observations:

- `MdecController::service_decode_pipeline()` decodes all six color blocks synchronously once the input is available, then stages an entire 16x16 macroblock as 192 output words.
- `pump_staged_output()` only exposes a 32-word FIFO window over that macroblock-wide staging buffer.
- `read_status()` currently asserts DREQ1 whenever data-out is enabled and the output FIFO is non-empty; `has_output()` uses the same non-empty predicate.
- DMA1 request-mode arbitration rechecks `has_output()` at each word boundary. It has no explicit request-burst/block-progress state to distinguish a deasserted DREQ1 from an output FIFO that is actually empty.

Therefore, do not implement a simplistic "clear DREQ1 after 23/7 words" counter on the current macroblock-wide FIFO. The hardware measurements associate request transitions with block progression, while the current model has already collapsed the six DCT blocks into one macroblock output stage. A counter-only patch would imitate isolated traces but preserve the wrong internal event boundaries.

The next safe code change is to introduce explicit output-block production boundaries and a DMA request-block state machine as separately testable components. Keep the existing macroblock payload regression unchanged. Only then can measured DREQ1 deassertion be attached to a block-local output event and DMA1 be allowed to finish the already-started programmed transfer block without incorrectly requiring DREQ1 to remain asserted for every word. The exact relationship between request assertion, request deassertion, and DMA block grant must remain tied to the cited hardware traces and be validated against additional test cases.

## Consequences for the current model

1. **DREQ1 cannot be represented as a simple FIFO-nonempty predicate.** The current `has_output()` returns true for any available output word while output requests are enabled. That is a useful provisional producer/consumer handshake, but it does not reproduce the documented request deassertion after the initial words of an available block.
2. **Do not immediately make DREQ1 deassert after an invented word count.** The reviewed documentation says "first few words" but does not provide a reliable exact count or timing boundary. The threshold must be measured or found in a stronger hardware reference.
3. **DMA request-mode burst semantics need a paired investigation.** The current arbiter rechecks MDEC readiness at word boundaries and can relinquish the grant when the endpoint predicate becomes false. Hardware documentation says the remaining words of the block can still be read after DREQ1 clears. Before changing this behavior, establish whether a DMA1 request-mode block that has already started remains committed to its programmed block length despite DREQ1 deassertion, and how arbitration behaves at the next block boundary.
4. **DREQ0 has a better-defined broad contract but still needs boundary coverage.** It is gated by the MDEC input-request enable and input readiness. A 32-word input FIFO is supported by the cited SCPH-5501 measurement, while the exact cycle of DREQ0 transitions under automatic decode must still be measured.
5. **The 0x20-word DMA convention is not a decoder latency.** It is a common transfer block size and input padding convention. Do not treat it as a 32-cycle or fixed processing-time constant.

The next hardware-model change should therefore start with DREQ1/DMA1 request-mode block-boundary tests and explicit DREQ state, not with guessed IDCT cycle costs. Keep measured console model, test program, command stream, and clock source attached to every timing result.

## Why this is the next timing gate

The shared-clock DMA0/DMA1 regression now compares the direct-bus and scheduler-driven instances at every bus clock for a two-macroblock RGB24 stream. That is valuable differential coverage of the current implementation, but both instances invoke the same synchronous decode service points. It therefore cannot reveal a shared timing error in the MDEC model.

The next work must separate two concepts:

1. **Functional decode:** consume compressed input and produce decoded output with deterministic, testable data semantics.
2. **Clocked progress:** advance decoder work only through an explicit MDEC clock/tick interface, with FIFO occupancy and DREQ state changing at documented progression boundaries.

Do not assign arbitrary cycle costs to RLE, IDCT, macroblock assembly, or output packing. Do not infer hardware thresholds from the current FIFO capacities.

## Required evidence and implementation sequence

1. Collect and cross-check reliable PS1 MDEC references for command behavior, FIFO capacities, DREQ0/DREQ1 assertion/deassertion conditions, reset behavior, and any documented processing-time constraints. Record source URLs and distinguish measured behavior from documented behavior.
2. Add focused boundary tests for input and output FIFO occupancy, command word accounting, and DREQ transitions. Include exact full/empty and one-word-before/after boundaries, but label the present behavior as model characterization until hardware evidence supports it.
3. Refactor the decode pipeline so FIFO reads/writes do not perform unbounded decode work implicitly. Preserve current decoded payloads and command semantics with regression tests before introducing timing.
4. Introduce explicit clocked progression only after its work-unit and timing contract is supported by evidence. A tick must have bounded, deterministic effects and must not silently advance the shared bus or CPU clock a second time.
5. Integrate MDEC progression into the existing shared bus clock in the established order. Keep DMA as the sole authority for bus grants; DREQ changes must feed the existing arbiter rather than creating a second MDEC/DMA scheduler.
6. Extend direct-bus versus scheduler-driven tests to compare every clock: input/output FIFO occupancy, command progress, status, DREQ0/DREQ1, DMA0/DMA1 registers, bus ownership, CPU eligibility, RAM payload, interrupt state, and scheduler ledger.
7. Validate both DMA priority arrangements and the relevant DMA0/DMA1 request/manual modes independently. Retain the current automatic-decode test as a functional payload regression, not as evidence of hardware-accurate timing.

## Non-regression invariants

- Preserve the existing MDEC command and output payload tests while separating decode from time progression.
- Do not change the DMA controller's single-arbiter ownership model.
- Do not age CPU HI/LO timing from an MDEC-local clock.
- Do not double-advance the PS1 bus or peripherals.
- Keep hardware-unknown latency and threshold behavior explicitly marked as unknown.
- Do not claim Phase D complete based only on matching two software instances that share the same MDEC timing implementation.

## Implemented status correction

The MDEC status bit 30 previously reflected only the final-command-word condition. It now also reflects a full input FIFO, as specified by PSX-SPX. The new regression holds automatic decoding disabled, fills all 64 input halfwords with 32 accepted 32-bit words, verifies FIFO0=1 and DREQ0=0, and confirms that the next input word is rejected.

Commits:
- `07a0adcbfb28f68152b81f10306a239f055e833a` — status bit 30 reports a full input FIFO.
- `68ffba9879abb2ae01bf58c92c77a032954caa47` — FIFO-full status and DREQ0 regression.

This is a functional status correction, not a claim that the MDEC decode engine now advances at hardware-accurate speed.

## Current validated coverage

- DMA0 request-mode input FIFO starvation and resume with the real MDEC endpoint.
- DMA1 output FIFO starvation and resume with the real MDEC endpoint.
- Automatic decode feeding DMA0 input and DMA1 output for a two-macroblock RGB24 stream, under both tested DPCR priority orderings.
- Direct-bus versus shared-clock scheduler differential for the above configured scenarios.

The automatic-decode shared-clock code workflow `50758570205` and documentation workflow `50759215240` passed GCC, Clang, AppleClang, and MSVC. These workflows validate the committed tests and documentation; they do not establish hardware-accurate MDEC latency or all MDEC modes.

## Exit criteria for the MDEC timing gate

The gate remains open until the functional/timing separation is implemented, each clocked state transition has a documented basis or an explicit provisional label, FIFO/DREQ boundary tests pass, and direct-versus-scheduled differential tests pass on GCC, Clang, AppleClang, and MSVC.


## DMA1 request-block continuation: implementation checkpoint

The endpoint contract now separates two questions:

- `has_output()`: decoded data is physically readable from the output FIFO.
- `has_output_request()`: the endpoint currently asserts DREQ1 and may start a new request-mode DMA block.

The default implementation of `has_output_request()` delegates to `has_output()`, so existing endpoints preserve their previous behaviour until their request timing is modelled.

DMA1 request mode now records the programmed block length from BCR. When DREQ1 is asserted, the channel may begin that block. If DREQ1 deasserts while output words remain readable, the active block continues; once its programmed word count is reached, DMA1 waits for a new DREQ1 assertion before starting the next block. If the FIFO becomes empty during an active block, the block progress is retained and the transfer waits for readable output.

A regression endpoint deliberately deasserts DREQ1 after the first word while retaining four readable words. With two programmed two-word blocks, the test verifies:
- word two completes the first block even though DREQ1 is already low;
- DMA1 remains BUSY but releases the bus while waiting at the block boundary;
- FIFO non-empty alone does not start the second block;
- a fresh DREQ1 assertion permits the second block to complete;
- a second fixture empties the FIFO halfway through one four-word block, then refills it while DREQ1 remains low; the retained block progress resumes and completes;
- destination payload, channel completion, DICR master flag and IRQ3 are correct.

**Scope limitation:** this validates DMA1's separation of request assertion from an already-started programmed block. It does not yet reproduce the SCPH-5501 measured DREQ1 deassertion thresholds (23 words at 24-bit and 7 words at 15-bit), nor does it validate clocked MDEC block production. The concrete MDEC controller currently exposes a provisional level request. Do not treat this checkpoint as cycle-accurate MDEC output timing.


## Deferred decoder work-unit boundary (implementation checkpoint)

The MDEC controller now has an opt-in deferred mode that separates FIFO/register
operations from decode execution:

- `write_input()` only enqueues compressed halfwords while deferred mode is active.
- `read_output()` only consumes already-produced output while deferred mode is active.
- `advance_decode_work_unit()` explicitly advances at most one DCT block.
- A colored macroblock therefore requires six independently observable block-work
  steps before its output is assembled and made available.
- The existing immediate decode path remains the default, preserving the
  established functional payload regressions and DMA fixtures.

A regression loads the quantization/scale tables, enqueues six RGB24 DCT blocks,
verifies that FIFO writes alone produce no output, advances five work units and
checks the corresponding input-FIFO progress, then advances the sixth and
verifies the first output word and the 32-word FIFO window. It also
checks that staged output is not synchronously refilled by a FIFO read, and
that explicit work units resume bounded output-FIFO pumping after consumer
space becomes available without consuming more compressed input. A separate RGB15 regression compares the complete 128-word deferred payload against the immediate decoder path across all four 32-word FIFO windows. Deferred monochrome 4-bit and 8-bit regressions also compare every produced word against the immediate path and verify their respective 8-word and 16-word output lengths and final BUSY state.

**Important timing boundary:** a decoder work unit is not a PS1 CPU clock and
does not assert a one-block-per-cycle hardware rate. The new API creates an
explicit bounded progression boundary without assigning an unsupported cycle
cost. It is not yet wired into `PsxBus::advance_cpu_cycles()` or the shared
clock scheduler. That integration remains blocked on a defensible mapping from
measured hardware traces to per-block processing progress. Existing synchronous
DMA0/DMA1 tests continue to validate functional payload and bus interaction,
not silicon-accurate decoder timing.

## Cross-checked DREQ1 trace timeline and architectural consequence

A further review of the PSX.Wiki block-timing and block-counter captures adds an important distinction between **input block progress**, **first output availability**, and **DREQ1 assertion**. These are separate events in the measured hardware:

- In the `followup23` SCPH-5501 capture, after the 32nd input word:
  - the current-block field moved from Cr to Cb at approximately 805 system clocks;
  - it moved to Y1 at approximately 1,322 clocks;
  - the output FIFO first became non-empty at approximately 1,473 clocks;
  - FIFO0 cleared and DREQ0 asserted at approximately 1,529 clocks;
  - DREQ1 asserted at approximately 1,888 clocks.
- In the separate block-counter scenario, the first DREQ1 assertion occurred at 9,012 clocks, when the current-block field had reached Y2. The different timestamp is expected to remain tied to that scenario's exact stream and setup; it is not a conflicting universal latency.
- In the `ORQ` capture, where one word was read whenever DREQ1 was set, DREQ1 cleared after 23 words at 24-bit depth and after 7 words at 15-bit depth. It did not reassert during the recorded 8,000-clock observation window.

Sources:
- https://psx.wiki/tests/mdec-block-timing/
- https://psx.wiki/tests/mdec-counter/
- https://psx.wiki/hardware/mdec/
- https://psx-spx.consoledev.net/macroblockdecodermdec/

**Interpretation boundary:** the captures show that the current-block field can advance before output is available, and that DREQ1 can deassert while output words remain readable. Therefore neither the current software `current_block_` update point nor `output_size_ != 0` is a valid direct substitute for the hardware's output-block/request state.

**Required model separation before timing integration:**

1. Track compressed-input consumption and decoder block progress independently from output-block availability.
2. Represent output data as block-scoped readable data, while retaining FIFO capacity/backpressure independently.
3. Represent DREQ1 as a request signal with its own block-local assertion/deassertion transitions; do not make it synonymous with FIFO non-empty.
4. Preserve the rule that an already-started DMA1 programmed block may continue reading available words after DREQ1 deasserts, while a new request-mode block must wait for a fresh request.
5. Keep output-block ordering/repacking explicit for DMA1; do not assume the current macroblock-wide staging buffer already exposes the hardware's block boundaries.

The current deferred work-unit API remains useful as a bounded functional progression seam, but its six input DCT-block steps are not yet a hardware-timed event schedule. No system-clock values from these captures should be assigned to that API until the output-block model and a matching trace-driven test fixture exist.

## Explicit 8x8 colored output-block primitive

The macroblock assembler now exposes `assemble_colored_block()`, which returns one 8x8 RGB block for Y1, Y2, Y3, or Y4 independently. The existing 16x16 assembly path is rebuilt from those four block results, and regression coverage verifies that every extracted pixel maps to the corresponding macroblock quadrant. Invalid block indices are rejected.

This is an architectural seam, not yet a change to the MDEC FIFO or DMA1 transfer format:
- The six compressed DCT input blocks are still decoded and retained as before.
- The current output FIFO still uses the established macroblock-wide packed payload.
- No DREQ1 thresholds, output timing, or per-block DMA grants have been inferred from this helper.
- DMA1 destination reordering remains a separate integration task.

The primitive is grounded in the PSX-SPX description that MDEC data is emitted as 8x8 bitmaps and that the four luminance output blocks are reordered for a colored 16x16 macroblock. The next implementation step is to carry block identity alongside output words, then validate DMA1's destination placement without weakening the existing full-payload regressions.


## STATUS block-field audit after the 8x8 output primitive

The controller implementation was re-inspected after the independent colored 8x8 extraction landed. One concrete mismatch is now isolated:

- `read_status()` currently serializes `current_block_` directly into STATUS bits 18..16.
- `current_block_` is advanced by `decode_next_block()` as compressed DCT input is consumed (Cr, Cb, Y1..Y4).
- The output FIFO stores only untagged 32-bit words. Neither `push_output()` nor the staged-output pump records which 8x8 output block owns a word.
- Consequently, when the output FIFO is non-empty, the status block field still reflects decoder/input progress rather than a proven output-block identity. This is a confirmed software-model limitation, not a silicon timing claim.

Do not patch this by copying `current_block_` into a second variable: that would preserve the same incorrect event source. Do not derive a block index from FIFO word count alone: RGB15 and RGB24 have different packed-word counts per 8x8 block, and FIFO wrap/backpressure can split a block across multiple pump operations.

The next implementation must attach block identity to produced output data at the producer boundary and preserve it through staging, FIFO wrap, reads, and backpressure. STATUS should select the front readable output word's block identity while output FIFO is non-empty, and fall back to the decoder's current input block only when output FIFO is empty, as described by PSX-SPX. Before changing the externally visible packed payload order, add independent tests for RGB15 and RGB24 block boundaries and compare complete output against the existing functional fixtures. DMA1 destination reordering must then be validated separately against the documented Y1..Y4 tile placement.

Acceptance tests for that change:
1. Input decoder progress advances while the output FIFO is empty: STATUS reports the input block.
2. A tagged output block is queued: STATUS reports that output block even if decoder progress has moved on.
3. Reading the last word of one block exposes the next queued block identity without disturbing FIFO order.
4. A block split by the 32-word FIFO capacity retains its identity across refill and wrap.
5. RGB15 and RGB24 packing produce correct per-block word counts and unchanged pixel payloads.
6. DMA1 destination layout is checked independently; no DMA address permutation is inferred from STATUS alone.

This audit intentionally adds no guessed per-block cycle cost, DREQ1 threshold, or DMA1 reorder rule. The current macroblock-wide payload path remains unchanged until those tests can prove the replacement.


## Tagged 8x8 output words and STATUS selection

The output producer now carries an explicit block index alongside each staged and FIFO word:

- Colored macroblock conversion emits four contiguous output runs in Y1, Y2, Y3, Y4 order. Each run is packed independently as RGB15 (32 words per block) or RGB24 (48 words per block).
- The staging buffer and 32-word ring FIFO retain the block tag for every word, including wrap-around and backpressure refill.
- STATUS bits 18..16 select the tag attached to the oldest readable FIFO word while output data is queued. When the FIFO is empty, STATUS falls back to the decoder's current input-block field.
- A producer-facing `push_output_block(word, block)` API supports explicitly tagged output; the legacy `push_output` API uses the current block as its tag for compatibility.
- Monochrome output remains tagged as block 4.

This change makes the output-block identity observable independently from decoder progress and does not add a cycle cost or DREQ1 threshold. It also changes the functional colored packed stream from raster-interleaved macroblock pixels to block-contiguous Y1..Y4 output. Existing RGB15/RGB24 payload tests must therefore be interpreted as regression checks between the immediate and deferred paths, not as independent hardware golden vectors.

**DMA1 limitation remains open:** the DMA controller still advances its destination linearly. The block tags are not yet consumed by DMA1 to perform any destination placement. The correct DMA1 destination permutation and the precise hardware memory layout must be independently established before changing DMA address generation. Do not treat tagged output ordering as proof that DMA1 reordering is implemented.

## Independent packed-word raster oracle (logical layout only)

The assembler now exposes a constexpr mapping from a tagged 8x8 output block
and its word index to the corresponding word offset in a row-major 16x16
macroblock. The mapping is derived from the documented Y1/Y2 upper row and
Y3/Y4 lower row arrangement:

- RGB15: 4 words per 8-pixel tile row, 8 words per macroblock row, 128 words total.
- RGB24: 6 words per 8-pixel tile row (24 bytes), 12 words per macroblock row, 192 words total.
- The test independently constructs each tile's expected row/column placement,
  checks every word for both depths, rejects invalid block/word indices, and
  proves the resulting offsets form a complete non-overlapping raster.

This establishes the **logical destination raster**, not the silicon-level
DMA1 address generator. The DMA controller still writes its programmed linear
MADR sequence. The mapping must not be wired into DMA1 until transfer-start
address semantics, multi-macroblock progression, split DMA blocks, and
increment/decrement behavior are validated against hardware traces or a
trusted independent implementation.

## DMA1 output placement: reference cross-check and remaining unknowns

A further source review confirms the **logical pixel layout** of a colored macroblock, but does not yet establish a silicon-level DMA1 address-generation algorithm.

Documented facts:

- PSX-SPX states that MDEC read data is emitted as individual 8x8 bitmaps. For a colored 16x16 macroblock, the four Y blocks must be reordered; the documentation explicitly attributes the automatic reordering to DMA1. Monochrome 8x8 output does not require this rearrangement.
- The PSX-Wiki MDEC description identifies the four luminance regions: Y1 is upper-left, Y2 upper-right, Y3 lower-left, and Y4 lower-right. Each is converted using the corresponding quarter of the shared Cr/Cb data.
- Therefore, the required *logical image* is a 2x2 tile arrangement: Y1 | Y2 on the upper half, Y3 | Y4 on the lower half.

Sources:
- https://psx-spx.consoledev.net/macroblockdecodermdec/
- https://psx.wiki/hardware/mdec/

A comparison implementation was also inspected in DuckStation's `src/core/mdec.cpp`:
- Its colored conversion writes each Y block into the corresponding quadrant of a 16x16 `block_rgb` image.
- Its output-copy stage packs that completed image into the MDEC output FIFO; its DMA read method then drains FIFO words.
- This is useful as an example of a software-visible raster assembly strategy, but it is **not evidence** that real hardware DMA1 uses the same internal mechanism or the same address stepping.

Reference:
- https://github.com/stenzek/duckstation/blob/master/src/core/mdec.cpp

Still unproven for this implementation:

1. Whether the PS1 DMA1 hardware performs destination address stepping per output word, per row, per 8x8 block, or through a separate internal data path.
2. The exact relationship between a programmed DMA1 MADR/BCR transfer and the four 8x8 tile destinations, including how a transfer split across DMA blocks behaves.
3. Whether RGB15 and RGB24 use distinct destination stepping rules beyond their different packed row widths.
4. How partial output, request deassertion, FIFO starvation, and DMA block boundaries interact with tile placement.

Implementation decision:

- Keep the established logical quadrant mapping as the required final image layout.
- Keep the current tagged Y1..Y4 output stream and STATUS behavior.
- Do not add a guessed MADR permutation or destination stride to DMA1.
- The next validation fixture must compare destination RAM against an independently constructed 16x16 raster for both RGB15 and RGB24, and must exercise DMA block splits and FIFO refill. A reference trace or additional primary-source evidence is still required before claiming hardware-accurate bus-level reordering.

This distinction is deliberate: the *final tile arrangement* is documented; the *exact hardware transfer mechanism* is not established by the sources reviewed here.



## DMA1 hardware-output experiment: block-size and reverse-address observations

The PSX-Wiki `MDEC Output` hardware test report adds two useful observations from a
Sony SCPH-5501. These are reported measurements for that test program and stream,
not a complete specification of DMA1's internal address generator:

- DMA1 block sizes from 2 through 32 words produced the same output and CRC in
  the tested decode scenarios.
- A one-word block and a 64-word block did not finish before the test timed out.
  This must not be generalized into a universal prohibition: the report describes
  its tested setup, stream, and timeout behavior.
- With DMA1 CHCR decrement mode enabled, the test wrote 512 words below its
  programmed starting address. This is direct evidence that reverse-address
  transfers are observable for the tested output workload.

Source:
- https://psx.wiki/tests/mdecout/

Consequences for NEMESIS validation:

1. Preserve the existing CHCR decrement-address behavior as an independently
   testable DMA property; do not conflate it with colored tile placement.
2. Add a real-MDEC DMA1 regression that checks destination RAM and final MADR
   for increment and decrement modes, using a bounded output stream.
3. Exercise representative request-mode block lengths within the reported
   2..32-word range, plus explicit boundary fixtures for 1 and 64 words. The
   latter must test wait/timeout behavior without asserting that all hardware
   revisions behave identically.
4. Compare the resulting RAM against an independent raster oracle for RGB15
   and RGB24. A matching CRC alone is insufficient to identify the exact
   per-word/per-row/per-block address mapping.
5. Keep the hardware-reported automatic reordering claim separate from the
   currently implemented linear MADR update. The cited test report does not
   publish enough address-by-address data to derive the missing permutation.

This evidence narrows the next test matrix but does not yet justify changing
DMA1's destination-address algorithm.

## Real MDEC DMA1 block-boundary regression (validated)

The live RGB24 DMA0 → MDEC → DMA1 integration fixture now exercises programmed
DMA1 block lengths of 2, 8, and 32 words. The stream contains two macroblocks
(384 output words), so the corresponding BCR block counts are 192, 48, and 12.
For each block length, the fixture covers both DMA1 destination directions
(increment and decrement) and both tested DPCR priority arrangements.

The regression compares the direct-bus and shared-clock scheduler instances
throughout execution, including the MDEC/DMA-visible state and destination RAM.
It also checks completion, final MADR, and the expected RGB24 payload for the
fixture. The test therefore establishes that the current implementation remains
internally consistent across these programmed DMA1 block boundaries and address
directions.

CI evidence:
- Commit `50a5b4ecc4f62c54357106747252a7c9636c4a35`
  (`test(mdec): cover DMA1 output block boundaries`).
- GitHub Actions run `50790036905`: GCC, Clang, AppleClang, and MSVC
  Build and Test jobs all completed successfully.

**Evidence boundary:** this is a software integration/differential regression.
Both compared instances use the same MDEC output implementation, so the test
does not independently prove silicon-level tile reordering, exact DREQ1
assertion/deassertion timing, or hardware behavior for RGB15. The tested
2/8/32-word block sizes are representative points within the SCPH-5501
measurement report; they do not establish every possible BCR split or hardware
revision. The independent RGB15/RGB24 raster oracle and trace-backed DREQ1
model remain open gates.

## DMA1 block-tag visibility audit

The endpoint now exposes `read_output_with_block(word, block)` while retaining
`read_output(word)` for existing consumers. `MdecController` returns the tag
stored beside the FIFO word, and `DmaController::advance_mdec_dma_word()` uses
the metadata-aware endpoint path for DMA1 transfers. A regression verifies the
word and its Y-block tag are dequeued together. The DMA controller deliberately
still writes to the programmed linear MADR sequence: the tag is now preserved
across the endpoint boundary, but no destination permutation is applied until
the hardware address-generation rule is independently established.


A source-and-interface audit after the DMA1 block-boundary regression identified
one remaining architectural gap between the documented hardware contract and
the current implementation.

PSX-SPX documents that STATUS bits 18..16 identify the current output block
while the output FIFO is non-empty, and notes that this information is
apparently passed to DMA1 so it can reorder the output in RAM. The current
implementation now preserves that identity in the MDEC FIFO metadata and
reports the front word's tag through STATUS. However:

- `MdecDmaEndpoint::read_output()` returns only the 32-bit payload; it does not
  return the associated output-block identity.
- `DmaController::advance_mdec_dma_word()` reads the payload and writes it to
  the current linear DMA address. It does not inspect MDEC STATUS or receive
  the FIFO word's block tag.
- Consequently, the current block tags correct the MDEC STATUS view but are
  not yet consumed by DMA1 for the documented output placement operation.

Source:
- https://psx-spx.consoledev.net/macroblockdecodermdec/ (MDEC STATUS bits
  18..16 and the DMA1 reordering note).

This is a concrete implementation gap, not a reason to guess a hardware
address permutation. The next code-level seam should expose the output word's
block identity atomically with the word through the MDEC DMA endpoint, while
preserving a compatibility path for existing fake endpoints. Before enabling
address remapping, add an independent destination-raster oracle for RGB15 and
RGB24 that maps Y1..Y4 into the documented 2x2 tile arrangement. Keep transfer
progress/MADR semantics separate from the physical RAM write address, and
validate DMA block splits, FIFO wrap/refill, increment/decrement mode, and
multiple macroblocks. The oracle establishes the required logical raster; a
hardware trace remains necessary to claim exact silicon address behavior.

## Live tagged RGB24 raster reconstruction regression

The controller-level RGB24 fixture now drains all 192 words from the actual
MDEC decode pipeline through `read_output_with_block()`. For every word it
checks the expected Y1..Y4 block tag and independently derives the destination
word position from the tile's row and column. The fixture proves that the four
48-word tile streams cover the 12-by-16 packed-word raster exactly once, with
no holes or overlaps, and that FIFO-empty status is reached after the final
word.

This is a live-producer integration check of the logical output layout. It does
not yet compare DMA1-written RAM against a hardware capture, because the DMA
controller still advances the programmed MADR linearly.

## Independent emulator implementation cross-check

DuckStation's current MDEC implementation was reviewed as a secondary software
reference (`src/core/mdec.cpp`, upstream repository). Its colored conversion
writes the four luminance regions into a complete 16-by-16 RGB staging image;
its copy-out stage packs that image into the MDEC output FIFO, and its DMA read
routine drains FIFO words. This is a different implementation strategy from
NEMESIS's explicit tagged 8-by-8 output stream.

The comparison supports the expected final row-major 16-by-16 raster and
demonstrates one viable software organization. It does **not** establish the
physical PS1 DMA1 address generator: DuckStation performs raster assembly in
its MDEC conversion path and does not provide an address-by-address silicon
trace for the DMA1 reordering mechanism. Its source is therefore used only as
an architectural cross-check; no code has been copied.

Evidence:
- PSX-SPX documents 8-by-8 MDEC output blocks, DMA1 automatic reordering, and
  STATUS current-block metadata apparently passed to DMA1:
  https://psx-spx.consoledev.net/macroblockdecodermdec/
- DuckStation MDEC implementation:
  https://github.com/stenzek/duckstation/blob/master/src/core/mdec.cpp

Remaining gate: obtain a trustworthy address-by-address hardware trace (or
equivalent primary evidence) covering both RGB15 and RGB24 before changing
DMA1's destination write address. Until then, preserve linear MADR progression
and the tagged output interface.

## Live tagged RGB15 raster reconstruction regression

The live RGB15 MDEC fixture now drains the complete 128-word colored output
through the tagged FIFO interface. It checks all four Y1..Y4 block identities
across their 32-word segments and independently maps each source word into
the logical 8-by-8 tile positions of the 8-by-8 packed-word raster. The
regression verifies complete destination coverage without overlap, and
confirms the FIFO and BUSY state reach their completed values after the final
word.

The fixture also has a known first packed RGB15 word (`0x42104210`) checked
against the established producer output in the DMA integration path. A
separate immediate-versus-deferred regression compares all 128 RGB15 output
words, not only the first FIFO window, to ensure staged FIFO refill preserves
the complete payload.

Evidence boundary: these tests validate the software producer, block tags,
and logical packed-word raster. They do not prove that DMA1's physical
destination-address generator performs the documented tile permutation. The
DMA1 write-address algorithm therefore remains unchanged pending an
address-by-address hardware trace or equivalent primary evidence.


## Complete RGB24 immediate-versus-deferred payload equivalence

The live RGB24 controller regression now configures two equivalent MDEC
instances with the same quantization table, scale table, compressed input,
and decode command. One instance uses immediate decoding; the other enables
deferred decoding and advances six explicit decode work units.

The test captures all 192 output words and all 192 associated Y1..Y4 block
tags from each instance. Deferred output draining advances another decode
work unit whenever the output FIFO becomes empty, exercising repeated
32-word FIFO refills while the remaining staged payload is emitted. It then
compares the complete payload arrays and tag arrays, verifies the expected
48-word tag runs (Y1 through Y4), checks the known first RGB24 word
(`0x82838082`), and confirms both FIFO completion and BUSY deassertion.

This establishes that immediate and deferred software execution produce
identical complete RGB24 payloads and block metadata for this deterministic
fixture. It is not an independent hardware pixel oracle and does not establish
DMA1's physical destination-address permutation. The RGB15 path also has a separate full 128-word immediate-versus-deferred
payload comparison, including staged FIFO refill and completion-state checks.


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
