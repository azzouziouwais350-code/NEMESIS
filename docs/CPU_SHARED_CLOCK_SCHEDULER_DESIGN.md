# CPU Shared Clock Scheduler — Design and Integration Contract

Status: Phases A–C are implemented on the feature branch and validated across GCC, Clang, MSVC, and AppleClang. Phase D is active. Differential coverage includes architectural RAM execution, load/branch delays, AdEL exception state including an exception in a branch delay slot, HI/LO arithmetic and interlock state, timer progression, SIO0 controller polling, SIO1 transmission, CD-ROM sector timing, DMA6 OTC transfer/arbitration, and DMA4 SPU transfer in both directions. The DMA4 direction tests compare MADR/BCR/CHCR at every cycle boundary and final transferred data; workflow run `50660926343` passed GCC, Clang, MSVC, and AppleClang.

## Scope

Define one owner for elapsed CPU clocks shared by the R3000A, DMA controller, timers, SIO0/SIO1, CD-ROM, and interrupt synchronization. This is a prerequisite for connecting a persistent CPU-load continuation to the live interpreter.

The scheduler must not replace the live DMA controller, invent bus grants, or reinterpret external-bus waveform timing as total CPU instruction latency.

## Verified current implementation

The following observations were checked against the current `feature/r3000a-multiply-divide` sources.

### Peripheral/DMA clock advancement

`PsxBus::advance_cpu_cycles(cycles)` advances, in order:

1. SIO0;
2. SIO1;
3. timers;
4. CD-ROM;
5. the live `DmaController::advance_dma_bus(..., cycles)`.

This is currently the single bus-side peripheral advancement entry point. DMA arbitration and ownership remain inside `DmaController`.

`PsxBus::cpu_bus_available_for(address, is_read)` delegates CPU eligibility to `DmaController::bus_available_for_cpu(...)`. A new scheduler must continue to use this live decision; `ExternalBusArbiterState` is not a substitute for DMA ownership.

### Eager cycles inside the interpreter memory adapter

The private `CpuBusMemory` adapter in `engine/src/mips/interpreter.cpp` currently advances time eagerly in two places:

- `wait_for_bus`: while the live bus denies the CPU, it advances `PsxBus` by one cycle, advances HI/LO by one cycle, and synchronizes COP0 Cause.IP2 from the interrupt controller.
- `retire_one`: after a queued W-buffer write is successfully made visible and removed from the queue, it advances `PsxBus` and HI/LO by one cycle, then synchronizes Cause.IP2.

The W-buffer write is therefore visible before the retirement cycle is advanced. This ordering is observable and must be retained.

### Deferred instruction cycles

`step_instruction_impl` initializes `elapsed_cycles` to one. It calculates instruction cycles, adds instruction-cache refill cost and HI/LO interlock cost, advances HI/LO itself (except when starting a new HI/LO operation), and returns the aggregate through `elapsed_cycles`.

The public `step_instruction(CpuState&, PsxBus&)` wrapper then advances `PsxBus` by that aggregate after `step_instruction_impl` returns.

Consequently, current execution has two timing paths:

- eager cycles: bus + HI/LO + interrupt-line synchronization inside `CpuBusMemory`;
- deferred cycles: HI/LO inside `step_instruction_impl`, then bus/peripherals in the outer wrapper.

They are intentionally distinct today. A scheduler integration cannot simply add a second call to `advance_cpu_cycles` or replay eager cycles from the aggregate.

## Required ownership model

Introduce one scheduler object at the public interpreter-step boundary, with references to the live `PsxBus` and `CpuState`. The scheduler owns cycle advancement and IRQ-line synchronization for that step.

Its responsibilities are deliberately narrow:

- apply each elapsed CPU cycle to `PsxBus::advance_cpu_cycles(1)` exactly once;
- apply the same elapsed cycle to `CpuState::advance_hilo_cycles(1)` exactly once, subject to the existing HI/LO operation-start semantics;
- synchronize COP0 Cause.IP2 after peripheral advancement at the same points as the current implementation;
- account for eager wait/W-buffer cycles separately from instruction/fetch/interlock cycles;
- expose a per-step ledger sufficient to prove that no cycle is omitted or replayed.

It must not own DMA arbitration. It must not independently advance DMA, timers, SIO, CD-ROM, or external-bus waveform state.

