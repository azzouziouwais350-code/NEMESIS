# COP0 Debug Exception Integration Design

## Status

Implementation is progressing on `feature/r3000a-multiply-divide`. The latest branch head at this audit update is `13b909d`; its documentation-only CI run is validated on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. The preceding CPU regression commit `8074cb5` is also validated on all three required configurations.

[V] The current branch now has:
- explicit general/debug exception classes and BEV-dependent debug vectors;
- atomic DCIC debug-status publication on debug exception entry;
- PC breakpoint matching using BPC/BPCM, DE/PCE and KD/UD;
- data-address breakpoint matching for aligned LB/LBU/LH/LHU/LW/SB/SH/SW operations;
- DCIC bits 12-13 store-discard behavior for SB/SH/SW/SWL/SWR, independent of debug trap entry;
- trace-event detection for conditional branches, jumps and calls using DE/TE and KD/UD, with TR trap-vs-status-only behavior;
- data-breakpoint read/write status flags, TR trap-vs-status-only behavior, and KD/UD segment gating;
- PS1-specific MTC0 behavior: writes to read-only/N/A registers are ignored. The current PSX-SPX development page documents that MFC0/MTC0 accesses to COP0 registers 16-31 bypass CU0 gating; MFC0 leaves `rt` unchanged without a delayed load and MTC0 writes are ignored. Older PSX-SPX PDF/PSX Wiki text conflicts by describing garbage values, so the current maintained page is preferred;
- privilege/address-error priority before data-breakpoint handling;
- breakpoint checks before synchronous memory access and before resumable internal RAM/scratchpad loads;
- branch-delay metadata retained through the delay-slot instruction;
- Cause.BT and COP0 TAR updates for exceptions in taken-branch delay slots;
- LWC0/SWC0 are decoded as unsupported PS1 COP0 memory transfers and raise CpU (CE=0) regardless of CU0 or privilege mode, without touching guest memory;
- BC0F/BC0T execution: CU0 is mandatory even in kernel mode; the PS1 COP0 condition input is hardwired false, so BC0F always branches and BC0T never branches, with the delay slot executed in both cases;
- tests for trapped/non-trapped PC breakpoints, data reads/writes, status-only behavior, user-mode address-error priority, taken-branch delay slots ordinary BREAK separation, and BC0F/BC0T decode, delay-slot and CU0 exception behavior.

Data breakpoints for LWL/LWR/SWL/SWR remain deliberately deferred pending address-lane qualification. Trace detection is implemented for decoded conditional branches and jump instructions, including J, JAL, JR and JALR. Tests verify that a trapped trace event prevents the instruction from committing its link register. Trace events inside a delay slot still need hardware-qualified coverage. Store-discard behavior is implemented for the five ordinary CPU store operations; SWC2 is intentionally outside this path. The store-discard implementation and regression matrix passed on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. Subsequent CPU and documentation commits continue to use that required three-platform CI matrix. Store-discard regression coverage includes RAM, scratchpad and GPU GP0 suppression, plus a GP0 control write with suppression disabled.

The preceding `COP0_DEBUG_REGISTERS_AUDIT.md` records the PS1 COP0 debug-register map and the hardware-evidence limits. The MFC0 user-mode access window for COP0 registers 16-31 and ignored MTC0 writes to read-only/N/A registers are covered by regression tests and the latest three-platform CI run. MTC0 writes to registers 16-31 are ignored, following the current PSX-SPX development page; older reference descriptions conflict.

## Verified implementation constraints

- `ExceptionCode::breakpoint` is currently the ordinary MIPS BREAK exception (ExcCode 9).
- Ordinary `raise_exception` uses the general exception vector; staged debug exceptions use the dedicated debug vector.
- `CpuInstructionException` now carries an explicit class, DCIC status flags, branch-taken state and optional TAR update.
- `stage_cpu_instruction_exception` derives EPC/BD from captured instruction context and validates branch-taken metadata against delay-slot state.
- `apply_cpu_instruction_exception` validates class, vector, Cause.BD/BT and TAR consistency before mutating architectural state.
- The interpreter reports an ordinary BREAK through `StepResult::breakpoint_exception`; exception dispatch later maps it to ExcCode 9.

