# CPU bus timing audit

## Scope

This note records the current CPU-side memory timing approximation and the evidence required before calling it hardware-accurate. The timed interpreter advances attached peripherals from the elapsed instruction, fetch, memory-wait and HI/LO interlock cycle estimate.

## Current implementation

`PsxBus::cpu_load_cycles()` currently returns:

| Region | Current value | Evidence and model limitation |
|---|---:|---|
| Scratchpad (1 KiB) | 1 cycle | On-chip SRAM, no external bus access |
| On-die I/O range | 5 cycles | PSX-SPX measured load baseline for the shared on-die decoder |
| Main RAM mirrors | 7 cycles | PSX-SPX measured `lw` cost including the issue cycle; occasional DRAM-refresh stalls can add cycles |
| Other regions | 1 cycle | Uncharacterized fallback |

These values are used as fixed per-instruction costs for timed CPU loads. The 7-cycle main-RAM baseline and 5-cycle on-die baseline follow the measured PSX-SPX load-timing description. The current interpreter charges the full region cost to the load instruction and advances peripherals after that instruction; it does not yet model the measured load-shadow overlap described below. It also does not reproduce DRAM-refresh variation or the additional stall when a second bus access starts before the first has completed. The same region cost is currently applied to byte, halfword, unaligned and word loads; equivalence across all load widths is not independently established.

### CPU write queue integration

The timed interpreter now owns a persistent four-entry CPU W-buffer in `CpuState`. Ordinary main-RAM `SB`, `SH`, `SW`, `SWL` and `SWR` stores enqueue masked word entries. The current integration implements:

- FIFO retirement, including oldest-first retirement when a fifth store arrives.
- Read-after-write ordering: a read from a word with pending stores retires through the newest matching entry, including older entries.
- Canonicalization of the 2 MiB RAM mirrors for pending-store matching.
- Full queue drain before any KSEG1 access.
- Full drain before timed CPU writes to DMA CHCR or DPCR, so a CPU-issued channel start or DPCR re-enable cannot overtake older buffered stores.
- Bus-availability waits for explicit retirement; a blocked retirement can progress when DMA yields the bus.
- No W-buffer enqueue for MMIO or scratchpad accesses. Those retain their normal device/memory routing.
- Reset clears the queue; an exception preserves queued stores until a later explicit synchronization point.

A queued store is not immediately visible in backing RAM. The current one-clock retirement step is only a provisional functional bus-visibility cost after an explicit synchronization path has requested retirement; it is not the measured hardware cost of committing a word.

### Autonomous retirement remains unimplemented

The current scheduler has no per-cycle callback into the CPU-local W-buffer. Consequently, unrelated cached instruction execution does not autonomously retire pending stores, and an otherwise idle W-buffer does not drain merely because a DMA interruption window becomes available. A blocked retirement can use such a window because it is already waiting for bus access; that is distinct from autonomous background retirement.

A regression test queues an ordinary cached-RAM `SW`, executes eight unrelated cached NOPs across instruction-cache lines, and verifies that the queue entry remains pending and backing RAM remains unchanged. This test locks down the current implementation boundary; it is not a claim about real hardware behavior or an eight-cycle hardware threshold.

DMA visibility/order relative to CPU stores still pending in the W-buffer is also unresolved. CPU-issued CHCR/DPCR ordering is covered, but DMA requests initiated outside timed CPU execution are not automatically coupled to `CpuState` queue ownership.

## Measured load-shadow behavior

PSX-SPX reports that the load-delay slot and the memory-transfer wait are separate. A slow load can overlap following instructions only while those instructions neither read the loaded register nor start another bus access. This is not a full pipeline overlap.

For an on-die I/O `LW` with a five-cycle back-to-back baseline, the documented additional cost beyond the following independent NOPs is:

| Independent NOPs after `LW` | Additional cycles per load |
|---:|---:|
| 0 | 4 |
| 1–3 | Decreases progressively |
| 4 | 2 |
| 7 | 2 |

The reported saturation means that roughly two cycles of the on-die transfer remain exposed after four independent instructions; the total effective cost with enough independent work is approximately three cycles (one issue plus two residual), not the full five. This table is a measured on-die case. It must not be copied as an assumed identical curve for main RAM, BIOS ROM, scratchpad, every load width, or DMA-contention cases.

The current implementation is intentionally not called load-shadow accurate: `step_instruction_impl()` assigns the entire `cpu_load_cycles(address)` result to the load instruction, then `step_instruction(PsxBus&)` advances the bus by that elapsed amount after execution. It has no persistent pending memory-transfer state that later independent instructions can overlap. A correct implementation needs to distinguish at least:
- the architectural one-instruction load delay (when the destination GPR becomes visible);
- the remaining memory-transfer/bus occupancy;
- instructions eligible to overlap (not using the pending destination and not initiating another bus access);
- a subsequent load/store or MMIO access that must wait for outstanding transfer work;
- DMA ownership and interrupt/exception boundaries while a transfer is outstanding.

Do not simply subtract two cycles from every load or shorten the global region constants. That would improve one measured sequence while breaking back-to-back loads and independent instruction streams.

## Independent hardware load-overlap measurements

A second hardware-measurement dataset on an SCPH-5501 reports load overlap in loop measurements, including cases not covered by the PSX-SPX on-die example above:

- Main-RAM `LW` loops measured 954–964 cycles for zero through three independent NOPs, then 1058 cycles with four NOPs and 1471 cycles with eight NOPs (100 loop turns, with loop overhead included).
- A second main-RAM load waits for the first: two RAM loads per loop measured 1475 cycles, versus 958 for one.
- BIOS loads show a much longer access: 2945 cycles alone and 2971 with eight NOPs; two BIOS loads measured 5447 cycles.
- The same study reports that using a loaded value in the immediate delay slot sees the old value, while using it after one or more independent NOPs incurs additional wait. The cost varies by device.