## Migration sequence

### Phase A — scheduler primitive, no interpreter behavior change

Create a small scheduler/ledger abstraction and unit-test it against fake or instrumented advancement endpoints. Prove:

- a requested cycle is applied once to the bus and once to HI/LO;
- endpoint and IRQ callbacks satisfy the scheduler's non-throwing contract;
- zero cycles are a no-op;
- multi-cycle advancement preserves order;
- the exact per-cycle order is bus/peripherals, HI/LO, then IRQ synchronization; bus-only cycles preserve bus/peripheral then IRQ order without aging a newly-started HI/LO operation;
- counter overflow is rejected or safely bounded;
- a failed/invalid scheduler transition leaves its ledger unchanged.

Do not yet replace the interpreter's existing advancement sites.

### Phase B — route eager adapter cycles through scheduler

Status: initial integration implemented and validated by the four-platform CI run `50650804442` (GCC, Clang, MSVC, AppleClang all successful).

`CpuBusMemory` now receives a per-instruction `CpuSharedClockScheduler` and routes eager wait/W-buffer retirement cycles through it instead of directly advancing bus and HI/LO. The scheduler remains scoped to the current instruction. Deferred instruction cycles still use the existing outer wrapper and are intentionally not migrated in this phase.

Preserve exact ordering:

- wait cycle: bus/peripherals advance, HI/LO advances, then Cause.IP2 synchronization;
- W-buffer retirement: RAM write succeeds, queue entry is removed, then one bus/HI/LO cycle advances, then Cause.IP2 synchronization.

A failed W-buffer write must not consume a retirement cycle. Scheduler overflow is propagated as an unmapped memory result rather than allowing a stalled wait loop to continue without advancing time.

### Phase C — route instruction cycles through scheduler

The scheduler provides `advance_bus_cycles` for the cycle budget consumed by a newly-started MULT/DIV operation. Its unit test proves that peripherals and IRQ synchronization advance while the HI/LO ledger remains unchanged. The live bus-backed interpreter uses this path for newly-started MULT/DIV instructions.

`step_instruction_impl` now reports a `CpuInstructionTiming` result for the bus-backed path rather than independently advancing HI/LO. The `GuestMemory` reference path retains its existing synchronous timing behavior. The bus-backed wrapper applies deferred cycles through `advance_cycles` or `advance_bus_cycles` according to whether the decoded instruction starts a new HI/LO operation. An MFHI/MFLO interlock is advanced through the shared scheduler before the instruction executes, so the HI/LO result is ready when the register is read; those stall cycles are excluded from the post-execution remainder. Keep the existing distinction between:

- base instruction cycle;
- instruction-cache refill cycles;
- load access timing estimate;
- HI/LO interlock stall;
- eager bus wait cycles already applied by the adapter;
- instructions that start a new HI/LO operation.

The public step boundary applies only the not-yet-accounted deferred cycles through the shared scheduler. It must not replay eager cycles. Pre-decode failures and interrupt entry advance bus/peripherals without aging HI/LO, while decoded ordinary instructions advance both domains and MULT/DIV start cycles use the bus-only path.

HI/LO operation completion ordering must match the current synchronous interpreter exactly. The scheduler's bus-only advancement path is reserved for cycles consumed by an instruction that starts a new MULT/DIV operation, so those cycles cannot immediately age the newly-created result latency. In particular, starting MULT/DIV must not immediately consume the newly created operation's latency as if it were a pre-existing operation.

### Phase D — differential and timing regression

Status: Phase D remains active and is not an integration gate pass. The validated regression set currently contains:

- Architectural oracle: identical RAM-only instruction streams run through synchronous `GuestMemory` and live `PsxBus` execution. Per-step comparisons cover GPRs, COP0, HI/LO, PC/next-PC, branch-delay state, pending-load state, and RAM. A second differential case compares unaligned-LW AdEL Cause, BadVAddr, Status, EPC, and exception-vector state.
- HI/LO architectural oracle extension: the reference and scheduled paths execute MULTU/MFLO/DIVU/MFLO and compare `hilo_busy_cycles()` at each instruction boundary, then verify the resulting GPR, HI, and LO values. Workflow run `50665006199` completed successfully on GCC, Clang, MSVC, and AppleClang.
- Branch-delay exception oracle: an unaligned LW in a taken branch's delay slot compares the reference and scheduled CPU state after each instruction, including BadVAddr, Status, Cause, EPC, PC, and next-PC. Final checks require EPC to identify the branch, Cause.BD to be set, and the AdEL exception code and BadVAddr to match. Workflow run `50665119705` completed successfully on GCC, Clang, MSVC, and AppleClang.
- Timer differential: direct bus advancement versus scheduler advancement compares timer counter/mode, target IRQ, interrupt-controller status/pending, and all four scheduler ledger counters. A strengthened case now compares every one-cycle boundary, including the first asserted target IRQ, and checks that the scheduled IRQ callback mirrors the level into COP0 Cause.IP2. Workflow run `50658825944` passed GCC, Clang, MSVC, and AppleClang.
- SIO0 differential: controller polling compares all received bytes, status, interrupt state, and 10,000 scheduled cycles.
- SIO1 differential: serial transmit compares the transmitted byte, status, interrupt state, and 7,880 scheduled cycles.
- CD-ROM differential: a READ N command compares status and interrupt-controller state after one normal sector period.
- DMA6 OTC differential: direct and scheduled clocks are advanced one cycle at a time for 64 cycles. Each boundary compares DMA bus ownership, CPU bus availability, and MADR/BCR/CHCR; final checks compare interrupt state, scheduler ledger, and the generated OTC linked-list words. Workflow run `50661054185` passed GCC, Clang, MSVC, and AppleClang.
- DMA4 SPU transfer differential: RAM-to-SPU and SPU-to-RAM paths each advance direct and scheduled buses one cycle at a time for 512 cycles. Both compare bus ownership/CPU eligibility and MADR/BCR/CHCR at each boundary, plus final interrupt state, scheduler ledger, and transferred data. Workflow run `50660926343` passed GCC, Clang, MSVC, and AppleClang.
- W-buffer retirement clock differential: two identical bus-backed instruction sequences are compared, with the measurement path forcing one oldest-entry retirement on its fifth store. Timer 0 independently measures elapsed bus clocks; the retirement path must consume exactly one additional cycle while the committed store becomes visible and both queues retain four entries. Workflow run `50654903556` passed all four compiler jobs.
- DMA-owned CPU-wait clock regression: while DMA4 owns main RAM, a CPU load waits while scratchpad remains accessible. Timer 0 advances across the blocked load, proving that wait cycles are not dropped. Workflow run `50655102626` passed GCC, Clang, MSVC, and AppleClang.
- IRQ synchronization during DMA wait: Timer 0 is armed only after DMA4 acquires the bus, then reaches its IRQ target during the blocked CPU load. The regression checks the timer interrupt-controller status bit, controller pending state, and COP0 Cause.IP2 after the waiting instruction returns. Workflow run `50658396784` passed GCC, Clang, MSVC, and AppleClang.