## Required distinction

The PS1 debug exception is not interchangeable with the ordinary BREAK instruction, even though both report ExcCode 9.

| Exception class | BEV=0 vector | BEV=1 vector | Trigger |
|---|---:|---:|---|
| General exception (including BREAK) | `0x80000080` | `0xBFC00180` | Normal exception path |
| COP0 debug exception | `0x80000040` | `0xBFC00140` | Enabled debug event with DCIC.TR set |

The implementation must represent the exception class explicitly. It must not infer the debug vector from ExcCode 9, because that would incorrectly redirect ordinary BREAK instructions.

## Proposed implementation sequence

### 1. Extend the staged exception representation

An explicit exception-vector/class discriminator was added to `CpuInstructionException`, defaulting to the existing general-exception class. The staged record carries captured instruction PC, delay-slot state, old Status/Cause, debug status effects and verified branch-target metadata.

Do not encode a debug exception as a magic vector alone: validation must be able to prove that the vector is consistent with the class and BEV state.

### 2. Keep exception staging and application atomic

Class-aware staging and atomic application are implemented. The application path validates all fields before the first state write:
- supported exception class and ExcCode;
- BEV-dependent vector for that class;
- EPC and Cause.BD consistency with the captured delay-slot metadata;
- permitted BadVAddr updates;
- class-specific DCIC/TAR effects;
- pending-load cancellation rules.

A malformed debug record must remain an atomic no-op, just like a malformed general exception record.

### 3. Preserve ordinary BREAK semantics

The `Operation::breakpoint` execution result must continue to stage a *general* exception. Add a regression assertion that BREAK with BEV clear and set still uses the general vector, not the debug vector.

### 4. Add direct exception-entry tests before breakpoint detection

Test both BEV states for debug exception vector selection, and test general BREAK separately. Also cover:
- exception in a branch delay slot (EPC points to the branch; Cause.BD is set);
- non-delay-slot exception (EPC points to the current instruction; Cause.BD is clear);
- preservation of Cause interrupt-pending bits;
- correct Status mode-stack shift;
- verified DCIC debug status flag updates;
- TAR behavior only for the documented branch-delay/BT case;
- rejection of malformed class/vector combinations without partial state mutation.

Do not assert undocumented TAR values or clear unknown DCIC bits.

### 5. PC breakpoint integration

PC breakpoint detection is implemented at the fetched-instruction boundary, before opcode execution. Tests cover trapped and non-trapped matches, segment gating and delay-slot entry. The delay-slot exception path also records Cause.BT and TAR when the originating branch was taken.

### 6. Remaining debug events

Data-address breakpoints are implemented for aligned LB/LBU/LH/LHU/LW/SB/SH/SW operations. LWL/LWR/SWL/SWR remain excluded pending qualification of the address/lane semantics. Trace detection is implemented for decoded conditional branches and jumps/calls, including J/JAL/JR/JALR; trace behavior involving delay-slot instructions and simultaneous debug events remains unqualified.

The implementation preserves the existing deferred-load and W-buffer ordering requirements:
- a trapped data access must not cause a memory read/write to happen twice;
- no exception may replace a suspended external-bus transaction before its ownership is resolved;
- sampled deferred loads retain their exactly-once sampling guarantee;
- store suppression (DCIC bits 12-13) is independent of debug-vector entry and does not act as a breakpoint trap.

The unresolved merge-operation BDA comparator question is tracked separately in [COP0_MERGE_DATA_BREAKPOINT_AUDIT.md](COP0_MERGE_DATA_BREAKPOINT_AUDIT.md). Do not implement LWL/LWR/SWL/SWR data breaks based only on the aligned memory transaction address.

## Hardware-evidence limits

The implementation should follow the PS1-specific COP0 documentation captured in the audit. Do not import generic MIPS R3000 assumptions where the PS1 documentation differs. In particular:
- do not treat DCIC bits 12-13 as jump redirection; the current PS1 reference describes ordinary CPU-store suppression;
- do not mask writable-but-unknown DCIC bits 14-15;
- do not assume TAR is generally writable;
- do not change the existing EPC/TAR behavior until the debug-exception rules are represented and tested explicitly.