These results use loop-difference measurements and are not directly interchangeable with the PSX-SPX single-sequence on-die table. They nevertheless independently confirm the architectural distinction that matters for the model: independent instructions can overlap a pending load, while a second memory access cannot be treated as an ordinary independent instruction. The measured main-RAM NOP curve also differs from the on-die I/O curve; one universal overlap constant would therefore be unjustified.

Sources:
- https://psx.wiki/tests/cpu-loads/ (SCPH-5501; loop measurements for RAM, BIOS, I/O and dependent-use spacing)
- https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/ (on-die I/O load-shadow sequence and measured region baselines)

Implementation consequence: retain the current fixed-latency path as an explicitly provisional baseline until the model has persistent per-load transfer state and tests for at least (1) independent ALU instructions, (2) a dependent consumer, (3) a second load, (4) a store or MMIO access, and (5) DMA contention. Do not extrapolate the on-die curve to RAM or BIOS.

## Evidence and discrepancy

Sony's *PlayStation Technical Note — Speed of D-cache* (1996-01-25, S. Okamoto) describes a four-entry W-buffer:
- Enqueueing a store takes one CPU cycle.
- Draining a word to main RAM takes one to four cycles.
- In a consecutive sequence, the first store may take four cycles and following stores one cycle each.
- Writing to a new 1 KiB RAM page takes four cycles.
- Software cannot predict when a W-buffer flush begins or inspect its status.
- Each store instruction occupies one W-buffer segment.

These measurements constrain enqueue and retirement costs but do not define a deterministic autonomous-drain start condition or full bus-arbitration schedule. NEMESIS must not infer a fixed flush start after a chosen number of CPU cycles.

The R-buffer description and the measured instruction timing must not be conflated. The psx.wiki CPU overview describes the internal R-buffer path as four cycles from main memory into the buffer plus one cycle from the buffer to the CPU (five cycles for that data path). PSX-SPX's dedicated CPU load-timing section separately reports a measured `lw` cost of seven cycles including the one-cycle issue, with occasional extra DRAM-refresh stalls; it also describes load-shadow overlap with independent following instructions. The current seven-cycle baseline therefore follows the dedicated measured instruction-level result, not a five-cycle total inferred from the R-buffer component description. Remaining work is to model overlap, back-to-back load hazards, refresh variation and load-width behavior rather than replacing seven with five.

Sources:
- https://psx.wiki/hardware/cpu/
- https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
- https://psx.wiki/tests/cpu-loads/
- https://psx-spx.consoledev.net/memorymap/
- https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/
- https://psx.arthus.net/sdk/Psy-Q/DOCS/TECHNOTE/DCACHE.PDF

## DMA6 startup access-class timing

PSX-SPX documents a separate DMA6 startup exception: an on-die I/O read issued within three clocks of the CPU CHCR start can complete before OTC takes the bus, while the next RAM read waits for the transfer. NEMESIS now tracks a three-clock DMA6 startup countdown in the shared DMA scheduler and makes the CPU bus-availability query address-aware. During that countdown, on-die I/O reads can proceed, but RAM accesses still wait; the countdown advances with peripheral/system time and does not delay other DMA requesters.

A CPU-level regression uses cached instructions so instruction fetch does not mask the access-class distinction: a CPU store starts an eight-word OTC transfer, an immediate I/O load completes while OTC remains active, and the next RAM load waits until the OTC writes have completed. This is a functional interpretation of the PSX-SPX observation. The precise cycle-edge boundary and behavior for other access classes remain unverified.

Source: https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/ (CPU Operation during DMA).

## Current on-die load timing characterization

A timed CPU-bus regression now measures the current interpreter's on-die I/O `LW` baseline with Timer 0's system-clock counter. It warms the instruction-cache line before measurement, then records `LW` followed by 0 through 7 independent cached NOPs. The current model reports exactly five elapsed clocks for the load plus one clock per NOP (`5 + N`). This confirms the existing five-cycle on-die load cost is actually propagated through the shared peripheral clock and excludes instruction-cache refill from the measurement.

This is a **baseline characterization**, not a load-shadow implementation and not a passing reproduction of the hardware overlap curve above. The hardware reference predicts that the additional load cost falls as independent instructions overlap, reaching two residual cycles after four or more independent instructions; the current model keeps the full five-cycle load cost exposed. The regression is intended to provide a stable measurement harness that can be changed to the hardware oracle when a persistent pending-transfer model is implemented.

## Required validation

- [ ] Model the measured load-shadow overlap as persistent pending bus work, including eligible instructions, back-to-back access serialization, DMA/interrupt interaction and independently verified load-width behavior.
- [ ] Add timed instruction-sequence regressions for the documented on-die `LW + NOP` curve (0, 1–3, 4 and 7 independent NOPs) before implementing any overlap optimization.
- [ ] Measure instruction fetch, data load and device-register read costs separately.
- [ ] Add a distinct W-buffer retirement state and timing policy, including per-store commit cost, sequential-store and 1 KiB page effects. Keep the flush-start condition explicit and provisional until hardware evidence exists.
- [ ] Integrate the CPU-local W-buffer with shared bus arbitration without making DMA observe uncommitted stores prematurely; establish DMA visibility/order from reliable references or hardware traces.
- [ ] Validate W-buffer progress during SyncMode 0 chopping, SyncMode 1 block transfers and SyncMode 2 linked-list interruption windows.
- [ ] Add instruction-level timing tests that assert both CPU elapsed cycles and peripheral advancement for the calibrated cases.
- [ ] Validate against an independent PS1 timing test suite or physical-console measurements.

## Status

