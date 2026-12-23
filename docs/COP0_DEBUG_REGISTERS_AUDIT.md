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
- Bits 12-13: nonzero values suppress ordinary CPU stores. The documented behavior applies to SB, SH, SW, SWL and SWR, including RAM, scratchpad and I/O ports; it does not raise an exception. SWC2 is explicitly excluded.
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

[V] The PS1 does not implement usable COP0 load/store transfers. LWC0 and SWC0 encodings raise Coprocessor Unusable (CpU, ExcCode 11, CE=0), rather than Reserved Instruction. They do not perform a guest-memory access.

[V] The current branch has progressed beyond the initial audit. The following behavior is now present:

- MTC0 accepts BPC (3), BDA (5), DCIC (7), BDAM (9) and BPCM (11) as full-width writes.
- MTC0 accepts only BPC (3), BDA (5), DCIC (7), BDAM (9), BPCM (11), Status (12) and Cause (13). Writes to read-only TAR (6), BadVAddr (8), EPC (14), PRID (15), and N/A registers are ignored. Focused interpreter and exception tests verify ignored writes to TAR, BadVAddr, EPC, PRID and register 16. The exact electrical behavior of read-only writes still deserves hardware corroboration; the current ignored-write rule follows the maintained PS1-specific reference and tested compatibility policy.
- MTC0 Status masks the documented unused ranges (bits 6-7, 20-21 and 23-27) to zero; MTC0 DCIC masks unused ranges (bits 6-11 and 16-22) to zero. Writable-but-unknown DCIC bits 14-15 are deliberately preserved.
- MTC0 writes to read-only COP0 registers (TAR, BadVaddr, EPC, PRID) and N/A registers are ignored rather than raising Reserved Instruction; regression tests cover these cases, including COP0 register 16.
- COP0 access privilege gating distinguishes registers 0-15 from the PS1 non-existent register window 16-31. The current PSX-SPX development page documents that MFC0/MTC0 accesses there bypass CU0 gating in user mode; MFC0 leaves `rt` unchanged without a delayed load, and MTC0 writes are ignored. Older PSX-SPX PDF material and PSX Wiki describe timing-dependent garbage values, so the references conflict; the current development page is treated as the more recently maintained specification. Tests cover user-mode access without CU0.
- PC breakpoints are checked at the fetched-instruction boundary using BPC/BPCM, DE/PCE and KD/UD segment gating. TR selects debug exception entry versus status-only reporting.
- Data-address breakpoints are implemented for aligned LB/LBU/LH/LHU/LW/SB/SH/SW operations, using BDA/BDAM, DE/DAE and DR/DW with KD/UD gating. LWL/LWR/SWL/SWR data breakpoint matching remains deferred. The current PSX-SPX rule compares an `addr` value against BDA/BDAM, while its merge-operation section says LWL/LWR/SWL/SWR force-align the memory address and use byte lanes; it does not identify which address signal feeds the breakpoint comparator for these operations.
- Data-breakpoint checks run before synchronous access and before resumable internal RAM/scratchpad load sampling, avoiding duplicate device reads or publication of a trapped store.
- DCIC bits 12-13 suppress SB/SH/SW/SWL/SWR without exception entry. SWC2 is outside this path. Regression tests verify RAM, scratchpad and GPU GP0 behavior; the GP0 control case confirms that normal writes still occur when suppression is disabled.
- MTC0 DCIC writes clear unused bits 6-11 and 16-22 while preserving the undocumented writable bits 14-15. A focused regression test covers the mask.
- Trace-event detection covers decoded conditional branches and jumps/calls (including J, JAL, JR and JALR), before the control-transfer instruction executes. TR selects debug exception entry versus status-only reporting.
- LWC0/SWC0 are explicitly decoded and raise CpU independently of CU0 and privilege mode; focused tests verify CE=0 and that no effective-address memory access occurs.
- COP0 command decoding follows the PS1-specific low-five-bit rule: TLB commands 01/02/06/08 remain RI, command 10 is RFE, and other command values are inert. Unused COP0 transfer encodings are also inert when CU0 is available; rs=0Ch is accepted as the BC0F/BC0T alias.
- BC0F/BC0T are decoded and executed. The PS1 COP0 condition input is always false: BC0F always branches, BC0T never branches, and both execute the delay slot. RT bit 1 is ignored. Both require Status.CU0 even in kernel mode; with CU0 clear they raise Coprocessor Unusable (CE=0).
- General exceptions and COP0 debug exceptions use distinct staged exception classes and BEV-dependent vectors. Ordinary BREAK remains on the general exception path.
- Branch-delay metadata is retained through the delay-slot instruction. Cause.BT and TAR are staged for exceptions in a taken-branch delay slot.
- Focused tests cover PC/data breakpoints, status-only behavior, segment gating, privilege/address-error priority, trace on branches and jumps, BC0F/BC0T behavior and CU0 faults, LWC0/SWC0 CpU behavior, store suppression, debug vectors, and selected delay-slot cases.