Existing live-interpreter regressions additionally cover DMA-owned CPU waits, scratchpad access while DMA owns main RAM, W-buffer FIFO/byte-lane behavior, read-after-write drains, DMA ordering against buffered stores, cached/uncached access, and HI/LO interlocks. These are not all scheduler-vs-direct differential tests: the DMA4 wait check is a monotonic timer regression, while the W-buffer retirement test independently measures the exact one-cycle delta with Timer 0. The idle-execution test also records that unrelated cached instructions do not currently trigger autonomous W-buffer retirement; do not describe that behavior as hardware-accurate. The latest W-buffer test extensions inspect exact FIFO addresses, payloads, and byte-enable masks for partial SB/SH stores, normal retirement, and a fifth store blocked while DMA owns the bus. The partial-store payload/lane test passed all four compiler jobs in workflow `50662427474`; the DMA-owned FIFO test passed all four in workflow `50662487931`. A new W-buffer read-after-write differential test compares two live interpreter/bus instances: one dependent cached load targets the first of three queued stores, while the other targets the final queued store. It verifies that the first case retires only the FIFO prefix through the matching word, the second retires all three writes in order, the pending load values are committed after the load-delay instruction, and the Timer 0 cycle delta is exactly two cycles. Workflow run `50674071374` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This closes the targeted read-after-write FIFO-prefix differential. A separate DMA6 OTC case now fills the W-buffer with a store, starts DMA6, and executes a dependent cached load to that same word while DMA owns the bus. It verifies the load remains pending, the destination GPR is unchanged, the queued store drains only after DMA releases the bus, Timer 0 IRQ state and COP0 Cause.IP2 are synchronized at the wait boundary, and the dependent load commits after its delay instruction. Workflow run `50675492181` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This validates the tested DMA6 OTC/read-drain path only; other DMA modes remain separate coverage gates. Queue wrap-around now has a focused ring-buffer regression that performs 16 repeated four-entry fill, two-entry partial-drain, two-entry refill, and FIFO-empty cycles, exercising both physical ring indices across the array boundary. Workflow run `50675665075` passed Build and Test on GCC, Clang, AppleClang, and MSVC. A live-interpreter overlapping-lane regression now queues SB at lane 1, SH at lanes 2–3, then SB at lane 3 before a dependent cached LW. It checks each FIFO payload/byte-enable mask and verifies the later SB wins lane 3 (`0x443311DD`) after the read drain and load-delay instruction. Workflow run `50675754499` passed Build and Test on GCC, Clang, AppleClang, and MSVC. Independent interpreter cache regressions now also cover direct-mapped index conflicts, KUSEG/KSEG0 physical aliases, explicit alias invalidation, conflict eviction, and full reset invalidation; workflow run `50665706899` passed GCC, Clang, MSVC, and AppleClang. A separate interrupted-refill case verifies that successful words remain valid after a later backing read fails and that retry fills only the missing suffix; workflow run `50665816354` passed all four compiler jobs. The independent cache timing contract also checks cold-refill word counts and latency, resident hits, KUSEG/KSEG0 aliases, and KSEG1 bypass behavior; workflow run `50665547692` passed all four compiler jobs. A further regression confirms that KSEG1 observes updated backing RAM while leaving a resident KSEG0 line untouched until explicit invalidation; workflow run `50666133583` passed GCC, Clang, MSVC, and AppleClang. I-cache configuration coverage also verifies IBLKSZ-limited fills from word zero, suffix completion on later-word misses, zero-encoding normalization, cache-disabled direct reads, and fresh refill after re-enabling; workflow run `50666413590` passed GCC, Clang, MSVC, and AppleClang.

 A new DMA2/GPU linked-list versus DMA6/OTC contention replay now covers a genuinely simultaneous arbitration boundary. The fixture uses a two-node GPU linked list with one payload word per node and an eight-word OTC chain. GPU completes its first node, then its inter-node CPU slot allows OTC to receive its first word; on the following clock both channels are eligible, so the programmed DPCR order determines the next grant. The test runs both priority orders and verifies the actual winner at that shared arbitration point. For every clock it compares DMA2 and DMA6 MADR/BCR/CHCR, DICR, interrupt status, GPU payload, all OTC destination words, DMA ownership, and CPU availability against a freshly configured bus replayed from reset. Final checks cover both payloads, the complete OTC reverse chain and terminator, both channel completion flags, the master flag/IRQ, and CPU bus release. Workflow `50752575030` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This closes only the tested two-node GPU linked-list/eight-word OTC configuration and the two tested DPCR priority orders; other packet lengths, chain sizes, and simultaneous channel pairs remain open.An independent DMA5/PIO versus DMA6/OTC arbitration replay oracle now advances one live bus cycle at a time and compares each boundary with a freshly configured independent bus replayed from reset to the same cumulative cycle. Both channels are enabled at equal priority and target the same RAM word: DMA5 is immediately eligible, while DMA6 must complete its three-clock startup interval before its OTC write takes effect. Each boundary compares both channels' MADR/BCR/CHCR, DICR, RAM contents, interrupt-controller status, PIO output consumption, DMA bus ownership, and CPU bus eligibility. The expected sequence is checked explicitly: PIO writes the shared word on cycle one, the OTC startup interval preserves it on cycles two and three, and OTC replaces it with the linked-list terminator on cycle four. Workflow run `50678899910` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This validates only this equal-priority DMA5/PIO versus DMA6/OTC arbitration sequence; other priority combinations, competing channels, and transfer modes remain open. A separate full DMA6 OTC replay oracle now covers an eight-word reverse-linked transfer from startup through completion. It advances the live bus one clock at a time and compares each cumulative boundary against a fresh replay from reset, including DMA6 MADR/BCR/CHCR, DICR, interrupt status, RAM chain contents, DMA ownership, and CPU eligibility. The three-clock startup interval is checked separately from the eight per-word grants; the test verifies the descending pointer chain, terminal `0x00FFFFFF` link, completion flag, and DMA IRQ. The exact eight-word schedule is covered; other OTC lengths, competing-channel combinations, and CPU access interleavings remain separate gates. The oracle was first validated on all four compiler jobs in workflow `50680707033`. A DMA4/SPU plus DMA6/OTC differential replay fixture now exercises the exact one-word OTC and two one-word SPU-block setup under both DPCR priority encodings. It advances the live bus one clock at a time and compares every cumulative boundary with an independently configured bus replayed from reset, including both channels' MADR/BCR/CHCR, DICR, IRQ status, the OTC destination word, the two SPU destination halfwords, DMA ownership, and CPU eligibility; final checks require both channel completion flags, the master flag/IRQ, the OTC terminator, and the complete SPU payload. **Scope limitation:** this is not a simultaneous-arbitration test. DMA6's one-word OTC transfer completes after its three-clock startup, whereas DMA4's first SPU request has a 220-clock initial delay. The two requests therefore do not contend for the bus in this fixture. The test only checks replay equivalence under both DPCR encodings; actual simultaneous DMA4/DMA6 arbitration remains an open gate. Runtime tests establish actual simultaneous arbitration for DMA0/MDEC and DMA5/PIO with both requests immediately ready. Both priority orderings are checked. The differential replay now uses two-word transfers per channel and compares each of four cumulative clock boundaries against a fresh reset replay. It checks both channels' MADR/BCR/CHCR, DICR, IRQ status, ordered device payloads, DMA ownership, CPU availability, and final completion flags/master IRQ. The selected higher-priority channel retains grants for its two-word transfer before the lower-priority channel completes its two words; the opposite DPCR encoding is tested independently. The earlier one-word version and its register-comparison correction passed all four compiler jobs in workflow `50683682661`; the documentation correction passed all four in workflow `50683948064`. The first sustained-transfer attempt exposed an incomplete DICR test fixture: DMA5's completion interrupt-enable bit was omitted. Commit `190c8bc` corrects the fixture by enabling both channel flags and the master interrupt; workflow `50684230740` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This validates the tested two-word MDEC/PIO RAM-to-device scenario in both priority arrangements; other transfer lengths, directions, and competing channel pairs remain separate coverage gates. A further equal-priority replay configures DMA0/MDEC and DMA5/PIO at priority zero with both channels immediately ready and enabled. Four successive word grants are checked against a fresh reset replay at every cumulative clock: DMA5, DMA0, DMA5, then DMA0. The oracle compares both channels' MADR/BCR/CHCR, DICR, interrupt status, received payload sequences, DMA ownership, and CPU eligibility; it also checks each channel's own BUSY-clear boundary and the completion flags/master IRQ. Code workflow `50685759287` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This establishes the tested equal-priority two-word MDEC/PIO schedule in this controller model; it is not an independent hardware trace and does not close other equal-priority channel pairs or transfer modes. Its large `PsxBus` fixtures were moved to heap allocation to reduce test-thread stack usage and avoid potential stack pressure; this storage-only adjustment is in commit `855b2d4`, validated in workflow `50682027029`.