- [V] The timed interpreter has explicit load-cost classification and advances peripherals from estimated elapsed cycles.
- [V] The four-entry CPU W-buffer is integrated into timed CPU memory accesses with the ordering and synchronization behavior listed above.
- [V] Targeted tests cover queue capacity/FIFO behavior, partial stores, mirrored RAM, KSEG1 drains, DMA CHCR/DPCR ordering, reset/exception behavior, and the current absence of autonomous retirement.
- [V] Sony's primary-source note provides enqueue and per-word retirement cost bounds, but not a deterministic flush-start rule.
- [V] PSX-SPX documents a measured on-die load-shadow curve; the current timed interpreter does not yet model it.
- [R] Do not describe CPU bus timing, W-buffer retirement scheduling or DMA/CPU arbitration as cycle-accurate until the above discrepancies and open behaviors are resolved.


## Interpreter load-path implementation audit (2026-12-20)

A source-level audit of `interpreter.cpp`, `cpu_state.hpp` and the instruction decoder establishes the following implementation constraints for the next load-shadow change:

1. **The architectural delay is already represented separately.** A load reads its value and schedules the destination GPR in `CpuState`. At the end of the following successfully executed instruction, the previous pending value is committed, and a new load (if present) is scheduled. This mechanism must be preserved; memory-transfer completion must not be conflated with the one-instruction GPR visibility rule.
2. **The data read is currently synchronous.** `CpuBusMemory::read8/read16/read32` first perform W-buffer and bus-availability synchronization, then call the corresponding `PsxBus` read immediately. The interpreter obtains the loaded value during `execute_instruction_impl()`; it does not retain a bus transaction whose data becomes available later.
3. **Peripheral time is advanced after instruction execution.** `step_instruction(PsxBus&)` calls `step_instruction_impl()`, then advances the bus by the returned elapsed-cycle count. A persistent transfer model therefore cannot be added safely by merely decrementing a counter after each instruction: it needs an explicit start/progress/completion contract that preserves when MMIO values are sampled and when RAM data becomes observable.
4. **Instruction fetch shares the same memory adapter.** Cache misses and uncached fetches use the adapter's `read32` path; cache hits do not. A pending external transfer must therefore distinguish a cache-hit instruction that can overlap from an instruction-fetch bus access that must serialize. The fetch refill cost is already included separately in `fetch_cycles`.
5. **Operand-access metadata is now available, but must be used carefully.** The original interpreter audit identified that raw `rs/rt/rd` fields do not universally identify registers actually read or written. The decoder now exposes `gpr_read_mask()`, `gpr_write_mask()`, `reads_gpr()` and `writes_gpr()`, with regressions for immediate ALU operations, stores, `LWL/LWR`, branches and `LUI`. These helpers are metadata only; they are not yet connected to a pending-transfer scheduler. Branch-and-link destinations remain conditional on branch outcome.
6. **Load-width calibration is absent.** The timed path currently selects `cpu_load_cycles(address)` for `LB/LBU/LH/LHU/LW/LWL/LWR` alike. Until independent measurements establish width-specific behavior, a new timing profile must not claim all widths match the documented `LW` curves.

### Required design boundary

The next implementation should introduce a CPU-owned pending-transfer state distinct from `pending_load_valid_`. It must define the sampled result, target register, transfer region/profile, remaining non-overlapped bus work, and the conditions that start, overlap, stall, or cancel the transfer. Before modifying timing behavior, add operation-aware register-access metadata (or an equally explicit audited classifier) and tests covering cached versus uncached fetch, independent ALU instructions, a dependent consumer, a second load, stores/MMIO, DMA ownership, and exception boundaries.

**No load-shadow optimization is introduced by this audit.** The fixed-latency path remains the current provisional behavior. This is intentional: changing the timing before defining transaction sampling and bus serialization would risk making peripheral reads, back-to-back memory operations, and instruction fetch observably incorrect.


### GPR dependency metadata foundation

The interpreter now has operation-aware GPR dependency helpers in `instruction.hpp`:

- `gpr_read_mask()` reports the architectural GPR source operands used by an operation.
- `gpr_write_mask()` reports possible GPR destinations and excludes writes to `$zero`.
- `reads_gpr()` and `writes_gpr()` provide register-index queries for hazard checks.
- The classification distinguishes immediate operations from register-register operations, stores from loads, merge loads (`LWL/LWR`) that consume the old destination value, COP0 transfers, and link instructions.

Decoder regressions cover representative ALU, shift, load, merge-load, store, COP0 and branch/jump-link dependencies. These helpers are metadata only: they do not alter instruction execution or cycle accounting, and they are not yet wired into a pending-transfer scheduler. In particular, branch-and-link writes are represented as *possible* destinations; whether the write occurs still depends on branch outcome at execution time.


### Explicit memory-operation metadata

The decoder header now exposes constexpr `is_load_operation()`, `is_store_operation()` and `is_memory_access_operation()` classifiers. The timed interpreter uses the shared load classifier when selecting the current provisional load cost, and exception handling uses the shared store classifier when selecting AdES versus AdEL. Regressions enumerate all seven load forms and five store forms, reject cross-classification, and verify ordinary ALU/unknown operations are not memory accesses. This is classification groundwork only: it does not change timing values or introduce pending-transfer behavior.


## Load-shadow transaction design gate

The dependency metadata and source audit are now sufficient to define the required boundaries, but not to claim a complete hardware transaction schedule. The next implementation is gated on an explicit transaction contract:

