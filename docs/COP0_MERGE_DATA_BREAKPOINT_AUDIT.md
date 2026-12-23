# COP0 Merge-Operation Data Breakpoint Audit

## Scope

Determine the address that the PS1 COP0 BDA/BDAM comparator observes for LWL/LWR/SWL/SWR before enabling data breakpoints for those instructions.

## Verified behavior and current implementation

- [V] The PSX-SPX CPU specification documents LWL/LWR/SWL/SWR as unaligned word operations. Their byte fragments depend on the low two bits of the effective address, and the CPU has four separate byte-access signals.
- [V] The same PSX-specific reference defines the BDA comparator as `((address XOR BDA) AND BDAM) == 0`, but does not state explicitly whether merge operations present their original effective address, aligned word address, or active byte lanes to this comparator.
- [V] NEMESIS computes `address = rs + sign_extended_immediate`, `aligned_address = address & ~3`, and `offset = address & 3`.
- [V] NEMESIS LWL/LWR read the aligned word and merge the selected bytes into the destination register. SWL/SWR generate a byte-enable mask and write to the aligned word address.
- [V] The current COP0 data-breakpoint helper deliberately supports only LB/LBU/LH/LHU/LW/SB/SH/SW. It does not claim support for merge operations.

## Unresolved comparator hypotheses

These alternatives must remain hypotheses until supported by PS1-specific hardware evidence:

1. Effective-address comparison: BDA sees the original unaligned virtual address (`rs + immediate`).
2. Aligned-word comparison: BDA sees the aligned word address used by the memory transaction.
3. Active-lane comparison: BDA compares one or more byte addresses selected by the merge operation's byte-enable signals.

The bus transaction address and the COP0 comparator tap need not be the same. An emulator's internal memory helper is not evidence of the physical comparator input.

## Required characterization matrix

For each of LWL, LWR, SWL and SWR, characterize effective-address offsets 0, 1, 2 and 3. For each case, configure independent BDA/BDAM matches for:

- the exact effective address;
- the aligned word address;
- each byte lane selected by the operation;
- each adjacent lane not selected by the operation.

Record the resulting DCIC flags, EPC, Cause.BD, and whether the memory transaction occurred. For stores, record the physical bus address and byte enable mask. For loads, verify that a trapped operation does not sample the memory source or publish a delayed GPR result.

Repeat the cases for KUSEG and KSEG0/KSEG1 address aliases with the matching UD/KD gates, and verify user-mode address-error priority.

## Implementation decision

Do not enable LWL/LWR/SWL/SWR in `data_breakpoint_status_bits` yet. The existing aligned-load/store slice remains unchanged. Add support only after the comparator address/lane rule is established from a PS1-specific hardware trace, reliable primary documentation, or a validated hardware test.

## References

- PSX-SPX, CPU Specifications, Unaligned Load/Store and COP0 Debug Registers: https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
- PSX-SPX PDF, PlayStation Specifications, CPU Unaligned Load/Store: https://psx-spx.consoledev.net/psx-spx.pdf