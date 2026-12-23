# COP0 Debug Event Priority Audit

## Scope

Record the current NEMESIS ordering for overlapping PS1 COP0 debug events and
separate implementation behavior from hardware-qualified behavior. This audit
does not change CPU behavior.

## Verified reference behavior

- [V] The current PSX-SPX development CPU specification documents that a PC
  breakpoint matching the same opcode as a data breakpoint is handled first,
  before the opcode executes. When the opcode is retried, the data breakpoint
  can then occur.
- [V] The same reference documents the three-opcode PC-break status look-ahead
  associated with a data-break exception.
- [V] The reference describes trace breaks as occurring before the branch,
  jump, or call executes, and says the debug handler must disable trace before
  continuing.
- [V] The cited material does not specify the priority when a trace event and
  a PC breakpoint match the same control-transfer opcode, nor when a trace
  event and a data breakpoint coincide on one opcode.

Reference: PSX-SPX, CPU Specifications, COP0 Debug Registers:
https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/

## Current NEMESIS implementation order

[V] In `engine/src/mips/interpreter.cpp`, after instruction fetch/decode and
before instruction execution, the interpreter currently evaluates:

1. PC breakpoint on the current instruction.
2. Trace event for a decoded control-transfer instruction.
3. Data-address breakpoint for supported memory operations.
4. Normal instruction execution.

Consequences of the current code path:

- If a current-instruction PC breakpoint traps, the function returns before
  evaluating trace or data breakpoints.
- If the PC breakpoint is status-only, its flags are written first; trace is
  then evaluated using the updated DCIC value.
- If trace traps, the function returns before evaluating a data breakpoint.
- If trace is status-only, data-breakpoint evaluation can follow.
- The data-break path can additionally set DCIC.PC from the implemented
  three-address look-ahead comparator.

These are verified properties of the current implementation, not proof that
all overlapping-event priorities match the physical PS1.

## Qualification matrix

| Overlap | Current implementation | Hardware evidence |
|---|---|---|
| PC + data on same opcode | PC check precedes data check | [V] Explicitly documented by PSX-SPX |
| PC look-ahead + data | Data exception can include DCIC.PC | [V] Explicitly documented; implementation has bounded address look-ahead |
| PC + trace on same control-transfer opcode | PC check precedes trace check | [H] Priority not established by cited hardware reference |
| Trace + data on same control-transfer memory opcode | Trace check precedes data check | [H] Priority not established by cited hardware reference |
| Status-only PC + trapped trace | PC flags are written, then trace can trap | [V] Current code path; hardware interaction unqualified |
| Status-only trace + trapped data | Trace flags are written, then data can trap | [V] Current code path; hardware interaction unqualified |

## Required tests and implementation policy

- Do not change event ordering based solely on the current software order.
- Add isolated regression tests for each overlap only when the expected hardware
  outcome is supported by a reliable PS1-specific reference or hardware test.
- Until then, keep the current order explicitly documented as an implementation
  boundary rather than promoting it to a hardware-accuracy claim.
- When hardware evidence becomes available, test both TR=0 and TR=1 where
  meaningful, and verify DCIC flags, EPC, Cause.BD/BT, TAR, vector selection,
  and whether the instruction or memory access committed.

## Decision

No production change is justified by the available evidence. The current
PC-before-trace-before-data ordering remains in place, with simultaneous
PC/trace and trace/data priority marked as open hardware-qualification items.