1. **Issue and grant are separate events.** Decoding a load identifies its address, width, operation and destination. The shared bus arbiter must decide when the CPU can start the external transaction; a DMA-owned bus cannot be bypassed by a CPU-local countdown.
2. **Sampling and completion are separate events.** The current interpreter samples RAM/MMIO synchronously inside the load instruction. A pending transaction must retain the sampled result and any MMIO side-effect exactly once, while separately tracking when the result becomes architecturally available. The sampling point (grant/start versus transfer completion) must be selected per access class only when supported by hardware evidence.
3. **CPU overlap is instruction-qualified.** Cached instruction fetches and instructions whose actual source-register mask does not include the pending load destination may be eligible to overlap. Uncached fetch/cache refill and any new external data access require bus arbitration. A load consumer in the architectural delay slot must still observe the old GPR value; transfer completion must not silently remove that architectural rule.
4. **Access classes remain distinct.** Scratchpad, main RAM, on-die I/O and BIOS timing must not share a single guessed overlap constant. Width-specific behavior for LB/LBU/LH/LHU/LW/LWL/LWR remains uncalibrated. LWL/LWR also consume the old destination register and therefore carry both a source dependency and a destination dependency.
5. **The CPU and DMA share one ownership model.** A transfer may progress only while its bus grant is valid. DMA priority, DMA yield windows, CPU write-buffer retirement and instruction-cache refills must not create two simultaneous owners or expose uncommitted stores.
6. **Exceptions and interrupts need explicit transaction semantics.** A transfer interrupted by an exception must not be sampled twice, lose an MMIO side effect, commit a stale destination, or leave a permanent bus lock. The exact cancel/finish behavior must be backed by reference tests before implementation.

### Required acceptance matrix before enabling load shadow

- On-die I/O LW with 0, 1, 2, 3, 4 and 7 independent cached instructions, compared against the documented measured curve.
- Main RAM, BIOS and scratchpad loads characterized independently; do not infer their curves from the I/O result.
- Immediate dependent consumer, independent ALU instruction, branch operand, store-data operand, and LWL/LWR merge dependency.
- Back-to-back loads, load followed by store, MMIO read followed by MMIO access, and same-address queued CPU store/read ordering.
- Cached instruction-cache hit versus cache refill and KSEG1 instruction fetch.
- DMA already owning the bus, DMA becoming eligible during the load, and modeled DMA yield windows.
- Interrupt/exception between load issue and transfer completion, including proof that MMIO read side effects occur once.
- CPU elapsed cycles and peripheral clock advancement checked separately in every timing case.

Until this matrix can be validated, keep the current fixed-latency path. The current synchronous data read plus post-instruction peripheral advancement is not a safe foundation for an overlap counter alone. This is a deliberate design gate, not a claim that the load-shadow feature is implemented.


### Current load-cost address decoding regression

The bus-execution test now checks the current provisional load-cost classification through KUSEG, KSEG0 and KSEG1 aliases for main RAM, on-die I/O and scratchpad. It includes a main-RAM mirror address to ensure virtual-segment translation does not change the selected baseline. These are regression checks for the current address decoder only; they do not validate the hardware load-shadow curve.

**Known limitation:** `PsxBus::cpu_load_cycles()` currently returns the base one-cycle cost for regions outside the explicitly modeled scratchpad, on-die I/O and main-RAM ranges. BIOS therefore remains on that fallback despite separate BIOS timing evidence in the hardware references. Do not treat this fallback as a BIOS timing implementation. BIOS wait-state selection and width-specific load timing remain open calibration work.

### DEV2 BIOS memory-control register foundation

The bus now exposes the 32-bit DEV2 delay/size register at 1F801010h, with the documented BIOS-normal reset value 0013243Fh. Reads, writes through the KSEG1 alias, and reset restoration are covered by the bus-execution regression. This is register-state plumbing only: `cpu_load_cycles()` still does not derive BIOS access time from DEV2/COM_DELAY, and no 27/33-cycle BIOS timing claim is made by the implementation.

PSX-SPX documents BIOS ROM reads as 27 cycles with DEV2=0013243Fh and COM_DELAY=00031125h, and 33 cycles after the BIOS CD-ROM path changes COM_DELAY to 0000132Ch. The register model must therefore retain both DEV2 and COM_DELAY before a width-aware timing calculation can be implemented. See https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/ and https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/.


### COM_DELAY state regression and BIOS timing qualification

The bus-execution test now verifies the current COM_DELAY reset value (00001325h), a KSEG1 write of 00031125h, and the subsequent readback. DEV2 and COM_DELAY are therefore independently addressable and retain state in the current bus model.

The hardware references report 27-cycle BIOS ROM LW timing for DEV2=0013243Fh with COM_DELAY=00031125h, and 33 cycles with COM_DELAY=0000132Ch. The current model's COM_DELAY reset value is 00001325h, and its load-cost function does not yet consume either register. The new tests validate register state only; they do not establish that the current reset profile reproduces BIOS boot timing or implement the 27/33-cycle values. See https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/ and https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/.


### External bus transaction-shape foundation

A pure C++ transaction-shape layer now exists in
`engine/include/nemesis/mips/external_bus_transaction.hpp`. It snapshots raw
DEVn_DELAY/COM_DELAY values, extracts the documented register fields and
expands a requested 8/16/32-bit transfer into device-width beats with
first/sequential markers. It also selects COM0/COM3 for either direction,
COM1 only for writes and COM2 only for reads, preserving each phase nibble.
A pure per-strobe waveform builder then exposes CS setup, COM3 pre-strobe,
active pulse width, COM1/COM2 release, inter-unit gap and post-write recovery.
The active pulse is shortened by COM3 but never below one cycle. The tests
cover BIOS DEV2 and SPU timing fragments, direction-specific phase selection,
8/16-bit device widths, byte/halfword/word shape, sequential continuation and
invalid request metadata. This still does not produce a total CPU latency.

This is not yet a timing implementation: the planner does not calculate COM
phase clocks, select subword byte lanes, decode physical addresses, arbitrate
CPU versus DMA, sample reads, commit writes or advance the shared clock. It
does not change `PsxBus::cpu_load_cycles()` or interpreter behavior. Keep the
load-shadow and external-bus executor gates closed until those responsibilities
are implemented and independently validated.

### DEV2/COM_DELAY timing model evidence (design only)

