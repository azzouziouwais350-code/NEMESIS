# COP0 write-semantics audit: read-only registers

Date: 2026-12-23

## Scope

This audit isolates one unresolved point in the R3000A interpreter: what the PlayStation CPU does when software executes `MTC0` with a COP0 register that is documented as read-only.

This is not a claim of full COP0 or CPU hardware accuracy.

## Verified register properties

- [V] The PlayStation COP0 register table identifies register 8 (`BadVAddr`) as read-only.
- [V] The same table identifies register 15 (`PRId`) as read-only.
- [V] The PlayStation `Cause` register is read-only except for software interrupt pending bits 8 and 9.
- [V] The R3000 family manual describes `PRId` as a read-only register and defines `MTC0` as the instruction that loads a COP0 register from a GPR.
- [V] The cited documentation does **not** establish that an `MTC0` targeting a read-only register raises Reserved Instruction (RI), nor does it explicitly establish whether the write is ignored or has another implementation-specific effect.

## Current implementation

In `engine/src/mips/interpreter.cpp`, the current interpreter returns `StepResult::reserved_instruction` for `MTC0` targeting COP0 register 8 or 15.

In `tests/test_mips_interpreter.cpp`, the test added in commit `b61d17f` asserts that behavior.

The implementation and test are consistent with each other, but the result is not hardware-qualified by the sources listed below. A read-only register classification alone does not prove that the instruction encoding itself is reserved.

## Decision

- [V] Keep the existing behavior unchanged for now; changing CPU exception behavior without a reliable hardware reference would be speculative.
- [R] Treat the `MTC0 BadVAddr/PRId -> RI` rule as a provisional interpreter policy, not as verified R3000A hardware behavior.
- [R] Do not extend this rule to other read-only COP0 registers by analogy.
- [H] Resolve the behavior with a focused trace on real PlayStation hardware or a source that explicitly documents the effect of `MTC0` to these registers.
- [R] When evidence becomes available, update the implementation and regression test together, then validate Linux/GCC, Linux/Clang, and Windows/MSVC CI.

## References

1. *Everything You Have Always Wanted to Know about the PlayStation*, COP0 register table and Cause description:
   https://romhacking.it/upload/docs/%5B49%5DInsidePSx.pdf#page=19
   The table marks BadVAddr (8) and PRID (15) read-only and Cause (13) read-only; the Cause description separately identifies the software interrupt field.
   This document is community-authored and explicitly cautions that parts may be estimates, so it is used for the PlayStation-specific register map, not as proof of the write-fault behavior.

2. *MIPS R3000 Family Software Reference Manual*, Chapter 3:
   https://student.cs.uwaterloo.ca/~cs350/common/r3000-manual.pdf#page=37
   Defines `MTC0` as loading a COP0 register from a GPR and describes PRId as read-only. This is a general R3000-family reference; PlayStation-specific modifications still take precedence.

3. PSX Wiki, CPU instruction set:
   https://psx.wiki/hardware/cpu/instruction-set/
   Documents reserved-instruction handling for undefined/reserved opcodes. It does not establish that writing a read-only COP0 register through MTC0 is itself a reserved instruction.

## Status

Audit complete; no production code changed. The uncertainty is now recorded explicitly so future work does not silently convert a read-only property into an unsupported RI claim.
