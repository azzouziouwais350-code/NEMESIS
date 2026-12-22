# PS1 timer clock and synchronization model

## Scope

This note records the current register-level timer model and the boundary
between implemented clock inputs and video-derived synchronization. It does
not claim hardware-accurate GPU timing.

## Clock selection

The PS1 has three 16-bit root counters:

- Timer 0: system clock or GPU dot clock.
- Timer 1: system clock or HBlank pulses.
- Timer 2: system clock or system clock divided by eight.

The selected source is encoded by MODE bits 8-9. Timer 0 maps source values
0/2 to system clock and 1/3 to dot clock. Timer 1 maps 0/2 to system clock
and 1/3 to HBlank. Timer 2 maps 0/1 to system clock and 2/3 to system/8.

The implementation receives dot-clock and HBlank pulses from an external
machine/video timing source. Timer 1's HBlank input is a scanline-rate signal
(one pulse per line), including during vertical blanking. Dot-clock pulses
continue during horizontal and vertical blanking. The source must preserve
fractional dots per scanline rather than rounding each line independently.
It must not synthesize these signals from CPU cycles or assume a fixed number
of pixels per line without a region- and mode-aware GPU timing model.

## Synchronization modes

MODE bit 0 enables synchronization; bits 1-2 select the mode.

For Timer 0, synchronization is relative to HBlank:
- 0: pause during HBlank.
- 1: reset at HBlank.
- 2: reset at HBlank and pause outside HBlank.
- 3: pause until the first HBlank, then free-run.

For Timer 1, the same four mode descriptions apply relative to VBlank,
not HBlank. Timer 1's selectable external counting clock is HBlank, but
its synchronization gate is VBlank. These are distinct signals.

For Timer 2:
- modes 0 and 3 stop the counter when synchronization is enabled;
- modes 1 and 2 free-run, equivalent to synchronization disabled.

References:
- PSX-SPX timer specification: https://psx-spx.consoledev.net/ps1/system/timers/
- PSX Wiki timer register and sync-mode summary: https://psx.wiki/hardware/timers/
- Hardware timing measurements for root-counter sync modes:
  https://psx.wiki/tests/timers-ps1-tests/
- Dedicated sync timing test description:
  https://psx.wiki/tests/timer-sync-sio0-timing/

## Current implementation status

[V] Timer 0/1/2 register access, target/overflow flags, IRQ repeat/toggle
behavior, clock-source selection, and Timer 2's fractional system/8 phase
are implemented in `timer_controller.hpp`.

[V] The caller-supplied dot and HBlank clock domains are tested independently.
Timer 2's system/8 result is tested for chunking invariance, and all four
Timer 2 synchronization modes are covered.

[V] `TimerController::advance_video_event` consumes explicit dot-clock,
HBlank-clock, HBlank-edge, and VBlank-edge events with monotonic master-cycle
timestamps. It rejects out-of-order events and duplicate blanking edges,
while allowing equal timestamps in caller-defined order. Timer 0
synchronization uses HBlank phase; Timer 1 synchronization uses VBlank phase
even when its count source is HBlank. All four Timer 0 and Timer 1 sync modes
have focused state-machine tests, including duplicate-edge rejection.

[V] `PsxBus::advance_video_timing_event` forwards these events through the
bus-owned TimerController and InterruptController. Integration tests exercise
Timer 0 dot-clock target IRQ delivery and Timer 1 HBlank counting gated by
VBlank synchronization through the CPU-visible bus layer.

[H] The event consumer is not yet connected to a hardware-qualified GPU/video
timing producer. The tests validate state transitions and event ordering, not
real PS1 dot-clock frequency, scanline duration, HBlank/VBlank position, or
GPU-to-timer phase accuracy.

## Rational CPU-to-video clock bridge

[V] `PsxVideoClockBridge` now converts elapsed R3000A CPU cycles into
whole video-oscillator cycles with a retained rational remainder. It uses
the reduced nominal ratios:

- NTSC: 715909 / 451584 video cycles per CPU cycle
  (53,693,175 Hz / 33,868,800 Hz).
