# CPU-visible MMIO read side-effect audit

Status: source-level inventory for executor planning. This is not a hardware-accuracy certification and does not change runtime behavior.

## Scope and verified implementation shape

The live interpreter's `CpuBusMemory::read8/read16/read32` calls `PsxBus::read*` synchronously after W-buffer/DMA preflight. The bus methods dispatch by physical address and width. A future deferred load executor must preserve the exact width-specific device method; it must not replace every access with a generic 32-bit read.

The current external-bus dispatcher callback returns one assembled 32-bit sample on the final active strobe. That abstraction is safe only when the device's architectural access is genuinely one atomic read at that point, or when the value has already been assembled without repeating side effects. It is not a general substitute for the existing width-specific `PsxBus::read8/read16/read32` methods.

## Conservative read inventory

| Mapping / API path | Existing read dispatch | Side-effect classification for executor |
|---|---|---|
| Main RAM | `GuestMemory::read8/read16/read32` | Read-only memory access; suitable first executor target after address/width validation. |
| Scratchpad | `GuestMemory` through normal memory path | Read-only storage; suitable with CPU-private access rules preserved. |
| CD-ROM registers | `CdromController::read_register` for byte reads | Treat as potentially stateful until each register's index/interrupt/data FIFO semantics are audited. Do not widen or repeat. |
| SIO0 data | `read_data`, `read_data16`, `read_data32` | Destructive FIFO read; width-specific consumption is observable. Preserve exact width and exactly-once behavior. |
| SIO1 data | `read_data`, `read_data32` | Destructive FIFO read; wide read can consume multiple queued bytes. Preserve exact width and exactly-once behavior. |
| SIO status/control | `status()`, `read16()` | Register snapshot; individually verify any read-to-clear/latch behavior before treating as side-effect-free. |
| Interrupt status/mask | direct status/mask getters | Non-destructive snapshot in current implementation. |
| MDEC data | `read_data()` | Treat as destructive/streaming FIFO access unless implementation proves otherwise. Never retry after successful sample. |
| MDEC control/status | `read_status()` | Status snapshot; audit register-specific effects before generalizing. |
| GPU GPUREAD | `read_gpuread()` | Treat as destructive FIFO/data-port access; exactly-once and 32-bit width required. |
| GPU GP1 status | `read_gp1_status()` | Status snapshot; still preserve 32-bit mapping. |
| SPU register file | `read16()` / `read32()` | Width-specific register access; audit register side effects and unsupported widths before widening. |
| Timers | `TimerController::read16()` | Width-specific timer register access; preserve mapping and audit latch/reset semantics. |
| DMA registers | `DmaController::read32()` | Register snapshot; retain exact 32-bit-only mapping and any read semantics. |
| Expansion/device timing registers | direct field snapshots | Non-destructive configuration reads in current implementation. |

This table deliberately marks uncertain mappings conservatively. It is an implementation-risk classification, not a claim that every listed status register has a read side effect.

## Non-negotiable executor rules

1. **Keep the access width.** The current bus exposes distinct byte, halfword and word paths. A word callback must not silently replace a byte/halfword read.
2. **No speculative callback.** Address mapping, privilege, alignment, W-buffer ordering, DMA grant and timing validation must all pass before a device method is invoked.
3. **No retry after observable success.** Once a FIFO/data-port read returns successfully, store the result in persistent continuation state. A pause, interrupt, exception or resume must not call the device again.
4. **No multi-strobe inference.** Four physical byte strobes do not automatically mean four device method calls; nor do they automatically mean one atomic word call. Establish the hardware-visible device access granularity for each region.
5. **No callback failure after side effect.** A callback may report failure only if no externally visible read-side effect occurred. If the device method can consume data and then fail later, split validation from commit or return a structured result that preserves the consumed value.
6. **Keep RAM as the first integration tier.** The initial live executor should support only RAM/scratchpad reads and retain the synchronous path for every MMIO region.
7. **Promote MMIO one device at a time.** SIO, CD-ROM, MDEC, GPU, SPU, timers and DMA each require width-specific regression tests, including FIFO depth, empty reads, status transitions and duplicate-call rejection.

## Required tests before enabling an MMIO mapping

For each register/data port, record the implemented width(s), whether the read consumes or acknowledges state, and the behavior when empty/unsupported. Then test:

- successful access mutates device state exactly once;
- invalid preflight invokes no callback;
- callback failure has no side effect;
- duplicate/resume attempt returns the retained sample without re-reading;
- each supported width preserves the synchronous bus result and device state;
- multi-strobe assembly matches documented hardware behavior;
- DMA contention and exception boundaries do not duplicate or discard a consumed value.

## Immediate implementation boundary

Do not route existing MMIO reads through the generic final-strobe callback yet. The safe first live slice is RAM/scratchpad only, with all current MMIO reads remaining synchronous until their per-device access granularity is proven.