The live bus-execution suite also contains a shared-clock I-cache timing regression: identical ADDIU instruction streams are fetched through cached KSEG0 and uncached KSEG1 mappings, with Timer 0 observing the cold cached refill (`InstructionCache::miss_cycles`), the uncached one-cycle fetch, and the subsequent cached hit. This verifies that refill latency reaches the peripheral clock once and that a resident hit does not repeat the refill cost. The two `PsxBus` fixtures are heap-allocated to avoid exhausting the smaller default Windows test stack. Workflow run `50667184894` passed GCC, Clang, AppleClang, and MSVC, including the Windows test executable after moving the large bus fixtures off the stack.

The scheduler primitive also has a focused bus-only accounting regression: three bus-only cycles advance the bus and IRQ synchronization ledger without aging HI/LO, a zero-cycle request is a no-op, and subsequent ordinary cycles advance both bus and HI/LO counters. Workflow run `50667638096` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

A live-device bus-only differential now compares two independent `PsxBus` instances cycle by cycle across Timer 0 target IRQ assertion. It verifies timer counter/mode, interrupt status/pending, COP0 Cause.IP2 synchronization, and scheduler ledger accounting while HI/LO remains untouched. The two large bus fixtures are heap-allocated to stay within the Windows test-thread stack. Workflow run `50668099250` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