The DEV2 register fields relevant to a BIOS ROM access are now documented from the hardware reference: low nibble write delay, next nibble read delay, bits 8-11 recovery/hold/floating/pre-strobe enables, bit 12 data-bus width, bit 13 auto-increment, and bits 16-20 region size. The normal BIOS value 0013243Fh selects a 512 KiB, 8-bit region. A 32-bit read is therefore four byte strobes under one chip-select transaction, not one indivisible 32-bit device access.

COM_DELAY fields are COM0 recovery, COM1 hold, COM2 floating release and COM3 strobe setup. The documented timing model forms a first access (1ST) and subsequent sequential accesses (SEQ), then sums them according to bus width; an 8-bit BIOS word read is 1ST + 3×SEQ. The reference explicitly qualifies the 1ST COM0 term as imperfect and notes an additional 0–4 cycles can occur when executing from uncached RAM. Therefore the published formula is a design reference, not yet a safe general implementation rule.

Known reference points:
- DEV2=0013243Fh and COM_DELAY=00031125h: 27 CPU cycles for a 32-bit BIOS ROM read.
- After BIOS CD-ROM code changes COM_DELAY to 0000132Ch: 33 CPU cycles.
- DEV2=0013243Fh is 8-bit, so width and sequential-strobe behavior matter.
- The BIOS changes DEV2 early during boot; a logic-analyzer observation shows the faster setting does not affect the immediately following instruction fetch, so register writes and timing-profile activation cannot be assumed to be instantaneous.

Implementation gate: before using DEV2/COM_DELAY to calculate CPU load cycles, add a width-aware external-bus transaction representation with first/sequential strobes, explicit COM phase enables, access direction, region size, and timing-profile activation boundary. Validate LW/LH/LB separately, as well as instruction fetches and CPU code executing from uncached RAM. Do not encode 27/33 as unconditional constants or infer every load width by dividing the LW total.

Reference: https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/ (sections DEV2 and COM_DELAY); https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/.


### COM_DELAY writable high bits correction

A regression failure exposed an incorrect 16-bit write mask in the register model. The PSX Wiki hardware measurements show that writing FFFF1125h to COM_DELAY reads back 00031125h: bits 16-17 are writable, while bits 18-31 read zero. A second measurement shows writing FFFF1325h reads back 00031325h. The previous `0xFFFF` mask incorrectly discarded the two writable high bits and made the canonical 00031125h profile impossible to represent.

The bus now retains bits 0-17 and masks bits 18-31 (`0x0003FFFF`). The CPU bus regression writes FFFF1125h through KSEG1 and expects 00031125h on readback. This is a register-state correction, not yet an implementation of BIOS external-bus wait-state timing.

Hardware evidence: https://psx.wiki/tests/memctl/ (COM_DELAY reserved-bit write/readback results). Note the source's summary table describes bits 16-31 as unused, but its direct hardware measurement demonstrates bits 16-17 are writable; the direct write/readback observation takes precedence for this implementation.


The waveform fragment is grounded in the signal-level description and measured
examples in https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/.
It deliberately excludes CPU issue/retirement overhead, cache effects,
uncached-code overhead, refresh, DMA timing overrides and full arbitration.


### Interpreter execution-order audit — load-shadow integration blocker

A source-level pass over `CpuBusMemory`, `step_instruction_impl()` and
`step_instruction(PsxBus&)` confirms the current execution order:

1. Instruction fetch is resolved through the instruction-cache interface.
   A cache miss/refill invokes the memory adapter synchronously; the resulting
   `fetch_cycles` value is retained as elapsed-time accounting.
2. For a decoded load, `cpu_load_cycles(address)` is queried before executing
   the instruction. This selects a provisional instruction cost; it does not
   create a pending external-bus transfer.
3. `execute_instruction_impl()` performs the actual memory read immediately
   through `CpuBusMemory::read8/read16/read32`. The adapter first applies
   write-queue ordering and bus-availability waits, then calls the live
   `PsxBus` read. Any MMIO read side effect therefore occurs during this
   synchronous call, not at a later waveform sample edge.
4. The interpreter schedules the architectural pending-load value and
   preserves the one-instruction load-delay rule independently of the
   provisional elapsed-cycle count.
5. Only after the instruction has executed does
   `step_instruction(PsxBus&)` call `bus.advance_cpu_cycles(elapsed_cycles)`.
   Peripheral clocks and any DMA progress represented by that clock advance
   therefore occur after the synchronous data read in the no-wait path.

This ordering is the decisive reason that subtracting overlap cycles from
`cpu_load_cycles()` would be incorrect: it would change the reported elapsed
time without moving the read's sampling point, preserving exactly-once MMIO
semantics, or allowing independent instructions to execute while a transfer
is actually in flight. A load-shadow implementation must replace this
post-instruction accounting with an explicit transfer lifecycle; it must not
layer a countdown onto the current synchronous read.

#### Required transition points for a safe executor

The first runtime integration should expose explicit, testable events rather
than enabling overlap immediately:

- **Issue:** decoded operation, effective virtual address, width, direction,
  destination GPR, and operation-aware source/destination masks are captured.
- **Grant:** CPU receives shared-bus ownership. A DMA owner blocks transfer
  progress; CPU-local timing must not bypass the arbiter.
- **Sample/commit:** the read value or write effect is captured exactly once
  at an access-class-specific point. MMIO side effects occur here, not again
  when the CPU retires the result.
- **Transfer completion:** the transaction releases ownership and records
  the remaining CPU-visible wait, independently of architectural load delay.
- **Retirement:** the instruction pipeline commits the load result according
  to the existing one-instruction delay rule. A dependent instruction in the
  delay slot still observes the old GPR.
- **Clock advancement:** CPU issue/retirement, external bus phases, DMA and
  peripherals consume one coherent timeline; no full instruction delay is
  appended after a synchronous side effect has already happened.

