# CPU Write Queue Integration Audit

## Status

The four-entry `CpuWriteQueue` primitive and its unit tests are present. The queue is not yet connected to instruction execution or the shared PS1 bus. This document records the integration contract established by inspecting the current interpreter, CPU state, guest-memory and bus implementations.

## Verified implementation facts

- `CpuState` owns persistent architectural state, but currently has no write-queue member.
- `step_instruction(CpuState&, PsxBus&)` constructs a new `CpuBusMemory` adapter for every instruction. Queue state must therefore live in `CpuState` or `PsxBus`, never solely in that adapter.
- The adapter currently waits for DMA bus availability before every non-scratchpad access, then forwards accesses to `PsxBus`.
- `GuestMemory` implements 2 MiB RAM mirrored across the 8 MiB physical RAM window, and a 1 KiB scratchpad. KSEG1 scratchpad accesses are deliberately not mapped.
- `PsxBus::write8/write16/write32` route MMIO and device side effects before falling back to guest memory. A queued write must never bypass this routing for an MMIO address.
- `SWL` currently performs a read/modify/write through the generic word helpers. `SWR` currently writes through `memory->write32` directly, bypassing the local `write_word` helper. This asymmetry must be addressed when partial-store queueing and cache-isolation behavior are revised.
- The existing queue stores aligned physical word addresses, data and four byte-enable bits. Its `entries_through` operation correctly selects the newest matching queued word and includes all older FIFO entries.

## Required integration contract

1. **Persistent ownership:** put the queue in a persistent CPU/bus state object and clear it only at the appropriate reset boundary.
2. **RAM eligibility:** enqueue only ordinary main-RAM stores. Scratchpad, MMIO, unmapped regions, cache-isolated operations and other special mappings must retain their separately defined behavior.
3. **Address normalization:** normalize aliases to the physical RAM address and preserve the 2 MiB RAM mirror semantics. Do not treat all addresses below the 8 MiB RAM window as distinct backing storage.
4. **Byte lanes:** encode SB, SH, SW, SWL and SWR as byte-enabled word writes. Preserve little-endian lane ordering and reject invalid alignment before enqueueing.
5. **FIFO retirement:** retire entries strictly from the head. A dependent read must retire through the newest pending store to that aligned word, including all older entries.
6. **KSEG1 ordering:** a KSEG1 access must drain the complete queue before performing that access. This applies to reads and writes.
7. **Full queue:** a fifth pending store must wait for retirement rather than silently overwrite or drop an entry.
8. **DMA visibility:** DMA must observe only writes that have retired to backing RAM. Queue retirement must participate in shared-bus arbitration and must not commit through an active DMA owner.
9. **Timing discipline:** do not assign a universal store latency without evidence. Separate functional ordering tests from calibrated timing tests; label provisional timing assumptions explicitly.
10. **Failure behavior:** if retirement cannot commit an entry, preserve ordering and surface a defined bus/error result. Never pop an entry before its backing write succeeds.

## Required regression tests

- Queue persistence across multiple calls to `step_instruction`.
- Four queued stores followed by a fifth store, proving FIFO retirement and no data loss.
- SB/SH/SW byte-lane results for each lane and valid halfword position.
- SWL/SWR results for all four address offsets, including when older writes to the same word are pending.
- Read-after-write to the same word, with intervening writes to other words, proving retirement through the newest matching entry.
- KSEG1 read and write draining the entire queue before the access.
- KUSEG/KSEG0 aliases and mirrored RAM addresses mapping to the same backing word.
- Scratchpad and MMIO writes remaining outside the main-RAM queue.
- DMA reads observing committed stores in FIFO order, with DMA arbitration preventing premature retirement.
- Reset behavior and exceptions between enqueue and retirement.
- Instruction-cache isolation paths, including SWL/SWR, remaining coherent with their existing cache semantics.

## Validation boundary

The queue primitive tests validate capacity and FIFO data structure behavior only. They do not prove CPU W-buffer semantics, bus arbitration, DMA visibility, timing accuracy or complete R3000A compatibility. Those claims remain open until the integration and regression tests above pass on the supported CI matrix.