A mixed eager/deferred live Timer 0 differential now compares the scheduled bus against an independently advanced `PsxBus` reference. The first three cycles are consumed eagerly through `advance_bus_cycles` (peripherals and IRQ synchronization, without HI/LO aging); the following four use ordinary `advance_cycles` (bus, HI/LO, then IRQ synchronization). Every boundary compares timer counter/mode, interrupt status/pending, COP0 Cause.IP2, and all scheduler ledger counters. Workflow run `50668171643` passed Build and Test on GCC, Clang, AppleClang, and MSVC.




A concurrent serial/CD-ROM differential now advances SIO0 controller polling, SIO1 UART transmission, and CD-ROM read timing over the same shared bus clock while comparing an independently advanced `PsxBus` reference. The test checks the SIO0 response sequence, SIO1 transmitted byte, device status, interrupt-controller status/pending state, and scheduler ledger. SIO1 is configured with a running baud clock before transmission begins. Workflow run `50669694108` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

The full W-buffer queue IRQ boundary now has a focused live-device regression. Four stores fill the queue; Timer 0 is then armed with its target IRQ, and a fifth store forces the oldest queued write to retire. The test verifies that the retired write is visible, the next entry remains buffered, Timer 0 asserts its interrupt, the interrupt controller reports it pending, and COP0 Cause.IP2 is synchronized during that retirement boundary. Workflow run `50668542390` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

A DMA6 MMIO-wait IRQ regression now arms Timer 0 after DMA6 owns the bus, then executes a cached MMIO read while the bus remains unavailable. It verifies the CPU load remains pending and the destination register unchanged, while Timer 0 asserts its IRQ, the interrupt controller reports it pending, and COP0 Cause.IP2 is synchronized before the blocked access returns. Workflow run `50673562928` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This validates this specific DMA6/MMIO wait boundary; other MMIO access widths, read-side effects, and wait boundaries remain open.

A GPU DMA2 linked-list CPU-wait IRQ regression now arms Timer 0 only after DMA2 has acquired the bus, then performs a cached dependent RAM load while the first linked-list node is active. The test verifies the load remains pending, the destination GPR remains unchanged, and Timer 0's IRQ reaches the interrupt controller and COP0 Cause.IP2 during the blocked access. It retains the existing checks for the first node payload, the CPU inter-node slot, and completion of the second node. Workflow run `50676034995` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

An independent GPU DMA2 CPU-wait differential now compares the live scheduled interpreter with a synchronous reference on separate `PsxBus` and `CpuState` instances. Both execute a two-node linked-list transfer with distinct GPU payloads. The oracle compares CPU architectural state, DMA2 MADR/BCR/CHCR, RAM, Timer 0, bus ownership and CPU eligibility, interrupt-controller status/pending state, COP0 Cause.IP2, GPU sink payload/count, and the scratchpad/main-RAM load sequence including load-delay completion. Timer 0 is armed while DMA2 owns the bus; the reference advances bus cycles directly until the CPU grant becomes available, preserving the CPU inter-node slot boundary. Both large bus and CPU fixtures are heap-allocated to stay within the Windows test-thread stack. Workflow run `50677606227` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This validates the tested GPU DMA2 linked-list wait sequence and its compared state only; it does not close all DMA2 transfer timing or other DMA-mode differential gates.

The DMA controller's GPU DMA2 linked-list regression now checks the transfer at every individual bus clock rather than only at packet boundaries. For the first node, it verifies the ten setup clocks, each GP0 payload grant, continued CHCR BUSY state, and that the DMA completion flag remains clear. It then checks the one-cycle CPU inter-node slot, followed by the second node's ten setup clocks and final payload grant; on completion it verifies CHCR BUSY clears, the DMA completion flag is asserted, and the bus is released. Workflow run `50678277400` passed Build and Test on GCC, Clang, AppleClang, and MSVC. A separate replay oracle now advances one live bus exactly one clock at a time and compares each boundary with a freshly configured independent bus replayed from reset to that cumulative clock. At all 24 clocks it compares CHCR, DICR, MADR, IRQ status, DMA bus ownership, CPU bus eligibility, and GP0 payload history; it also checks the expected node setup/payload schedule, inter-node CPU slot, and final completion/IRQ state. Workflow run `50678589213` passed Build and Test on GCC, Clang, AppleClang, and MSVC. The replay validates this two-node DMA2 linked-list schedule; it does not establish timing for every DMA2 mode or every possible competing DMA request.

