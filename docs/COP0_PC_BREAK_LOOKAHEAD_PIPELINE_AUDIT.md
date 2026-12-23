# COP0 PC-break Look-ahead Pipeline Audit

## Scope

Qualify the PS1 COP0 behavior where a data-break exception can already include
DCIC.PC when a PC breakpoint matches one of the next three opcodes. This audit
focuses on what "next three opcodes" means when control flow changes inside
that window.

## Verified hardware references

- [V] The current PSX-SPX development CPU specification says that a data-break
  exception can report both data-break and PC-break status when BPC matches
  one of the next three opcodes, before execution reaches the PC-break address.
- [V] The same reference says that a PC breakpoint on the current instruction
  has priority over a data breakpoint on that same instruction.
- [V] The R3000A has a five-stage instruction pipeline and a one-instruction
  architectural branch delay slot. These facts alone do not specify which
  fetch addresses occupy the three look-ahead positions at the exact cycle
  when a load/store data breakpoint is recognized.
- [V] The current NEMESIS interpreter is instruction-at-a-time: each
  step_instruction_impl call fetches one word for state.pc() through the
  instruction cache, decodes it, checks breakpoints, then executes it.
  Control-flow effects update pc/next_pc at instruction retirement. CpuState
  retains the current PC, next PC, and delay-slot branch outcome/target, but
  it does not retain IF/ID/EX/MEM instruction addresses or decoded operand
  snapshots for three in-flight instructions.

## Current implementation boundary

The look-ahead comparator uses CpuState::next_pc() as its first candidate,
then checks that address and the following two word addresses. For an ordinary
instruction, next_pc is the sequential successor, so this is equivalent to
instruction_address + 4, +8 and +12. When the current instruction is a branch
delay slot, next_pc already contains the resolved branch target (or the
fall-through address for a not-taken branch); the comparator therefore follows
that known control-flow decision without fetching or decoding future opcodes.
It remains an address-only comparator and performs no additional memory reads,
cache fills, or cycle advancement.

This is still a deliberately bounded approximation. It handles a branch
whose delay-slot instruction is the current data access, because that branch
has already resolved. It does not prove the actual in-flight addresses when
an unexecuted branch or jump lies among the next three candidates. The
regression matrix covers ordinary +4, +8, +12 and a negative control at +16,
plus taken- and not-taken-branch delay-slot cases that verify the dynamic target and fall-through windows respectively. The resolved-control-transfer matrix now also covers BC0F (always taken) and BC0T (never taken), verifying that their delay-slot data breaks use the correct dynamic successor and preserve EPC, Cause.BD/BT, TAR, and DCIC.PC.

## Why speculative decoding is not an acceptable shortcut

- Fetching future words through the current memory interface can cause bus
  accesses, instruction-cache refills, bus faults, or cache-state changes.
- Decoding future branch instructions is insufficient to know their resolved
  targets. The branch condition depends on register values as observed in the
  appropriate pipeline stage, not necessarily the architectural register file
  at the time the earlier load/store is being retired.
- Reusing execute_instruction_impl for look-ahead would publish architectural
  effects, including GPR writes, delayed loads, HI/LO changes, COP0 writes, and
  branch scheduling. A separate side-effect-free pipeline model is required.
- A guessed branch-target formula without stage timing could report a PC flag
  for an address that was not in the hardware look-ahead window, or omit one
  that was.

## Required architecture before branch-aware implementation

1. Introduce explicit in-flight instruction metadata with stable instruction
   addresses and decoded operations. Keep it separate from architectural
   retirement state.
2. Capture source-register operands at the modeled decode/read stage, so
   branch outcomes are based on the correct pipeline snapshot.
3. Model branch resolution and delay-slot progression at documented pipeline
   stages. Redirect or flush younger fetch entries exactly once.
4. Evaluate the COP0 PC comparator against the actual in-flight address slots
   at the same modeled point where the data breakpoint is recognized.
5. Ensure exceptions, interrupts, debug-vector entry, bus stalls, instruction
   cache misses, and branch redirects preserve or flush the queue consistently.
6. Prove that look-ahead evaluation does not introduce extra bus transactions,
   cache refills, instruction side effects, or cycle advancement.
7. Add tests for branches and jumps at each position in the window, taken and
   not-taken conditional branches, delay-slot addresses, branch targets inside
   and outside the window, exceptions during stalls, and queue flush/restart.

## Decision

Do not extend the current sequential-address helper with ad-hoc branch decoding.
Keep the existing +4/+8/+12 slice explicitly qualified as straight-line only.
A branch-aware implementation belongs with a real instruction-pipeline model,
not with speculative reads inside the current instruction-at-a-time interpreter.

## References

- PSX-SPX, CPU Specifications, COP0 Debug Registers:
  https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
- MIPS R3000A five-stage pipeline and branch delay overview:
  https://cgi.cse.unsw.edu.au/~cs3231/doc/R3000.pdf
- PlayStation CPU architecture overview:
  https://www.copetti.org/writings/consoles/playstation/cpu/