- PAL: 709379 / 451584 video cycles per CPU cycle
  (53,203,425 Hz / 33,868,800 Hz).

The conversion is chunking-invariant: splitting the same CPU interval across
arbitrary calls produces the same total video cycles and residual phase as a
single call. The bridge performs checked integer arithmetic and does not
round the ratio per call.

[H] This is a rational frequency bridge, not yet a complete GPU timing
producer. It does not generate dot-clock pulses, scanline boundaries,
HBlank/VBlank edges, interlace field transitions, or GPU IRQ0. It also does
not establish the initial physical phase relationship between CPU and GPU.
Those responsibilities remain with the future video raster/timing source and
the common machine scheduler.

## GP1 display mode and dot-clock pulse generation

[V] `PsxGpu::video_mode()` now decodes the horizontal mode selected by
GP1(08h), exposing the nominal horizontal resolution and dot-clock divider:

| GP1(08h) horizontal mode | Resolution | Video-clock divisor |
|---|---:|---:|
| HDS=0, HDS2=0 | 256 | 10 |
| HDS=1, HDS2=0 | 320 | 8 |
| HDS=2, HDS2=0 | 512 | 5 |
| HDS=3, HDS2=0 | 640 | 4 |
| HDS2=1 | 368 | 7 |

It also exposes the selected PAL/NTSC output bit, interlace bit, and
high-vertical-resolution bit. The PAL/NTSC output bit is not used to select
the physical oscillator: that remains an explicit console-region input to
`PsxVideoClockBridge`.

[V] `PsxGpuDotClock` composes the rational CPU-to-video oscillator bridge
with one fixed GP1-derived divider. It preserves both fractional phases and
returns an exact count of dot-clock pulses for an elapsed CPU-cycle interval.
The count is chunking-invariant and can be routed to Timer 0 when the machine
scheduler establishes the corresponding event boundary. Tests cover every
documented divider, PAL/NTSC ratios, chunked advancement, mode decoding, and
a count-level Timer 0 bus integration.

[H] This component does not assign timestamps to individual dot-clock edges.
It therefore does not yet solve sub-CPU-cycle event ordering, HBlank/VBlank
edges, scanline timing, interlace field progression, or GPU IRQ0. Its divider
is fixed for the lifetime of an instance; the exact hardware phase behavior
when software changes GP1(08h) mid-frame remains unqualified. The caller must
reconfigure at a controlled boundary until that behavior is characterized.


## Shared CPU/GPU master timebase

[V] `PsxMasterTimebase` introduces a single integer timestamp domain for
CPU-cycle boundaries and GPU dot-clock edges. It uses the same reduced
frequency ratios as `PsxVideoClockBridge`, expressed as integer master ticks:

| Physical region | One CPU cycle | One GPU oscillator cycle |
|---|---:|---:|
| NTSC | 715,909 ticks | 451,584 ticks |
| PAL | 709,379 ticks | 451,584 ticks |

A dot-clock edge is spaced by the GP1-derived divider multiplied by 451,584
ticks. Advancing by CPU cycles returns the exact interval
`(begin_tick, end_tick]`, including the number and timestamps of the first
and last dot edges in that interval. The interval convention prevents an edge
at a boundary from being counted twice. Chunking tests compare both regions
against a single batched advancement.

The timeline uses checked integer arithmetic and leaves both its state and
the output slice unchanged on invalid configuration or overflow. Its origin
is a deterministic model phase at tick zero; it is **not** a measurement of
the physical CPU/GPU phase after console reset. The dot divider is fixed for
the lifetime of the instance.

[H] This is a common timestamp representation and interval counter, not yet
the integrated machine scheduler. It does not enumerate every intermediate
edge as a callback, deliver Timer 0 interrupts at those timestamps, establish
the reset phase, or interleave CPU bus/DMA/IRQ activity. The existing
`VideoTimingEvent::master_cycle` remains unchanged; do not reinterpret that
field as master ticks until a separately reviewed migration preserves all
current callers and ordering guarantees.


