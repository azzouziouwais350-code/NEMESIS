# PlayStation COP0 register-access audit

Date: 2026-12-23

## Scope

This audit compares the interpreter's MFC0/MTC0 behavior with the PlayStation-specific COP0 register map. It distinguishes documented access modes from the separately characterized instruction outcome when software targets a read-only or non-existent register.

## PlayStation register map

The PSX-SPX COP0 specification lists these implemented registers and access modes:

| Register | Name | Documented access |
|---:|---|---|
| 3 | BPC | R/W |
| 5 | BDA | R/W |
| 6 | TAR | R |
| 7 | DCIC | R/W |
| 8 | BadVAddr | R |
| 9 | BDAM | R/W |
| 11 | BPCM | R/W |
| 12 | Status | R/W |
| 13 | Cause | R, except software interrupt bits 8–9 are R/W |
| 14 | EPC | R |
| 15 | PRID | R |

Registers not listed as implemented must not be treated as ordinary writable storage.

## Current implementation findings

[V] The interpreter's MTC0 path accepts writes only to BPC (3), BDA (5), DCIC (7), BDAM (9), BPCM (11), Status (12), and Cause (13). Cause writes are restricted to software interrupt pending bits 8–9. Documented unused Status and DCIC bit ranges are masked to zero.

[V] MTC0 writes to read-only TAR (6), BadVAddr (8), EPC (14), PRID (15), and N/A registers are ignored. Regression tests verify the TAR, BadVAddr, EPC, PRID and register-16 cases. These tests establish NEMESIS behavior; they do not by themselves prove the electrical behavior of every PS1 revision.

[V] MFC0 from COP0 registers 16–31 does not raise CpU and leaves the destination GPR unchanged without scheduling a delayed load, including user mode with CU0 clear. This follows the current PSX-SPX development-page description. Older PSX-SPX PDF material and PSX Wiki describe timing-dependent garbage values, so the reference discrepancy remains explicit; NEMESIS does not invent a speculative latch.

[V] Ordinary MFC0/MTC0 access to implemented registers 0–15 is subject to the interpreter's kernel/CU0 permission check. BC0F/BC0T have a separate PS1-specific CU0 rule, and are not covered by this ordinary transfer policy.

## Interpretation and unresolved behavior

A documented R/W or R-only classification establishes the intended software access mode, but does not independently describe all bus-level effects of an invalid write. NEMESIS currently ignores MTC0 writes to read-only and N/A registers, matching the current PS1-specific behavior model and regression suite. Physical-console corroboration would strengthen confidence in this policy.

The exact full writable-bit mask of Status and undocumented DCIC fields should not be inferred from generic MIPS R3000 documentation. The implementation masks only the PS1-specific unused ranges currently documented and preserves unknown writable DCIC bits 14–15.

## Decision

- [V] The generic sixteen-word COP0 storage array is not itself the register access policy; instruction execution enforces the PS1-specific write allowlist.
- [V] MTC0 read-only/N/A writes are ignored in the current interpreter and covered by focused tests.
- [V] COP0 registers 16–31 have special no-op transfer behavior, not ordinary storage semantics.
- [R] Preserve the explicit per-register write policy and update its tests alongside any future hardware-qualified change.
- [R] Keep unresolved reference conflicts visible; do not introduce a guessed garbage-value latch or undocumented write exception.
- [H] Hardware traces could further qualify read-only-write effects, Status masks and the exact behavior of the COP0 16–31 read window.

## References

1. PSX-SPX, CPU specifications, COP0 register summary and current `cop0r16-r31 - N/A` note:
   https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
   Primary PlayStation-specific source for the implemented register map, special non-existent register window, and debug-register semantics.

2. PSX Wiki, System Control Coprocessor:
   https://psx.wiki/hardware/cpu/cop0/
   Independent overview of the PS1 COP0 register set and debug-register purpose.

3. *MIPS R3000 Family Software Reference Manual*, Chapter 3:
   https://student.cs.uwaterloo.ca/~cs350/common/r3000-manual.pdf#page=37
   General R3000-family reference only; PlayStation-specific behavior takes precedence.

## Status

Audit refreshed on 2026-12-23 against the current branch implementation. It records the implemented MTC0 allowlist, ignored read-only/N/A writes, Status/DCIC masks, and the MFC0 16–31 no-op behavior. Regression coverage exists in `tests/test_mips_interpreter.cpp` and `tests/test_mips_exceptions.cpp`. Hardware corroboration remains a separate qualification task.