[H] The current interpreter checks PC breakpoint, then trace, then data-address breakpoint. This is the implementation's present ordering, not a hardware-qualified priority rule for simultaneous matches. Trace behavior inside a delay slot and simultaneous breakpoint interactions remain open qualification questions.

## Compatibility and correctness implications

[V] The debug-register implementation is now functional for the documented first slices, but this does not establish complete PS1 debug-hardware fidelity. The supported instruction set and known gaps are listed above. The current COP0 16-31 read behavior preserves `rt` and schedules no load, following the current PSX-SPX development page; older reference material conflicts.

[V] PSX-SPX documents uses of BPC, BDA and BDAM as hidden storage for LibCrypt-related data, and cheat devices use COP0 breakpoints as boot hooks. Incorrectly normalizing or clearing unknown writable fields could therefore break software that uses these registers as storage.

[R] Preserve full-width storage for BPC, BDA, BDAM and BPCM until a PS1-specific write mask is established. Do not invent masks for them.

[R] Keep ordinary BREAK separate from COP0 debug exception entry. Both report ExcCode 9, but their exception vectors and DCIC effects differ.

[R] Keep DCIC bits 12-13 store suppression independent of debug trap enable. Maintain coverage for SB/SH/SW/SWL/SWR and ensure SWC2 remains outside this path.

[H] The current implementation order for simultaneous PC, trace and data matches is not a complete hardware-qualified priority model. PSX-SPX does describe specific PC/data interactions (PC break before the instruction, then data break on re-execution; a nearby PC break may already set its status flag when a data break occurs), but does not establish a general priority involving trace. Additional qualification is needed before asserting broader priority rules. For LWL/LWR/SWL/SWR, the unresolved question is whether BDA/BDAM compare the original effective address, the forced-aligned word address, or individual active byte lanes; no implementation assumption should be promoted to hardware fact without evidence.

## References

1. PSX-SPX, CPU Specifications, COP0 register summary and current `cop0r16-r31 - N/A` note, plus COP0 debug registers and exception vectors:
   https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
   Primary PS1-specific source for DCIC, BPC/BPCM, BDA/BDAM, breakpoint vectors, TAR and store suppression.

2. PSX Wiki, System Control Coprocessor:
   https://psx.wiki/hardware/cpu/cop0/
   Independent overview of the PS1 COP0 register map and debug-register purpose.

3. *Everything You Have Always Wanted to Know about the PlayStation*, COP0 breakpoint management:
   https://psx.arthus.net/docs/psone_hardware.pdf
   Secondary hardware overview; used as corroboration only where consistent with PSX-SPX.

## Status

Audit refreshed on 2026-12-23 to reflect the current branch implementation. This document records implementation findings and unresolved hardware-qualification questions; CI status is tracked by the corresponding GitHub Actions runs rather than by a hard-coded branch SHA. Regression coverage includes DCIC unused-bit masking, ordinary-store suppression, ignored MTC0 writes to read-only/N/A registers, user-mode access to COP0 registers 16-31, BC0F/BC0T, LWC0/SWC0, COP0 command decoding, PC/data breakpoints and trace detection. MFC0 reads from COP0 registers 16-31 preserve `rt` without scheduling a delayed load, following the current PSX-SPX development page. Older PSX-SPX PDF material and PSX Wiki describe timing-dependent garbage values; the implementation follows the current development page and does not speculate about a garbage-value latch.
