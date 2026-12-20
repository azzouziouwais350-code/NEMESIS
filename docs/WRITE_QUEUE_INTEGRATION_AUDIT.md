# CPU Write Queue Integration Audit

## Status

The four-entry `CpuWriteQueue` primitive is now connected to timed CPU execution through `CpuBusMemory`. The queue remains persistent in `CpuState` across instruction-adapter instances.

## Implemented behavior

- Timed CPU `SB`, `SH` and `SW` stores to ordinary main RAM enqueue aligned word entries with little-endian byte-enable masks.
- `SWL` and `SWR` now generate their corresponding partial-word lane masks on the timed bus path. Cache-isolated stores retain the instruction-cache path; generic memory adapters retain a read/modify/write fallback.
- Queue entries are retired strictly FIFO. A full queue retires its oldest entry before accepting another store.
- A CPU read from a word with pending stores retires through the newest queued store to that canonical RAM word, including all older entries.
- RAM aliases are canonicalized to the 2 MiB backing-store offset, so reads through another 2 MiB mirror still detect pending writes.
- Any KSEG1 read or write drains the complete queue before the access.
- CPU writes to DMA channel-control (CHCR) registers and DPCR drain older buffered CPU stores before starting or enabling a DMA transfer.
- Retirement waits for CPU bus availability, writes the masked word to main RAM, then advances the shared bus by one modeled clock.
- MMIO and scratchpad stores are not enqueued. Non-queueable accesses retain their normal bus/device routing.
- The `SWR` path no longer bypasses the common masked-store helper.

## Validation boundary and remaining work

- The one-clock retirement cost is a provisional functional timing model, not a hardware-calibrated R3000A W-buffer timing result.
- CPU-issued CHCR and DPCR writes are ordered against older buffered stores for explicit channel starts and DPCR re-enables. DMA requests initiated outside timed CPU execution are not automatically coupled to `CpuState` queue ownership.
- DMA arbitration does not yet have an explicit W-buffer drain/grant handshake for every DMA source and every external bus master.
- CPU exception/reset interactions with queued writes need further targeted tests.
- Regression tests now cover all four `SWL`/`SWR` offsets, mirrored RAM read-after-write forwarding, KSEG1 read/write draining, adapter-level fifth-store retirement and CPU-issued OTC CHCR ordering. Instruction-cache-isolated partial stores still need dedicated regression coverage.
- The current `execute_instruction` non-timed APIs intentionally retain their direct memory semantics; the integrated queue is used by `step_instruction(CpuState&, PsxBus&)`.

## Required follow-up tests

- [x] Four pending stores followed by a fifth, proving oldest-first retirement and no data loss.
- [x] All byte lanes for `SB`, `SH`, `SWL` and `SWR` in the timed interpreter bus tests.
- [x] `SWL`/`SWR` at every offset, including multiple pending writes to the same word.
- [x] KUSEG/KSEG0/KSEG1 aliases and 2 MiB mirrored addresses.
- [x] KSEG1 read and write drains.
- [x] DMA CHCR and DPCR ordering before explicit CPU-triggered starts (OTC DMA path covered); all DMA channels and independently initiated requests remain open.
- Reset and exception behavior with pending queue entries.
- Cache-isolated stores and instruction-cache coherence.
- Timing calibration against reliable hardware measurements or established reference tests.

## Validation boundary

Passing the queue data-structure tests and CPU bus integration tests proves only the covered functional ordering. It does not prove complete bus timing accuracy, DMA arbitration fidelity or full R3000A compatibility.
