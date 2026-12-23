# COP0 Debug Exception Integration Design

## Status

Implementation is progressing on `feature/r3000a-multiply-divide`; the latest COP0 store-discard regression-test commit (`54bd14b`) is CI-validated on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

[V] The current branch now has:
- explicit general/debug exception classes and BEV-dependent debug vectors;
- atomic DCIC debug-status publication on debug exception entry;
- PC breakpoint matching using BPC/BPCM, DE/PCE and KD/UD;
- data-address breakpoint matching for aligned LB/LBU/LH/LHU/LW/SB/SH/SW operations;
- DCIC bits 12-13 store-discard behavior for SB/SH/SW/SWL/SWR, independent of debug trap entry;
- trace-event detection for conditional branches, jumps and calls using DE/TE and KD/UD, with TR trap-vs-status-only behavior;
- data-breakpoint read/write status flags, TR trap-vs-status-only behavior, and KD/UD segment gating;
- PS1-specific MTC0 behavior: writes to read-only/N/A registers are ignored. The current PSX-SPX development page documents that MFC0/MTC0 accesses to COP0 registers 16-31 bypass CU0 gating; MFC0 leaves `rt` unchanged without a delayed load and MTC0 writes are ignored. Older PSX-SPX PDF/PSX Wiki text conflicts by describing garbage values, so the current maintained page is preferred;
- the current PSX-SPX development page describes COP0 registers 16-31 as N/A: MFC0 leaves `rt` unchanged without a delayed load and MTC0 is ignored. The interpreter now follows that behavior. Older PSX-SPX PDF/PSX Wiki text conflicts by describing garbage values, so the current maintained page is preferred and no speculative latch is implemented;
- privilege/address-error priority before data-breakpoint handling;
- breakpoint checks before synchronous memory access and before resumable internal RAM/scratchpad loads;
- branch-delay metadata retained through the delay-slot instruction;
- Cause.BT and COP0 TAR updates for exceptions in taken-branch delay slots;
- LWC0/SWC0 are decoded as unsupported PS1 COP0 memory transfers and raise CpU (CE=0) regardless of CU0 or privilege mode, without touching guest memory;
- BC0F/BC0T execution: CU0 is mandatory even in kernel mode; the PS1 COP0 condition input is hardwired false, so BC0F always branches and BC0T never branches, with the delay slot executed in both cases;
- tests for trapped/non-trapped PC breakpoints, data reads/writes, status-only behavior, user-mode address-error priority, taken-branch delay slots ordinary BREAK separation, and BC0F/BC0T decode, delay-slot and CU0 exception behavior.

Data breakpoints for LWL/LWR/SWL/SWR remain deliberately deferred pending address-lane qualification. Trace detection is implemented for decoded conditional branches and jump instructions, including J, JAL, JR and JALR. Tests verify that a trapped trace event prevents the instruction from committing its link register. Trace events inside a delay slot still need hardware-qualified coverage. Store-discard behavior is implemented for the five ordinary CPU store operations; SWC2 is intentionally outside this path. The latest test and production-build CI matrix for commit `54bd14b` passed on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. Store-discard regression coverage includes RAM, scratchpad and GPU GP0 suppression, plus a GP0 control write with suppression disabled.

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

Data breakpoints must be checked at the memory-operation boundary using the effective address and access direction. Trace events and their delay-slot interactions need separate tests.

The existing deferred-load and W-buffer paths impose additional ordering requirements:
- a data breakpoint must not cause a memory read/write to happen twice;
- no exception may replace a suspended external-bus transaction before its ownership is resolved;
- sampled deferred loads must retain their exactly-once sampling guarantee;
- store suppression (DCIC bits 12-13) must be implemented independently from debug-vector entry and must not be mistaken for a breakpoint trap.

## Hardware-evidence limits

The implementation should follow the PS1-specific COP0 documentation captured in the audit. Do not import generic MIPS R3000 assumptions where the PS1 documentation differs. In particular:
- do not treat DCIC bits 12-13 as jump redirection; the current PS1 reference describes ordinary CPU-store suppression;
- do not mask writable-but-unknown DCIC bits 14-15;
- do not assume TAR is generally writable;
- do not change the existing EPC/TAR behavior until the debug-exception rules are represented and tested explicitly.

## Open hardware-qualification questions

The PS1-specific CPU reference describes TE as a trace break on branch, jump and call instructions, whether taken or not. It also documents that a PC breakpoint on a delay-slot instruction reports the branch address in EPC and sets Cause.BD. The available reference does not establish a complete priority order for simultaneous PC, trace and data-break events, nor does it fully specify all interactions between trace detection and delay-slot bookkeeping.

Until hardware traces or stronger primary documentation are available:

- Do not invent a priority between simultaneous PC, trace and data-address matches.
- Do not infer that a delay-slot instruction itself generates a separate trace event merely because its parent branch was traced.
- Keep the currently tested pre-execution trace check explicit and isolated.
- Add tests for a priority rule only after its hardware semantics are established; otherwise document the case as unresolved.

These are qualification gaps, not evidence that the current tested behavior is incorrect.

## Current acceptance criteria

The implemented PC-breakpoint, data-breakpoint, trace-event and ordinary-store-discard slices have focused regression coverage. The latest branch head has passed the three-platform CI matrix, including production builds with tests disabled. Remaining work is hardware qualification of trace behavior in delay slots, simultaneous breakpoint priority, merge-operation data-breakpoint semantics, and the conflicting older descriptions of MFC0 behavior for COP0 registers 16-31. BC0F/BC0T have an initial implementation based on the current PSX-SPX description, with CU0 and delay-slot regression coverage. LWC0/SWC0 have explicit CpU handling and regression coverage for kernel/user mode with CU0 both enabled and disabled. COP0 command opcodes now decode the low five command bits as documented: TLB commands 01/02/06/08 remain RI, RFE is command 10 (ignoring bit 5), and all other command values are no-ops. Unused COP0 transfer encodings are no-ops when CU0 is enabled; rs=0Ch is treated as the BC0F/BC0T alias. The resulting branch head `ab88e71` passed the complete Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC CI matrix, including production builds with tests disabled. MTC0 ignored-write behavior for read-only/N/A registers and CU0 bypass for COP0 registers 16-31 now have regression coverage, but still merit hardware corroboration. Store suppression remains an independent memory-side effect control.
