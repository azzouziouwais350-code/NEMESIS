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
machine/video timing source. It must not synthesize these pulses from CPU
cycles or assume a fixed number of pixels per line without a GPU timing model.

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
timestamps. It rejects events older than the last accepted timestamp while
allowing equal timestamps in caller-defined order. Timer 0 synchronization
uses HBlank phase; Timer 1 synchronization uses VBlank phase even when its
count source is HBlank. All four Timer 0 and Timer 1 sync modes have focused
state-machine tests.

[H] The event consumer is not yet connected to a hardware-qualified GPU/video
timing producer. The tests validate state transitions and event ordering, not
real PS1 dot-clock frequency, scanline duration, HBlank/VBlank position, or
GPU-to-timer phase accuracy.

## Required next integration

Before implementing Timer 0/1 synchronization modes, introduce an explicit
video-timing event interface that reports at least:
- HBlank entry/exit;
- VBlank entry/exit;
- ordering relative to dot-clock and system-clock pulses;
- deterministic event timestamps or cycle positions.

Then implement each synchronization mode as a state machine and test it
against the documented hardware cases. Do not equate Timer 1's HBlank count
source with its VBlank synchronization source. Keep Timer 0/1 sync modes
unqualified until the video timing source exists.

The existing Timer 0 test that expects no progress while sync is enabled
is a guard for the current conservative behavior, not a claim that all
hardware synchronization modes pause the counter.
