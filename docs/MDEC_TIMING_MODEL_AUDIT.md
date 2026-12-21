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
- The DMA controller can release the current MDEC bus grant when the selected channel's request predicate becomes false, then arbitrate again on a later bus clock.

These are facts about the current software implementation. They are not, by themselves, proof of PS1 hardware FIFO thresholds, decoder throughput, processing latency, or exact DREQ edge timing.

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

## Current validated coverage

- DMA0 request-mode input FIFO starvation and resume with the real MDEC endpoint.
- DMA1 output FIFO starvation and resume with the real MDEC endpoint.
- Automatic decode feeding DMA0 input and DMA1 output for a two-macroblock RGB24 stream, under both tested DPCR priority orderings.
- Direct-bus versus shared-clock scheduler differential for the above configured scenarios.

The automatic-decode shared-clock code workflow `50758570205` and documentation workflow `50759215240` passed GCC, Clang, AppleClang, and MSVC. These workflows validate the committed tests and documentation; they do not establish hardware-accurate MDEC latency or all MDEC modes.

## Exit criteria for the MDEC timing gate

The gate remains open until the functional/timing separation is implemented, each clocked state transition has a documented basis or an explicit provisional label, FIFO/DREQ boundary tests pass, and direct-versus-scheduled differential tests pass on GCC, Clang, AppleClang, and MSVC.