The GPU DMA2 linked-list wait regression now also executes a CPU load from the scratchpad while DMA2 owns the external RAM bus. It verifies the scratchpad load completes and produces `0xCAFEBABE` without releasing DMA bus ownership; the following main-RAM load remains blocked until the linked-list transfer reaches the expected CPU-eligible interval. The test then checks Timer 0 IRQ visibility and COP0 Cause.IP2, confirms both GPU node payloads, and retires the dependent main-RAM load with the expected value. Workflow run `50676399982` passed Build and Test on GCC, Clang, AppleClang, and MSVC. A separate live-interpreter store regression now executes `SW` to scratchpad after GPU DMA2 has acquired the external RAM bus. The test verifies DMA2 owns the external bus immediately before the `SW` executes, then confirms the scratchpad word is updated. It deliberately makes no assertion about whether DMA2 is still active at the later observation point, avoiding assumptions about linked-list progress during the store. Workflow run `50676831428` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

A DMA4 SPU inter-block scheduling regression now separates CPU execution during the FIFO-drain interval from CPU execution after the transfer has actually completed. With a two-block transfer, the test verifies that a RAM load can complete during the inter-block gap while CHCR remains BUSY, then advances through the second block, checks that DMA bus ownership and CHCR BUSY are cleared, and verifies a subsequent CPU RAM load. Workflow run `50670823101` passed Build and Test on GCC, Clang, AppleClang, and MSVC. This is live interpreter boundary coverage, not yet a two-instance DMA4 CPU differential; the corresponding device-state differential gate remains open.

An independent DMA4 CPU-wait differential now compares the live scheduled interpreter against the synchronous `execute_instruction` reference on separate `PsxBus` instances. The reference advances bus clocks directly through the DMA-owned wait and applies the documented load-cycle baseline; the scheduled path uses the normal interpreter adapter. The test checks CPU architectural state (including GPRs, COP0, PC/next-PC, delay slot, HI/LO, and pending-load state), DMA MADR/BCR/CHCR, Timer 0, RAM, bus ownership and CPU eligibility, interrupt status/pending state, and transferred SPU RAM words. It also verifies scratchpad access while DMA owns main RAM, then compares the blocked main-RAM load and its retirement. The two large Timer 0 differential bus fixtures were moved to heap allocation to keep the Windows test stack within limits. Workflow run `50672666096` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

A DMA4 RAM-to-SPU first-block replay oracle has been added to the DMA controller tests. It advances one live bus by one clock at a time and compares each cumulative boundary against a freshly configured independent bus replayed from reset. Each boundary compares DMA4 MADR/BCR/CHCR, DICR, interrupt status, DMA bus ownership, CPU bus eligibility, and the 16-word SPU destination window. The startup threshold is checked explicitly: the first destination word remains untouched before cycle 220; at cycle 220 the first word is transferred, MADR advances by 64 bytes, BCR decrements by one block, and CHCR remains BUSY because a second block is configured. This is a first-block startup/replay oracle only; later SPU FIFO drain, inter-block timing, second-block completion, and complete DMA4 device-state equivalence remain separate gates. The implementation is in commit `3284d5e`; workflow `50679168418` passed Build and Test on GCC, Clang, AppleClang, and MSVC. A separate full two-block RAM-to-SPU replay oracle now continues through FIFO drain, the inter-block request delay, the second block, and final completion. At each cumulative clock, the live bus is compared with a newly configured bus replayed from reset; comparisons include MADR/BCR/CHCR, DICR, interrupt status, DMA bus ownership, CPU eligibility, and all 32 destination words. It explicitly preserves the 220-clock first-block boundary, detects final CHCR BUSY clearing without hard-coding the second-block completion clock, and checks DMA4 completion flag/IRQ plus bus release and all transferred payload words. The replay horizon is bounded at 2,048 clocks; the bound includes the configured 16-word FIFO-drain interval and is a safety limit, not a claimed hardware completion timestamp. Commit `b9fe4cd` passed Build and Test on GCC, Clang, AppleClang, and MSVC in workflow `50679830497`. This validates this exact two-block RAM-to-SPU configuration, not every DMA4 direction, block geometry, device timing configuration, or competing-channel combination. A corresponding full two-block SPU-to-RAM replay oracle now covers the reverse transfer direction. It seeds a 32-word SPU source window, advances a live bus one clock at a time, and compares each cumulative boundary against an independent bus replayed from reset. The comparisons include DMA4 MADR/BCR/CHCR, DICR, interrupt status, DMA bus ownership, CPU eligibility, and all 32 destination RAM words. It verifies the first-block startup boundary, detects final CHCR BUSY clearing, and checks the complete payload, DMA4 completion flag/IRQ, and bus release. Commit `000ad69` passed Build and Test on GCC, Clang, AppleClang, and MSVC in workflow `50680118375`. This validates this exact two-block SPU-to-RAM configuration, not every DMA4 transfer geometry or competing-channel combination.