## Timestamped dot-edge delivery to Timer 0

[V] `PsxMasterTimeSlice` now carries the dot period as well as the first,
last, and total dot-edge information for a CPU-cycle interval.
`PsxMasterTimebase::for_each_dot_edge` validates the slice before invoking
its callback, then enumerates every edge in ascending master-tick order.
The interval remains `(begin_tick, end_tick]`, so adjacent slices cannot
deliver the same boundary edge twice.

[V] `TimerController::advance_video_event_at_master_tick` and the matching
`PsxBus::advance_video_timing_event_at_master_tick` route those exact
timestamps to the existing timer event consumer. The legacy
`VideoTimingEvent::master_cycle` API remains intact for compatibility.
The first accepted event selects the timestamp domain for that controller
until reset. Mixing legacy master-cycle events and exact master-tick events is
rejected, preventing two unrelated integer units from being compared or
interleaved accidentally. Equal timestamps are accepted in caller order,
while decreasing timestamps are rejected without applying the event.
The dot-edge visitor also validates that a slice contains the earliest edge
after its beginning, not merely a self-consistent subset of later edges.

[V] A real-bus regression advances an NTSC divider-4 timebase over ten CPU
cycles, enumerates three dot edges, and delivers them to Timer 0 at their
individual timestamps. It verifies the target IRQ, rejects an out-of-order
event without changing the counter, and accepts a second event at an equal
timestamp.

[V] `PsxMasterTimebase::for_each_master_event` additionally merges the CPU
cycle boundaries and GPU dot edges from a time slice into one chronological
stream. When both clocks land on the same integer tick, it emits one grouped
event with both flags set. It intentionally does not choose whether CPU-side
or GPU-side device effects happen first at that shared timestamp. Tests cover
a dot edge between CPU boundaries and a deliberately constructed exact
coincidence of the NTSC CPU clock and divider-4 dot clock.

[V] `TimerController::advance_master_time_event` consumes one grouped event:
a CPU boundary advances the system and system/8 timer domains once, while a
coincident dot edge advances the dot domain in the same timestamp group.
`PsxBus::advance_timer_master_time_event` exposes this timer-only dispatch
without claiming to advance the rest of the machine's bus peripherals or CPU
scheduler. Integration tests verify ten CPU boundaries and three dot edges
produce ten Timer 2 system counts and three Timer 0 dot counts. A separate
coincidence test verifies both selected timer domains advance once when the
CPU boundary and dot edge share a timestamp.

[H] This proves deterministic timestamp generation and delivery into Timer 0,
not the physical reset phase or the correctness of the first edge relative
to a real console. It also does not yet interleave each dot edge with CPU
instruction execution, DMA bus grants, system-clock timer pulses, or IRQ
sampling. HBlank/VBlank production and GPU IRQ0 remain unimplemented.

## Required next integration

The event consumer and Timer 0/1 synchronization state machines are now
implemented. The remaining work is a timing producer and a shared machine
scheduler that can interleave CPU cycles with the GPU video clock without
losing fractional phase.

The producer must account for the console's physical video-clock region,
selected output mode, horizontal resolution, interlace/field behavior, and
the fractional dot count per scanline. Published references list 3406 video
cycles per PAL scanline and 3413 per NTSC scanline, with 314/263 scanlines per
non-interlaced field; these values include blanking periods. Dot-clock
divisors depend on horizontal resolution (10, 8, 7, 5, or 4 for 256, 320,
368, 512, or 640 pixels). Timer 1's HBlank input advances once per scanline,
including during VBlank. These are source facts, not yet a complete timing
implementation.

Do not infer the timer's HBlank/VBlank gate edges directly from GP1 display
range registers: the video-output blanking intervals and the internal timer
signals are not guaranteed to be identical. In particular, Timer 1's HBlank
count source and VBlank synchronization gate are distinct signals.

