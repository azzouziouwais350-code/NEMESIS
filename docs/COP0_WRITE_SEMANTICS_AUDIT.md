# COP0 write-semantics audit: read-only registers

Date: 2026-12-23

## Scope

This audit records the current PlayStation-specific policy for MTC0 instructions that target read-only COP0 registers. It distinguishes the implemented emulator behavior from the remaining need for physical-console corroboration.

## Verified register properties

- [V] The PlayStation COP0 register table identifies TAR (6), BadVAddr (8), EPC (14) and PRID (15) as read-only.
- [V] Cause (13) is read-only except for software interrupt pending bits 8 and 9.
- [V] BPC (3), BDA (5), DCIC (7), BDAM (9), BPCM (11) and Status (12) are implemented writable registers.
- [V] The current PSX-SPX development page classifies registers 16–31 as N/A and specifies that writes are ignored; reads do not modify `rt`. Older PSX-SPX PDF material and PSX Wiki describe timing-dependent garbage reads, so the read behavior references conflict.

## Current implementation

In `engine/src/mips/interpreter.cpp`, MTC0 stages a COP0 write only for registers 3, 5, 7, 9, 11, 12 and 13. Writes to read-only registers 6, 8, 14 and 15 and to N/A register numbers are ignored. Cause writes affect only bits 8–9. The documented unused Status and DCIC bit ranges are masked.

Regression coverage in `tests/test_mips_interpreter.cpp` verifies ignored MTC0 writes to BadVAddr and PRID. `tests/test_mips_exceptions.cpp` additionally verifies ignored writes to TAR, BadVAddr, EPC, PRID and register 16, preserving the original COP0 values.

## Interpretation and remaining uncertainty

The PS1-specific register map establishes which registers are read-only, but a register's R-only label alone does not fully describe the physical bus response to MTC0. NEMESIS currently implements ignored writes as its explicit compatibility policy. The tests prove that the implementation is internally consistent; they are not physical-console measurements.

The generic R3000 family manual must not be used to infer a PS1 Reserved Instruction exception for MTC0 to a read-only register unless a PlayStation-specific source or hardware test explicitly supports that conclusion.

## Decision

- [V] The current interpreter ignores MTC0 writes to read-only and N/A COP0 registers.
- [V] Focused tests cover the four named read-only registers and an N/A register.
- [R] Preserve this policy unless stronger PS1-specific evidence contradicts it; update production code and tests together if the behavior changes.
- [R] Do not describe the ignored-write behavior as physical-hardware proven solely because the regression tests pass.
- [H] A focused trace on real PlayStation hardware or a trusted instruction-level test suite could further qualify the behavior.

## References

1. PSX-SPX, CPU specifications, COP0 register summary and current `cop0r16-r31 - N/A` note:
   https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
   Primary PlayStation-specific source for the register map and the special non-existent register window.

2. PSX Wiki, System Control Coprocessor:
   https://psx.wiki/hardware/cpu/cop0/
   Independent overview of the PS1 COP0 register set.

3. *MIPS R3000 Family Software Reference Manual*, Chapter 3:
   https://student.cs.uwaterloo.ca/~cs350/common/r3000-manual.pdf#page=37
   General R3000-family reference. It does not override PlayStation-specific behavior.

## Status

Audit refreshed on 2026-12-23 against the current interpreter and regression tests. The previous statement that MTC0 to BadVAddr/PRID raises RI was stale and has been removed. The current ignored-write policy is implemented and tested, with physical-hardware corroboration still open.