## Open hardware-qualification questions

The current PSX-SPX CPU reference provides a more specific PC/data-break interaction than the earlier audit captured:

- [V] If a PC breakpoint and data breakpoint match the same instruction, the PC breakpoint occurs first, before the instruction executes. When the instruction is retried, the data breakpoint can then occur.
- [V] If the PC breakpoint is on one of the next three opcodes after a data-access instruction, the data-break exception can already report both corresponding DCIC status flags, even though execution has not yet reached the PC-break address. If the handler disables only the data breakpoint and returns, the later PC breakpoint still occurs at its instruction.
- [V] The reference says PC and trace breaks report the instruction that caused the break before it executes; a PC breakpoint in a delay slot reports the branch address in EPC and sets Cause.BD.
- [V] The three-opcode status look-ahead is implemented as an address-comparator check when a data breakpoint matches. The current slice checks the next three sequential address slots (+4, +8, +12) and adds DCIC.PC to the data-break status before debug exception entry. It does not fetch/decode those instructions or touch memory.
- [V] Regression coverage checks each of the three documented distances and a fourth-address negative control. The check is intentionally independent of I-cache refill behavior, so cached and uncached instruction fetches share the same comparator semantics.
- [H] This first slice assumes a straight-line fetch window. A branch/jump in those three slots may redirect the actual in-flight opcode addresses; that pipeline interaction is not modeled or claimed as hardware-accurate yet. It remains a qualification task before calling the look-ahead complete.
- [V] The reference does not define the complete priority/order for simultaneous PC and trace matches, nor whether a delay-slot instruction itself generates a separate trace event.

Until hardware traces or stronger primary documentation are available:

- Preserve the documented same-instruction PC-before-data ordering; do not generalize it into a guessed PC-versus-trace priority.
- Do not infer that a delay-slot instruction itself generates a separate trace event merely because its parent branch was traced.
- Keep the currently tested pre-execution trace check explicit and isolated.
- Keep the three-opcode PC-break look-ahead limited to address comparison; do not turn it into speculative instruction fetch.
- Add tests for unresolved trace/delay-slot combinations only after their hardware semantics are established.

Primary reference: PSX-SPX, CPU Specifications, COP0 Debug Registers, especially the PC/data interaction and trace notes: https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/ (lines 974–978). These are qualification gaps, not evidence that the current tested behavior is incorrect.

## Current acceptance criteria

The implemented PC-breakpoint, aligned data-breakpoint, trace-event and ordinary-store-discard slices have focused regression coverage. Remaining qualification work is: (1) branch/jump redirection within the three-opcode PC-break look-ahead window; (2) trace behavior in delay slots and PC-versus-trace priority; and (3) merge-operation data-breakpoint address/lane semantics for LWL/LWR/SWL/SWR. The three-opcode PC-breakpoint look-ahead/status interaction has a focused regression matrix for distances +4, +8, +12 and a +16 negative control. The documented same-instruction PC-before-data ordering is captured above and now has a direct regression test: simultaneous PC/data match traps the PC breakpoint first; after PCE is disabled and the instruction is retried, the data breakpoint traps before the load publishes a result. The current PSX-SPX development page specifies that MFC0 from COP0 registers 16-31 leaves `rt` unchanged without a delayed load; NEMESIS implements and tests that behavior. Older PSX-SPX PDF and PSX Wiki material describes timing-dependent garbage values, so the discrepancy between references remains documented rather than emulated speculatively. BC0F/BC0T implement the documented always-false condition input, CU0 gating and delay slot. LWC0/SWC0 explicitly raise CpU. COP0 command decoding uses the low five command bits: TLB commands 01/02/06/08 remain RI, command 10 is RFE (bit 5 ignored), and other command values are no-ops. Unused transfer encodings are inert when CU0 is available; rs=0Ch aliases BC0F/BC0T. The latest branch head and its three-platform CI result should be recorded in the repository release/CI metadata, not hard-coded here.
