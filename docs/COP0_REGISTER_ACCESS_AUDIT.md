# PlayStation COP0 register-access audit

Date: 2026-12-23

## Scope

This audit compares the current MTC0 implementation with the PlayStation-specific COP0 register access map. It records observable mismatches without guessing how writes to read-only registers are electrically handled.

## PlayStation register map

The PSX-SPX COP0 specification lists these implemented registers and access modes:

| Register | Name | Documented access |
|---:|---|---|
| 3 | BPC | R/W |
| 5 | BDA | R/W |
| 6 | TAR | R |
| 7 | DCIC | R/W |
| 8 | BadA / BadVAddr | R |
| 9 | BDAM | R/W |
| 11 | BPCM | R/W |
| 12 | SR | R/W |
| 13 | Cause | R, except software interrupt bits 8–9 are R/W |
| 14 | EPC | R |
| 15 | PRID | R |

Registers not listed as implemented should not be assumed to behave like ordinary writable storage.

## Current implementation findings

[V] The interpreter's MTC0 path currently:
- returns `reserved_instruction` for registers 8 and 15;
- masks Cause writes to bits 8–9;
- accepts writes to other COP0 register numbers, including TAR (6) and EPC (14), by storing the source value in the generic COP0 state array;
- writes the full source value to SR (12), without an explicit PS1-specific writable-bit mask.

[V] The CPU state stores sixteen generic COP0 words. That storage model alone does not enforce the PlayStation register access map.

## Interpretation and unresolved behavior

A documented R (read-only) access mode establishes that software must not rely on modifying the register. It does **not**, by itself, establish what the CPU does if MTC0 targets it. The available PlayStation references do not clearly state whether such writes are ignored, cause RI, or have another implementation-specific effect.

Similarly, the general R3000 family manual identifies the SR TS bit as read-only, while PlayStation-specific references describe TS as unused/zero on the console. The exact write masking of the complete PS1 SR should be based on a PS1-specific source or hardware test, not copied blindly from a generic R3000 implementation.

The earlier `COP0_WRITE_SEMANTICS_AUDIT.md` covers the narrower BadVAddr/PRID question. This document broadens the inventory and records additional gaps.

## Decision

- [V] The current implementation is not yet a complete model of the documented PS1 COP0 access map.
- [R] Do not treat every read-only register write as a reserved instruction without direct evidence.
- [R] Do not silently accept writes to TAR/EPC as hardware-accurate merely because the generic state array can store them.
- [R] Next implementation work should introduce explicit PS1 COP0 register access policy, but only after each write outcome is established: writable, bit-masked, ignored, or exception.
- [H] A focused hardware test or a trusted instruction-level test suite may resolve the remaining write outcomes. Until then, preserve the current behavior and label it provisional.

## References

1. PSX-SPX, CPU specifications, COP0 register summary and exception handling:
   https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
   This is the primary PlayStation-specific access map used for the table above.

2. PSX Wiki, System Control Coprocessor:
   https://psx.wiki/hardware/cpu/cop0/
   Independent reference for the PS1 COP0 register set, Cause writable bits, and SR layout.

3. MIPS R3000 Family Software Reference Manual, Chapter 3:
   https://student.cs.uwaterloo.ca/~cs350/common/r3000-manual.pdf#page=37
   General R3000-family reference. It identifies PRId as read-only and TS as read-only, but PS1-specific differences must take precedence.

## Status

Audit complete; no production code changed. This records the register-map mismatch and prevents undocumented read-only write behavior from being mistaken for a verified CPU exception rule.