The current set is materially broader, but it is still not a complete per-subsystem timing ledger or a proof of full device-state equivalence.

The following remain explicit differential or integration checks, rather than claims that the current regression set is complete:

- Broader DMA-owned bus-wait differential coverage across additional DMA modes and grant boundaries, including complete device-visible state beyond the currently compared DMA4/SPU and DMA2/GPU paths, Timer 0, RAM, interrupt, and bus-eligibility fields;
- W-buffer read-after-write ordering and queue-drain behavior under scheduler timing across additional access patterns; the FIFO-prefix, DMA6-blocked drain, ring wrap-around, and overlapping-byte dependent-read cases are now covered, but broader access combinations remain open;
- IRQ assertion and Cause.IP2 synchronization at additional distinct wait and MMIO boundaries; focused regressions now cover DMA4/SPU RAM waits, DMA6/OTC RAM and MMIO waits, GPU DMA2 linked-list RAM waits, and W-buffer retirement, but other wait classes and MMIO access widths/read-side effects remain open;
- Complete device-visible state comparison across mixed eager waits and deferred instruction cycles, beyond the currently validated Timer 0 mixed-cycle differential.

HI/LO latency and MFHI/MFLO interlock are already covered by the architectural timing oracle and the live interpreter regressions listed above. Load-delay and branch-delay behavior are also covered by the RAM-only differential stream and the branch-delay AdEL oracle. Those existing tests remain regression coverage, not a substitute for the remaining device-state comparisons.

The same input program must produce identical architectural CPU state and device-visible state before and after the scheduler migration.

An interrupt-entry timing regression now compares an instruction-cache miss against an uncached instruction fetch with the same pending hardware interrupt. It verifies the distinct fetch-clock costs reach Timer 0, the exception vector/EPC and stacked Status are correct, the instruction does not execute, and COP0 Cause.IP2 remains synchronized after exception entry. Workflow run `50671746638` passed Build and Test on GCC, Clang, AppleClang, and MSVC.

## Critical invariants

1. **One cycle, one owner:** every CPU cycle reaches the live bus/peripheral clock once and HI/LO timing once.
2. **No second DMA arbiter:** CPU eligibility always comes from the live `DmaController`.
3. **No hidden replay:** eager wait/W-buffer cycles are excluded from the deferred-cycle remainder.
4. **Preserve write visibility:** a W-buffer write becomes visible before its retirement cycle advances.
5. **Preserve interrupt ordering:** Cause.IP2 reflects the live interrupt controller at the same synchronization boundaries.
6. **Preserve HI/LO start semantics:** a newly started operation is not aged by cycles that precede its start.
7. **No waveform conflation:** external-bus strobe phases are not automatically equated with instruction-level cycle estimates.
8. **Reference path remains available:** keep the existing synchronous execution path as the differential oracle until all regression gates pass.

## Integration gate

Do not connect `CpuLoadExecutionState` to `step_instruction_impl` until Phases A–D pass on GCC, Clang, MSVC, and AppleClang. The first deferred memory tier remains RAM/scratchpad only. MMIO reads remain synchronous until each device's access width and read-side effects are individually characterized.