A common event timebase must represent GPU edges that occur between CPU
cycles. The current integer timestamp is only an event-ordering contract; it
is not yet proof that the independent CPU and GPU clocks are phase-accurately
synchronized. Keep real-hardware timing accuracy unqualified until the
producer, timebase, and IRQ0/VBlank behavior are validated against hardware
measurements.

References:
- PSX-SPX timer synchronization and counter behavior:
  https://psx-spx.consoledev.net/ps1/system/timers/
- PSX-SPX GPU timing and dot-clock divisors:
  https://psx-spx.consoledev.net/graphicsprocessingunitgpu/
- PSX Wiki GPU video timing:
  https://psx.wiki/hardware/gpu/video-timing/
- PSX Wiki hardware test for timer synchronization:
  https://psx.wiki/tests/timer-sync-sio0-timing/


## Hardware evidence reviewed for raster timing

The following observations are useful constraints, but they do not determine
the absolute phase of each internal blanking edge:

- The PSX-Wiki root-counter test reports 263 Timer 1 HBlank counts over an
  NTSC non-interlaced frame. A separate timing test reports HBlank changes
  roughly every 2128–2176 CPU cycles on an SCPH-5501.
- The timer tests also show Timer 0's dot-clock count and HBlank-gated count
  varying with horizontal resolution, which supports keeping the dot clock
  and HBlank as separate event streams.
- GPU timing references list approximately 3413.6 video cycles per NTSC
  scanline and 3406.1 per PAL scanline. The fractional values and explicit
  warning that output blanking differs from internal timer/interrupt signals
  mean these values must not be rounded into a fixed per-line event period.
- Timer 1's HBlank input continues during VBlank. Its HBlank count input and
  VBlank synchronization gate therefore remain separate signals.

Sources reviewed:
- https://psx.wiki/tests/timers-ps1-tests/
- https://psx.wiki/tests/timer-sync-sio0-timing/
- https://psx.wiki/hardware/gpu/video-timing/
- https://psx-spx.consoledev.net/graphicsprocessingunitgpu/

## Additional hardware timing measurements reviewed

The PSX-Wiki hardware-test pages provide more useful bounds for a future
raster producer, while still not defining a deterministic reset phase:

- The display-timing test reports successive IRQ0 events about 566,140 CPU
  cycles apart (approximately ±200), independent of horizontal resolution.
  With 263 NTSC non-interlaced lines, this is a frame-level constraint, not
  proof that every line has an identical duration.
- The same test measures sixteen HBlank intervals at approximately 34,445
  CPU cycles in repeated samples, with reported samples ranging from 34,418
  to 34,445 cycles. The reported average is about 2,152.8 CPU cycles per
  line. These are measurements from a specific SCPH-5501 test setup and
  should not be promoted to a universal exact line period.
- The Timer Sync and SIO0 test observes Timer 1 HBlank counts changing at
  intervals of roughly 2,128–2,176 CPU cycles around IRQ0. This variation
  reinforces that a fixed rounded CPU-cycle interval would not reproduce
  the observed event stream.
- The root-counter tests report 263 Timer 1 HBlank counts between NTSC
  non-interlaced frame boundaries. This confirms the scanline count for
  that mode, but does not locate the individual internal HBlank edges.

These measurements can constrain a later calibrated model and regression
fixtures. They do not establish PAL per-line phase, the first HBlank after
reset, the exact fractional period sequence, or the internal VBlank edge
relative to IRQ0. Therefore no default line-period constant or HBlank /
VBlank producer is added in this step.

Sources reviewed:
- PSX-Wiki Display Timing and GPUSTAT:
  https://psx.wiki/tests/display-timing/
- PSX-Wiki Timer Sync and SIO0 Timing:
  https://psx.wiki/tests/timer-sync-sio0-timing/
- PSX-Wiki Root Counter Clocks and Sync Modes:
  https://psx.wiki/tests/timers-ps1-tests/

[R] The next raster model should use a measured/rational line-period accumulator
and independently qualified HBlank/VBlank phase transitions. Until those
phase measurements exist, generating blanking edges from display ranges or
from a rounded fixed scanline length would be an unsupported approximation.
