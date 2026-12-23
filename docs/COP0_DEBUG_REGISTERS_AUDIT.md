# PlayStation COP0 debug-register audit

Date: 2026-12-23

## Scope

This audit compares the current NEMESIS MIPS interpreter with PlayStation-specific COP0 debug-register documentation. It covers register storage, breakpoint matching, debug exception entry, and the special DCIC store-discard behavior.

No production behavior is changed by this audit.

## Hardware reference findings

[V] The PS1 debug register set is:

| COP0 register | Name | Documented role |
|---:|---|---|
| 3 | BPC | Program-counter breakpoint value |
| 5 | BDA | Data-address breakpoint value |
| 6 | TAR | Target address captured for specific delay-slot exceptions; read-only |
| 7 | DCIC | Debug control and breakpoint status |
| 9 | BDAM | Data-address comparison mask |
| 11 | BPCM | Program-counter comparison mask |

[V] The documented address comparisons are:

- Program counter: `((PC XOR BPC) AND BPCM) == 0`.
- Data address: `((address XOR BDA) AND BDAM) == 0`.

[V] DCIC fields documented by PSX-SPX:

- Bits 0-5: debug/status flags (DB, PC, DA, read, write, trace).
- Bits 6-11: unused and read as zero.
- Bits 12-13: nonzero values suppress ordinary CPU stores. The documented behavior applies to SB, SH, SW, SWL and SWR, including RAM, scratchpad and tested I/O ports; it does not raise an exception. SWC2 is explicitly excluded.
- Bits 14-15: unknown/read-write; they are not the store-suppression control.
- Bits 16-22: unused and read as zero.
- Bit 23: debug enable for bits 24-31.
- Bits 24-30: program counter, data address, read, write, trace, kernel-segment and user-segment breakpoint controls.
- Bit 31: trap enable. With it clear, a breakpoint only sets status flags; with it set, the CPU enters the debug vector.

[V] A triggered COP0 debug breakpoint is distinct from the MIPS BREAK instruction:
- COP0 debug breakpoint vector: `0x80000040` when BEV=0, `0xBFC00140` when BEV=1.
- BREAK instruction: ordinary exception vector (`0x80000080` / `0xBFC00180`).
- Both use Cause.ExcCode 9, but the debug breakpoint records breakpoint context in DCIC and uses the debug vector.
- For PC/trace breaks, EPC identifies the instruction that has not yet executed. A PC break in a delay slot identifies the branch and sets BD.
- Data break EPC identifies the load/store instruction.

[V] TAR (COP0 register 6) is not generic writable storage on PS1. It is updated for a specific exception in a branch/jump delay slot when Cause.BD and Cause.BT are set, and contains the transfer destination.

## Current NEMESIS implementation findings

[V] The current branch has progressed beyond the initial audit. The following behavior is now present:

- MTC0 accepts BPC (3), BDA (5), DCIC (7), BDAM (9) and BPCM (11) as full-width writes.
- TAR (6) and EPC (14) are still accepted by the generic COP0 write path. This remains a known compatibility question; no hardware evidence has yet justified changing the behavior.
- DCIC unused-bit normalization is implemented for the documented unused ranges in the MTC0 Status/control path; writable-but-unknown DCIC bits 14-15 are deliberately not normalized.
- PC breakpoints are checked at the fetched-instruction boundary using BPC/BPCM, DE/PCE and KD/UD segment gating. TR selects debug exception entry versus status-only reporting.
- Data-address breakpoints are implemented for aligned LB/LBU/LH/LHU/LW/SB/SH/SW operations, using BDA/BDAM, DE/DAE and DR/DW with KD/UD gating. LWL/LWR/SWL/SWR data breakpoint matching remains deferred.
- Data-breakpoint checks run before synchronous access and before resumable internal RAM/scratchpad load sampling, avoiding duplicate device reads or publication of a trapped store.
- DCIC bits 12-13 suppress SB/SH/SW/SWL/SWR without exception entry. SWC2 is outside this path. Unit tests currently verify RAM behavior; scratchpad and I/O coverage still needs to be expanded.
- Trace-event detection covers decoded conditional branches and jumps/calls (including J, JAL, JR and JALR), before the control-transfer instruction executes. TR selects debug exception entry versus status-only reporting.
- General exceptions and COP0 debug exceptions use distinct staged exception classes and BEV-dependent vectors. Ordinary BREAK remains on the general exception path.
- Branch-delay metadata is retained through the delay-slot instruction. Cause.BT and TAR are staged for exceptions in a taken-branch delay slot.
- Focused tests cover PC/data breakpoints, status-only behavior, segment gating, privilege/address-error priority, trace on branches and jumps, store suppression, debug vectors, and selected delay-slot cases.

[H] The current interpreter checks PC breakpoint, then trace, then data-address breakpoint. This is the implementation's present ordering, not a hardware-qualified priority rule for simultaneous matches. Trace behavior inside a delay slot and simultaneous breakpoint interactions remain open qualification questions.

## Compatibility and correctness implications

[V] Merely storing BPC/BDA/DCIC/BDAM/BPCM values does not implement breakpoints. The current CPU can retain those values but does not act on them.

[V] This is observable beyond debugging tools: PSX-SPX documents games that use BPC, BDA and BDAM as hidden storage for LibCrypt-related data, and cheat devices that use COP0 breakpoints as boot hooks. Incorrectly normalizing or clearing unknown writable fields could therefore break software that uses these registers as storage.

[R] Preserve full-width storage for BPC, BDA, BDAM and BPCM until a PS1-specific write mask is established. Do not invent masks for them.

[R] Implement the debug path as a separate exception class/vector, not by changing the existing BREAK instruction behavior.

[R] Before implementing DCIC, model and test the documented bit-12/13 store suppression separately from breakpoint trap enable. The store suppression must cover the documented CPU store operations and must not accidentally suppress SWC2.

[R] Breakpoint checks must be integrated at architectural boundaries:
- PC break before executing the matching instruction;
- data break at the documented load/store boundary, with correct EPC/BD behavior;
- trace break on the documented control-transfer cases.

[H] The exact interaction among PC break, data break, trace break, delayed loads, the write buffer, DMA arbitration and deferred memory operations requires dedicated tests and may require more precise hardware traces.

## Work deliberately deferred

- No MTC0 write policy change for TAR/EPC: read-only classification does not alone prove whether a write is ignored or faults.
- No DCIC reserved-bit write mask: bits 14-15 are explicitly unknown and the documentation does not establish a complete write mask.
- No breakpoint execution implementation: the current interpreter's exception structure needs a separate debug exception path first.
- No attempt to emulate undocumented jump-redirection behavior. Current PSX-SPX documentation identifies bits 12-13 as store suppression and reports no confirmed load/jump redirection sequence.

## References

1. PSX-SPX, CPU Specifications, COP0 Debug Registers and exception vectors:
   https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
   Primary PS1-specific source for DCIC, BPC/BPCM, BDA/BDAM, breakpoint vectors, TAR and store suppression.

2. PSX Wiki, System Control Coprocessor:
   https://psx.wiki/hardware/cpu/cop0/
   Independent overview of the PS1 COP0 register map and debug-register purpose.

3. *Everything You Have Always Wanted to Know about the PlayStation*, COP0 breakpoint management:
   https://psx.arthus.net/docs/psone_hardware.pdf
   Secondary hardware overview; used as corroboration only where consistent with PSX-SPX.

## Status

Audit complete; documentation-only commit. No production code or existing test behavior changed.
