# R3000A multiply/divide timing audit

## Scope

This audit records the PlayStation R3000A multiply/divide timing model, the available hardware measurements, and the remaining uncertainties. It is intentionally separate from a claim of full CPU cycle accuracy.

## Verified timing behavior

The current timed interpreter models the following rules:

| Operation | Operand condition | Modeled latency |
|---|---|---:|
| MULT | signed RS in -2048..2047 | 6 cycles |
| MULT | signed RS in -1048576..1048575, outside fast range | 9 cycles |
| MULT | all other signed RS values | 13 cycles |
| MULTU | unsigned RS <= 0x7FF | 6 cycles |
| MULTU | unsigned RS <= 0xFFFFF, outside fast range | 9 cycles |
| MULTU | unsigned RS > 0xFFFFF | 13 cycles |
| DIV / DIVU | all RS/RT values, including RT=0 | 36 cycles |

The measured multiply class depends on RS only; RT does not change the latency. A multiply/divide instruction starts the operation, and MFHI/MFLO interlock while the unit is busy. The timed model permits ordinary instructions to overlap the operation.

## Regression coverage

`tests/test_mips_interpreter.cpp` covers:
- Signed MULT boundaries on both positive and negative sides of the 6/9/13-cycle classes.
- Unsigned MULTU boundaries, including the distinction between signed and unsigned interpretation.
- Asymmetric operands proving latency follows RS rather than RT (small RS/large RT and large RS/small RT).
- DIVU's fixed 36-cycle latency and fixed latency for both DIV and DIVU when RT is zero.
- Timed DIV/DIVU divide-by-zero HI/LO results after the 36-cycle interlock, plus timed signed overflow (`0x80000000 / -1`) result publication.
- HI/LO read interlocks, replacement of an in-flight operation by a newer multiply/divide, and MTHI/MTLO abort behavior at the modeled level.

The timed model currently represents MULTU's fast class as an integer six cycles. A published PS1 measurement reports a small aggregate difference between MULTU and MULT for small RS over a batch of operations; the current integer-cycle model does not represent that sub-cycle average.

## Evidence and unresolved behavior

Primary/experimental references:
- https://psx.wiki/tests/mult-timing/ — measurements on SCPH-5501, including RS/RT sweeps, fixed division latency, and HI/LO operation interactions.
- https://psx.wiki/tests/cpu-core/ — independent CPU timing measurements and HI/LO interlock observations.
- https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/ — documented multiplier/divider timing classes and special results for division by zero.

There is a source discrepancy that must remain explicit: the PSX-SPX CPU specification describes a new multiply/divide operation as replacing an in-flight operation, while the PSX Wiki multiply/divide timing test page describes a second multiply as waiting for the first. The current implementation follows the replacement behavior and has a regression for it, but this interaction should not be called conclusively hardware-verified until the measurement methodology or additional console traces resolve the discrepancy.

The hardware can leave a partial value in the non-written HI/LO register when MTHI/MTLO aborts an in-flight multiply. The current implementation cancels the pending operation and applies the explicit register write, but does not emulate those undocumented/partially characterized intermediate side effects.

## Status

- [V] Signed and unsigned multiply latency classes are implemented from RS.
- [V] Fixed 36-cycle DIV/DIVU latency is implemented, including divide-by-zero cases.
- [V] Regression tests now exercise both RS-vs-RT independence and divide-by-zero timing.
- [V] Existing CI validates the earlier HI/LO timing implementation; the RS/RT and divide-by-zero latency regressions passed all four CI environments in workflow `50619921935`; the follow-up timed HI/LO result regressions are running in workflow `50620085726`.
- [R] Keep multiply/divide timing separate from claims of full R3000A pipeline or bus cycle accuracy.
- [H] Resolve the conflicting in-flight operation descriptions with a focused hardware test or a second independent measured implementation before changing the current replacement policy.