The existing `gpr_read_mask()` metadata correctly identifies `LWL/LWR` as
reading their old `rt` value as well as writing it. This must remain a true
dependency for overlap qualification. A candidate overlap instruction must
also avoid starting a new data-bus access and must be fetched from an
instruction-cache hit; an uncached fetch or cache refill itself requires
external-bus service. The helper masks describe register dependencies only;
they do not independently prove that an instruction is safe to overlap.

#### Scope and implementation decision

This audit is a source-order finding, not a hardware timing measurement. It
does not change runtime behavior and does not authorize an overlap counter.
Keep the fixed-latency path until the executor can defer/retain the sampled
result, arbitrate ownership, advance the shared clock during the transfer,
and pass the existing acceptance matrix for MMIO, RAM, BIOS, cache, DMA,
write-queue ordering, exceptions and interrupts.



### 64-byte W-buffer read hazard — implementation status

PSX-SPX documents that a RAM read within the same physical 64-byte region as
a pending W-buffer store waits until that store reaches RAM. The implementation
now exposes `CpuWriteQueue::entries_through_64_byte_region()` and uses it from
timed `CpuBusMemory::prepare_read()` after canonicalizing the address to the
2 MiB RAM backing store. It retires FIFO entries through the newest conflicting
store, including intervening stores from other regions. Reads with no region
conflict preserve pass-through behavior. KSEG1 still drains the complete queue;
MMIO remains outside the queue.

Primitive regressions cover same-word conflict, a different word in the same
region, a different-region non-conflict, an intervening non-conflicting store
before a later conflict, and canonicalized 2 MiB mirror addresses. Timed
interpreter regressions cover a different-word conflict through a RAM mirror,
non-conflicting pass-through, and multiple conflicting stores with an
interleaved unrelated-region store.

Remaining validation boundaries:
- [ ] Verify ordering while DMA owns the bus and during DMA yield windows
  against a reliable hardware trace or established reference test. DMA remains
  the sole authority for bus grants.
- [ ] Establish DMA read visibility/order relative to CPU stores still pending
  in the W-buffer; this remains a separate unresolved question.
- [ ] Calibrate W-buffer retirement latency and autonomous drain behavior from
  reliable hardware evidence; explicit retirement timing remains provisional.

This rule is not a global queue drain: only entries through the newest
conflicting store retire. Reference: PSX-SPX Memory Map, Write queue section,
https://psx-spx.consoledev.net/memorymap/.


### 64-byte W-buffer hazard — cross-platform regression validation

The implementation and its wrapped-ring regression are validated by GitHub
Actions run 50881908674 on commit
`cdfc7a4b5f5a477db15eabe2d609cb6c5852f270`. All four compiler/platform
jobs completed successfully: GCC on Ubuntu, Clang on Ubuntu, AppleClang on
macOS, and MSVC on Windows. This confirms the current unit and timed
interpreter regression suite passes on all four configured toolchains; it
does not close the separately listed DMA-visibility or hardware-retirement
timing questions.

Run: https://github.com/azzouziouwais350-code/NEMESIS/actions/runs/50881908674


### DMA and pending W-buffer stores — evidence boundary

PSX-SPX's **CPU Operation during DMA** section states that the CPU may continue
using the four-entry write queue while DMA owns the bus, but that any CPU read
from RAM or I/O registers stalls until the DMA transfer finishes. It also
documents CPU execution windows between SyncMode 1 blocks, SyncMode 2 list
entries, and SyncMode 0 chopping windows. This establishes that CPU-side
queued stores and DMA bus ownership can coexist; it does **not** specify
whether a DMA read observes a CPU store that is still pending in the W-buffer,
nor the exact cycle at which such a store becomes visible to a DMA channel.

Therefore, do not infer either immediate DMA visibility or an automatic
W-buffer flush at DMA start from this description. Keep DMA read visibility
and retirement during DMA interruption windows open until a hardware trace,
primary technical note, or independently validated reference test establishes
the ordering. DMA remains the sole authority for bus grants.

Reference: PSX-SPX, DMA Channels — CPU Operation during DMA:
https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/


### Evidence review — CPU W-buffer activity concurrent with DMA (2026-12-21)

A review of the available SCPH-5501 hardware-test summaries found separate
measurements for DMA bus sharing and CPU W-buffer behavior, but no combined
measurement that observes a DMA RAM read while a CPU store is still pending:

- `psx.wiki/tests/dmatime/` measures CPU execution during DMA. Its reported
  CPU-during-transfer observation is a loop running from the instruction
  cache during an OTC burst; it does not report a pending CPU W-buffer store
  being consumed by a DMA channel.
- `psx.wiki/tests/write-queue/` measures RAM-store throughput, store-to-load
  ordering, and KSEG1 behavior on an SCPH-5501; its published test groups do
  not combine a pending W-buffer entry with a concurrent DMA RAM read.
- PSX-SPX's DMA description establishes that the CPU can enqueue up to four
  writes during DMA and that CPU RAM/I/O reads stall until DMA finishes. It
  does not specify when those queued writes reach RAM relative to DMA bus
  grants or whether a DMA read can observe a still-pending entry.

Consequently, these sources support the CPU/DMA access restrictions and the
existence of a four-entry CPU write queue, but they do not establish the
cross-master visibility rule. No runtime policy or test oracle should be
invented from the separate measurements. The required next evidence is a
combined hardware trace/test that queues a CPU RAM store during an active DMA
transfer and checks the value consumed by a DMA channel, including a DMA
yield/chopping boundary if the transfer mode exposes one.

References:
- https://psx.wiki/tests/dmatime/
- https://psx.wiki/tests/write-queue/
- https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/


### Refined DMA/W-buffer contract — documented behavior vs unknown ordering

The PSX-SPX DMA description makes the CPU-side rule more specific:

- During DMA, the CPU may continue executing from cache/scratchpad and may
  enqueue up to four writes in the W-buffer.
- A CPU read from RAM or I/O, or an attempt to enqueue beyond four entries,
  stalls until the DMA transfer finishes.
- CPU execution can resume in the documented gaps between SyncMode 1 blocks,
  SyncMode 2 list entries, and SyncMode 0 chopping windows.
- The chopping fields describe DMA and CPU windows in words/cycles; they do
  not specify a W-buffer flush point or guarantee when a pending store becomes
  visible to a subsequent DMA memory read.

This distinguishes two questions that must not be conflated:

1. **CPU read-after-write:** a CPU read is not allowed to race the active DMA
   transfer; it stalls until the transfer finishes, after which the normal
   W-buffer read hazard/forwarding path applies.
2. **DMA read-after-CPU-write:** PSX-SPX documents CPU queueing during DMA but
   does not state whether a DMA read in a later bus grant/window observes a
   store that the CPU enqueued earlier and that has not yet retired. This
   cross-master visibility point remains open.

The current interpreter's `retire_one()` waits for a CPU bus grant before
committing a queued word, and the scheduler advances peripherals/DMA during
that wait. This is the model's current policy, not proof of the silicon's
visibility ordering at a chopping or arbitration boundary. Do not change it
or encode it as a hardware fact without a combined hardware observation.

A useful future hardware test must separately record: the CPU store enqueue
point, the next DMA RAM-read grant, any CPU chopping window, the observed
DMA payload, and the final RAM value. It must compare a transfer with and
without a CPU-window opportunity and repeat with the pending store in the
same and a different 64-byte region. The test's expected result must come
from the console, not from this emulator's current scheduler.

Primary reference: PSX-SPX, DMA Channels, especially "CPU Operation during
DMA", CHCR chopping fields, and the linked-list/block arbitration notes:
https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/


### CPU W-buffer enqueue during DMA — four-toolchain regression validation

A focused interpreter regression now primes a cached instruction line, starts
DMA4 SPU, and executes the remaining cached store instructions while the DMA
transfer is active. The test verifies that the CPU can enqueue three further
RAM stores and reach the four-entry W-buffer capacity while DMA remains active.
It deliberately does not assert that DMA observes pending CPU stores, nor does
it assume the DMA owns the bus continuously on every cycle.

The test and build completed successfully on all four configured CI
toolchains for commit
`bd7d7eb8b67e7972bb7bf9ca1088210877453ca3`:

- GCC — Ubuntu: build and tests passed.
- Clang — Ubuntu: build and tests passed.
- MSVC — Windows: build and tests passed.
- AppleClang — macOS: build and tests passed.

Workflow: 50889794989
https://github.com/azzouziouwais350-code/NEMESIS/actions/runs/50889794989

This validates the CPU-side queue-admission scenario only. DMA visibility of
unretired W-buffer entries and exact retirement ordering at bus-yield or
chopping boundaries remain unresolved hardware questions.

### CPU W-buffer full-queue backpressure during DMA — four-toolchain validation

A follow-up interpreter regression extends the DMA queue-admission scenario to
the full-queue case. After priming a cached instruction line, starting DMA4
SPU, and filling all four W-buffer entries with cached CPU stores, the test
executes a further store. The fifth store enters the queue backpressure path:
it waits for a CPU bus grant, allows the DMA transfer to finish, retires the
oldest queued store, and then admits the new store while preserving a
four-entry queue. The test checks the queue front, DMA4 SPU CHCR BUSY state, and
the committed value of the oldest store.

GitHub Actions run 50892723722 completed successfully on all four configured
toolchains for commit
`a96049a650b3b5a628b93c91a245be5b9f87c9e6`:

- GCC — Ubuntu: build and tests passed.
- Clang — Ubuntu: build and tests passed.
- MSVC — Windows: build and tests passed.
- AppleClang — macOS: build and tests passed.

Workflow:
https://github.com/azzouziouwais350-code/NEMESIS/actions/runs/50892723722

This validates CPU-side queue-full backpressure while DMA is active. It does
not establish whether DMA reads observe CPU stores that remain pending in the
W-buffer, nor does it calibrate autonomous retirement or hardware retirement
latency. Those evidence gates remain open.

### Hardware-reference cross-check — full W-buffer during DMA

The queue-full backpressure regression is directly supported by the PSX-SPX
DMA description: during DMA the CPU may use the four-entry write queue, but
filling more than four entries stalls the CPU until the DMA finishes. The
fifth-store regression exercises this exact boundary with DMA4 SPU and
verifies that the blocked CPU store proceeds after the transfer completes.
This closes the evidence gap for the CPU-side full-queue stall condition; it
does not close DMA read visibility of still-pending CPU stores or autonomous
W-buffer retirement.

Reference: PSX-SPX, DMA Channels, CPU Operation during DMA:
https://psx-spx.consoledev.net/dev/ps1/system/dmachannels/

### DMA6 OTC wait followed by 64-byte W-buffer read hazard — four-toolchain validation

A combined CPU-interpreter regression now covers the ordering of two independently
modeled waits. It primes cached instruction lines, starts DMA6 OTC, and executes
cached CPU stores while the channel is active. The store sequence fills the
four-entry W-buffer, with two stores targeting the same physical 64-byte RAM
region, an interleaved store in another region, and a final store in a third
region.

A subsequent cached `LW` targets the first region. The test verifies that:

- DMA6 remains BUSY after the CPU stores have filled the queue.
- The CPU RAM read completes only after DMA6 has finished.
- The 64-byte hazard retires the FIFO through the newest conflicting store,
  including the older interleaved store from another region.
- The later store in an unrelated region remains queued.
- The committed RAM values, pending queue entry, load result, and Timer 0
  progression match the test's expected state.

The regression is intentionally about a **CPU read** after DMA completion. It
does not test whether DMA itself can observe an unretired CPU W-buffer entry,
and it does not establish autonomous W-buffer retirement during DMA windows.

GitHub Actions workflow `50910050740` completed successfully for commit
`471f314187c9e5aaad6abbe37b93652ffee32c22` on all four configured toolchains:

- GCC — Ubuntu: configure, build, and tests passed.
- Clang — Ubuntu: configure, build, and tests passed.
- MSVC — Windows: configure, build, and tests passed.
- AppleClang — macOS: configure, build, and tests passed.

Workflow:
https://github.com/azzouziouwais350-code/NEMESIS/actions/runs/50910050740

This closes the cross-platform validation gate for this combined regression.
The broader Phase D gates remain open: measured load-shadow overlap,
autonomous W-buffer retirement and its arbitration policy, DMA read visibility
of pending CPU stores, and hardware-correlated timing across DMA chopping and
instruction-fetch cases.


## Current platform validation scope

The main NEMESIS CI gate targets Linux and Windows: GCC and Clang on Ubuntu, plus MSVC on Windows. macOS/AppleClang has been removed from the required matrix and is postponed until macOS support is resumed. Historical workflow results recorded above remain historical evidence for the commits and toolchains tested at the time; they are not a requirement to keep macOS in the current matrix. This platform-scope change does not relax Phase D timing, DMA, lifecycle or differential-test requirements.


### Internal-memory arbitration regression coverage

The DMA4 CPU-wait regression in `tests/test_mips_bus_execution.cpp` verifies
that a cached scratchpad load can execute while DMA owns the shared bus, while
a following main-RAM load waits for the current DMA block to release it. This
supports the current synchronous-path distinction between CPU-private
scratchpad and DMA-contended main RAM. It does not validate a deferred internal
load backend or settle cross-master visibility of pending W-buffer stores.


### CI evidence for internal-memory arbitration documentation

GitHub Actions validated both latest documentation commits on the configured Linux/Windows matrix:

- 51025962879, commit `3151498390cad726d958b8608fc98fd0a502b176`: Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC build and test steps succeeded.
- 51025974521, commit `2ec41e98a7724d6a3aadc0f1f93dd0eb495eda78`: Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC build and test steps succeeded.

This confirms the existing codebase passes CI after the audit updates. It does not claim that a deferred RAM/scratchpad transaction backend has been implemented.
### KSEG0 scratchpad alias under DMA — Linux/Windows CI

The DMA4 CPU-wait regression now also checks a cached KSEG0 alias into the
1 KiB scratchpad while DMA owns the shared bus. The scratchpad load completes
without waiting for DMA, while the subsequent main-RAM load remains subject to
the live DMA CPU-wait policy. The instruction sequence was corrected to retain
the original RAM-load coverage after adding the alias case.

Workflow `51028096231` validated commit
`3db4178174d31515ffaa287a7fce9071252d5148` successfully on Ubuntu/GCC,
Ubuntu/Clang and Windows/MSVC, including configure, build and tests.

This is synchronous-path arbitration coverage. It does not qualify the
provisional RAM load-cycle count, establish deferred sampling, or resolve
DMA visibility of pending CPU W-buffer stores.


## DMA-delayed merge-load regression boundary (2026-12-23)

The interpreter regression suite now exercises both merge-load directions while OTC DMA owns the external bus:

- `LWL` at a nonzero byte offset reads the aligned RAM word after the CPU receives a bus grant, then preserves the untouched low destination lanes.
- `LWR` at a nonzero byte offset uses the same aligned-word arbitration path and preserves the untouched high destination lanes.
- The test primes the instruction cache before DMA starts, so instruction fetch does not mask the data-bus wait.
- While suspended, the instruction PC and destination GPR remain unchanged and no architectural pending load is published.
- After the grant, the expected merged value is scheduled as a load result; the following instruction observes the pre-load GPR value, and the destination is updated at the normal R3000A load-delay boundary.

This is functional regression coverage for the current deferred-load path, not a claim that OTC timing or the exact CPU sampling edge is hardware-cycle-accurate. The test covers one representative nonzero offset for each merge direction and a short OTC transfer. It does not qualify every byte lane, DMA channel, CPU-chopping window, simultaneous interrupt boundary, or interaction with a pre-existing pending load. Those combinations remain separate test/evidence work; do not infer them from this focused case.

The test-only commit `e5a7bbee8fb81c4e9a0eac1c20cb818cd69ec8b8` passed the required Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC CI jobs. No production timing behavior changed in that commit.

### DMA-delayed merge load with a pre-existing pending load — Linux/Windows CI

A follow-up interpreter regression covers the cross-product of external-bus
suspension and the architectural load shadow. It first issues an `LW` to a
GPR, then starts OTC DMA while that load result is still pending, and attempts
an `LWL` or `LWR` targeting the same GPR.

The regression verifies that the merge instruction remains at its original PC
while DMA blocks the data bus, the older pending load remains intact, and the
GPR continues to expose its pre-load value. Once the bus is granted, the older
load retires and the merge result becomes the new pending load. The following
instruction observes the older loaded value, while the merged value is
committed at the ordinary one-instruction load-delay boundary. Both merge
directions are covered with representative nonzero byte offsets.

Commit `8074cb54227fe407d5e24c8d3296299c57065eb8` passed GitHub Actions run
`51365822338` on all required configurations:

- Ubuntu/GCC — build and tests passed.
- Ubuntu/Clang — build and tests passed.
- Windows/MSVC — build and tests passed.

Workflow: https://github.com/azzouziouwais350-code/NEMESIS/actions/runs/51365822338

This test is regression evidence for the current continuation and load-shadow
state transitions. It does not establish hardware-exact OTC transfer timing,
all byte-lane cases, or behavior under every interrupt/exception boundary.
No production code or timing constants changed in this test commit.

