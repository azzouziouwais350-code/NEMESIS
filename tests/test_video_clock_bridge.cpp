#include <nemesis/mips/video_clock_bridge.hpp>
#include <nemesis/mips/psx_gpu.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>

auto test_video_clock_bridge() -> bool {
    using nemesis::mips::PsxGpuDotClock;
    using nemesis::mips::PsxVideoClockBridge;
    using nemesis::mips::PsxVideoRegion;

    const auto fail = [](int line) noexcept {
        std::fprintf(stderr, "[FAIL] video clock bridge assertion at line %d\n", line);
        return false;
    };

    PsxVideoClockBridge ntsc{PsxVideoRegion::ntsc};
    PsxVideoClockBridge pal{PsxVideoRegion::pal};
    std::uint64_t output = 0U;

    if (ntsc.video_clock_hz() != 53'693'175U ||
        pal.video_clock_hz() != 53'203'425U ||
        !ntsc.advance_cpu_cycles(PsxVideoClockBridge::cpu_clock_hz, output) ||
        output != PsxVideoClockBridge::ntsc_video_clock_hz ||
        ntsc.phase_numerator() != 0U ||
        !pal.advance_cpu_cycles(PsxVideoClockBridge::cpu_clock_hz, output) ||
        output != PsxVideoClockBridge::pal_video_clock_hz ||
        pal.phase_numerator() != 0U)
        return fail(__LINE__);

    // Arbitrary chunking must produce exactly the same oscillator count and
    // residual rational phase as one large advancement.
    constexpr std::uint64_t total_cpu_cycles = 12'345'678U;
    PsxVideoClockBridge ntsc_batched{PsxVideoRegion::ntsc};
    PsxVideoClockBridge ntsc_split{PsxVideoRegion::ntsc};
    std::uint64_t batched_video_cycles = 0U;
    std::uint64_t split_video_cycles = 0U;
    if (!ntsc_batched.advance_cpu_cycles(total_cpu_cycles,
            batched_video_cycles))
        return fail(__LINE__);

    constexpr std::uint64_t chunks[]{
        1U, 7U, 31U, 1'024U, 65'537U, 2'000'003U, 10'279'075U};
    std::uint64_t consumed = 0U;
    for (const auto chunk : chunks) {
        if (!ntsc_split.advance_cpu_cycles(chunk, output) ||
            split_video_cycles >
                std::numeric_limits<std::uint64_t>::max() - output)
            return fail(__LINE__);
        split_video_cycles += output;
        consumed += chunk;
    }
    if (consumed != total_cpu_cycles ||
        split_video_cycles != batched_video_cycles ||
        ntsc_split.phase_numerator() != ntsc_batched.phase_numerator())
        return fail(__LINE__);

    // PAL uses its own exact reduced ratio and is also chunking invariant.
    PsxVideoClockBridge pal_batched{PsxVideoRegion::pal};
    PsxVideoClockBridge pal_split{PsxVideoRegion::pal};
    std::uint64_t pal_batched_cycles = 0U;
    std::uint64_t pal_split_cycles = 0U;
    if (!pal_batched.advance_cpu_cycles(total_cpu_cycles, pal_batched_cycles))
        return fail(__LINE__);
    for (const auto chunk : chunks) {
        if (!pal_split.advance_cpu_cycles(chunk, output) ||
            pal_split_cycles >
                std::numeric_limits<std::uint64_t>::max() - output)
            return fail(__LINE__);
        pal_split_cycles += output;
    }
    if (pal_split_cycles != pal_batched_cycles ||
        pal_split.phase_numerator() != pal_batched.phase_numerator())
        return fail(__LINE__);

    ntsc_split.reset();
    if (ntsc_split.phase_numerator() != 0U ||
        !ntsc_split.advance_cpu_cycles(1U, output) ||
        output != 1U || ntsc_split.phase_numerator() !=
            PsxVideoClockBridge::ntsc_numerator -
                PsxVideoClockBridge::denominator)
        return fail(__LINE__);

    // A one-cycle advancement is exactly represented as an integer output
    // plus a retained negative-free remainder; reset returns to phase zero.
    ntsc_split.reset();
    if (ntsc_split.phase_numerator() != 0U) return fail(__LINE__);


    // The dot-clock divider is selected by GP1(08h), not by the output
    // horizontal display range. Verify every documented horizontal mode.
    using nemesis::mips::PsxGpu;
    constexpr std::array<std::uint32_t, 5U> display_modes{
        0x08000000U, 0x08000001U, 0x08000002U,
        0x08000003U, 0x08000040U};
    constexpr std::array<std::uint16_t, 5U> resolutions{
        256U, 320U, 512U, 640U, 368U};
    constexpr std::array<std::uint8_t, 5U> dividers{
        10U, 8U, 5U, 4U, 7U};
    PsxGpu gpu{};
    for (std::size_t i = 0U; i < display_modes.size(); ++i) {
        if (gpu.write_gp1(display_modes[i]) !=
            nemesis::mips::MemoryAccess::success)
            return fail(__LINE__);
        const auto mode = gpu.video_mode();
        if (mode.horizontal_resolution != resolutions[i] ||
            mode.dot_clock_divider != dividers[i])
            return fail(__LINE__);
    }
    if (gpu.write_gp1(0x0800006CU) !=
            nemesis::mips::MemoryAccess::success)
        return fail(__LINE__);
    const auto extended_mode = gpu.video_mode();
    if (extended_mode.horizontal_resolution != 368U ||
        extended_mode.dot_clock_divider != 7U ||
        !extended_mode.pal_output || !extended_mode.interlaced ||
        !extended_mode.high_vertical_resolution)
        return fail(__LINE__);

    // A one-second CPU interval produces the exact nominal dot count and
    // retained divider phase for each supported horizontal resolution.
    for (const auto divider : dividers) {
        PsxGpuDotClock dot_clock{PsxVideoRegion::ntsc, divider};
        if (!dot_clock.advance_cpu_cycles(
                PsxVideoClockBridge::cpu_clock_hz, output) ||
            output != PsxVideoClockBridge::ntsc_video_clock_hz / divider ||
            dot_clock.video_phase() !=
                PsxVideoClockBridge::ntsc_video_clock_hz % divider)
            return fail(__LINE__);
    }

    // PAL and NTSC dot-clock conversion must remain invariant under arbitrary
    // CPU-cycle chunking, including both independent fractional phases.
    PsxGpuDotClock ntsc_dot_batched{PsxVideoRegion::ntsc, 8U};
    PsxGpuDotClock ntsc_dot_split{PsxVideoRegion::ntsc, 8U};
    std::uint64_t ntsc_dot_total = 0U;
    std::uint64_t ntsc_dot_split_total = 0U;
    if (!ntsc_dot_batched.advance_cpu_cycles(
            total_cpu_cycles, ntsc_dot_total))
        return fail(__LINE__);
    for (const auto chunk : chunks) {
        if (!ntsc_dot_split.advance_cpu_cycles(chunk, output))
            return fail(__LINE__);
        ntsc_dot_split_total += output;
    }
    if (ntsc_dot_total != ntsc_dot_split_total ||
        ntsc_dot_batched.video_phase() != ntsc_dot_split.video_phase() ||
        ntsc_dot_batched.oscillator_phase() !=
            ntsc_dot_split.oscillator_phase())
        return fail(__LINE__);

    PsxGpuDotClock pal_dot_batched{PsxVideoRegion::pal, 7U};
    PsxGpuDotClock pal_dot_split{PsxVideoRegion::pal, 7U};
    std::uint64_t pal_dot_total = 0U;
    std::uint64_t pal_dot_split_total = 0U;
    if (!pal_dot_batched.advance_cpu_cycles(
            total_cpu_cycles, pal_dot_total))
        return fail(__LINE__);
    for (const auto chunk : chunks) {
        if (!pal_dot_split.advance_cpu_cycles(chunk, output))
            return fail(__LINE__);
        pal_dot_split_total += output;
    }
    if (pal_dot_total != pal_dot_split_total ||
        pal_dot_batched.video_phase() != pal_dot_split.video_phase() ||
        pal_dot_batched.oscillator_phase() !=
            pal_dot_split.oscillator_phase())
        return fail(__LINE__);

    // Route a generated dot-pulse batch through the CPU-visible PS1 bus
    // into Timer 0. This validates pulse accounting, not sub-cycle ordering.
    nemesis::mips::PsxBus bus{};
    if (bus.write16(nemesis::mips::TimerController::base_address + 4U,
                    0x0100U) != nemesis::mips::MemoryAccess::success)
        return fail(__LINE__);
    PsxGpuDotClock bus_dot_clock{PsxVideoRegion::ntsc, 8U};
    std::uint64_t bus_dot_pulses = 0U;
    if (!bus_dot_clock.advance_cpu_cycles(1'000U, bus_dot_pulses))
        return fail(__LINE__);
    bus.advance_timer_clock(nemesis::mips::TimerClock::dot,
                            static_cast<std::uint32_t>(bus_dot_pulses));
    std::uint16_t timer0_count = 0U;
    if (bus.read16(nemesis::mips::TimerController::base_address,
                   timer0_count) != nemesis::mips::MemoryAccess::success ||
        timer0_count != bus_dot_pulses)
        return fail(__LINE__);

    PsxGpuDotClock invalid_dot_clock{PsxVideoRegion::ntsc, 6U};
    output = 0xA5A5U;
    if (invalid_dot_clock.advance_cpu_cycles(1U, output) ||
        output != 0xA5A5U)
        return fail(__LINE__);
    invalid_dot_clock.reset();
    if (invalid_dot_clock.video_phase() != 0U ||
        invalid_dot_clock.oscillator_phase() != 0U)
        return fail(__LINE__);


    // CPU and GPU edges share one exact integer timeline. Dot edges are
    // reported with timestamps inside each CPU interval, not rounded to its end.
    using nemesis::mips::PsxMasterTimebase;
    using nemesis::mips::PsxMasterTimeSlice;
    PsxMasterTimebase ntsc_master{PsxVideoRegion::ntsc, 4U};
    PsxMasterTimeSlice slice{};
    if (!ntsc_master.advance_cpu_cycles(2U, slice) ||
        slice.begin_tick != 0U ||
        slice.end_tick != 1'431'818U ||
        slice.dot_edge_count != 0U ||
        ntsc_master.now_ticks() != slice.end_tick)
        return fail(__LINE__);
    if (!ntsc_master.advance_cpu_cycles(1U, slice) ||
        slice.begin_tick != 1'431'818U ||
        slice.end_tick != 2'147'727U ||
        slice.dot_edge_count != 1U ||
        slice.first_dot_edge_tick != 1'806'336U ||
        slice.last_dot_edge_tick != 1'806'336U)
        return fail(__LINE__);

    // Splitting the same CPU interval must preserve the exact dot-edge count,
    // first/last timestamps, and final master tick for both physical regions.
    PsxMasterTimebase ntsc_master_batch{PsxVideoRegion::ntsc, 8U};
    PsxMasterTimebase ntsc_master_split{PsxVideoRegion::ntsc, 8U};
    PsxMasterTimeSlice batch_slice{};
    PsxMasterTimeSlice split_slice{};
    if (!ntsc_master_batch.advance_cpu_cycles(
            total_cpu_cycles, batch_slice))
        return fail(__LINE__);
    std::uint64_t split_edges = 0U;
    std::uint64_t split_first_edge = 0U;
    std::uint64_t split_last_edge = 0U;
    for (const auto chunk : chunks) {
        if (!ntsc_master_split.advance_cpu_cycles(chunk, split_slice))
            return fail(__LINE__);
        if (split_slice.dot_edge_count != 0U) {
            if (split_first_edge == 0U)
                split_first_edge = split_slice.first_dot_edge_tick;
            split_last_edge = split_slice.last_dot_edge_tick;
        }
        split_edges += split_slice.dot_edge_count;
    }
    if (split_edges != batch_slice.dot_edge_count ||
        split_first_edge != batch_slice.first_dot_edge_tick ||
        split_last_edge != batch_slice.last_dot_edge_tick ||
        ntsc_master_split.now_ticks() != batch_slice.end_tick)
        return fail(__LINE__);

    // The merged event cursor orders CPU boundaries and GPU dot edges without
    // choosing a tie-break rule. For three NTSC CPU cycles at divider 4, the
    // dot edge lies strictly between the second and third CPU boundaries.
    PsxMasterTimebase merged_master{PsxVideoRegion::ntsc, 4U};
    if (!merged_master.advance_cpu_cycles(3U, slice) ||
        slice.dot_edge_count != 1U)
        return fail(__LINE__);
    std::array<nemesis::mips::PsxMasterTimeEvent, 4U> merged_events{};
    std::size_t merged_count = 0U;
    if (!merged_master.for_each_master_event(slice,
            [&](nemesis::mips::PsxMasterTimeEvent event) noexcept {
                if (merged_count >= merged_events.size()) return false;
                merged_events[merged_count++] = event;
                return true;
            }) ||
        merged_count != 4U ||
        !merged_events[0].cpu_cycle_boundary ||
        merged_events[0].dot_clock_edge ||
        !merged_events[1].cpu_cycle_boundary ||
        merged_events[1].dot_clock_edge ||
        merged_events[2].cpu_cycle_boundary ||
        !merged_events[2].dot_clock_edge ||
        !merged_events[3].cpu_cycle_boundary ||
        merged_events[3].dot_clock_edge ||
        !(merged_events[0].master_tick < merged_events[1].master_tick &&
          merged_events[1].master_tick < merged_events[2].master_tick &&
          merged_events[2].master_tick < merged_events[3].master_tick) ||
        merged_events[2].master_tick != slice.first_dot_edge_tick)
        return fail(__LINE__);

    // NTSC CPU and divider-4 dot edges coincide at their first nonzero
    // least-common-multiple boundary. The cursor reports one grouped event.
    PsxMasterTimebase tie_master{PsxVideoRegion::ntsc, 4U};
    if (!tie_master.advance_cpu_cycles(1'806'335U, slice) ||
        !tie_master.advance_cpu_cycles(1U, slice) ||
        slice.dot_edge_count != 1U ||
        slice.first_dot_edge_tick != slice.end_tick)
        return fail(__LINE__);
    std::size_t tie_events = 0U;
    if (!tie_master.for_each_master_event(slice,
            [&](nemesis::mips::PsxMasterTimeEvent event) noexcept {
                ++tie_events;
                return event.cpu_cycle_boundary && event.dot_clock_edge &&
                    event.master_tick == slice.end_tick;
            }) || tie_events != 1U)
        return fail(__LINE__);

    PsxMasterTimebase pal_master_batch{PsxVideoRegion::pal, 7U};
    PsxMasterTimebase pal_master_split{PsxVideoRegion::pal, 7U};
    PsxMasterTimeSlice pal_batch_slice{};
    if (!pal_master_batch.advance_cpu_cycles(
            total_cpu_cycles, pal_batch_slice))
        return fail(__LINE__);
    split_edges = 0U;
    split_first_edge = 0U;
    split_last_edge = 0U;
    for (const auto chunk : chunks) {
        if (!pal_master_split.advance_cpu_cycles(chunk, split_slice))
            return fail(__LINE__);
        if (split_slice.dot_edge_count != 0U) {
            if (split_first_edge == 0U)
                split_first_edge = split_slice.first_dot_edge_tick;
            split_last_edge = split_slice.last_dot_edge_tick;
        }
        split_edges += split_slice.dot_edge_count;
    }
    if (split_edges != pal_batch_slice.dot_edge_count ||
        split_first_edge != pal_batch_slice.first_dot_edge_tick ||
        split_last_edge != pal_batch_slice.last_dot_edge_tick ||
        pal_master_split.now_ticks() != pal_batch_slice.end_tick)
        return fail(__LINE__);

    // Invalid configurations and arithmetic overflow are atomic: neither
    // the timeline nor the caller's output slice is modified.
    PsxMasterTimebase invalid_master{PsxVideoRegion::ntsc, 6U};
    slice = {11U, 22U, 33U, 44U, 55U};
    if (invalid_master.advance_cpu_cycles(1U, slice) ||
        invalid_master.now_ticks() != 0U ||
        slice.begin_tick != 11U || slice.end_tick != 22U ||
        slice.dot_edge_count != 33U ||
        slice.first_dot_edge_tick != 44U ||
        slice.last_dot_edge_tick != 55U)
        return fail(__LINE__);
    PsxMasterTimebase overflow_master{PsxVideoRegion::ntsc, 8U};
    if (overflow_master.advance_cpu_cycles(
            std::numeric_limits<std::uint64_t>::max(), slice) ||
        overflow_master.now_ticks() != 0U ||
        slice.begin_tick != 11U || slice.end_tick != 22U)
        return fail(__LINE__);
    ntsc_master_batch.reset();
    if (ntsc_master_batch.now_ticks() != 0U)
        return fail(__LINE__);

    // Timestamped dot edges are delivered to Timer 0 through the real PSX bus.
    // The timer sees each edge at its exact master tick, not at the end of the
    // CPU-cycle batch. A backwards timestamp must be rejected atomically.
    nemesis::mips::PsxBus master_tick_bus{};
    constexpr std::uint32_t timer0 =
        nemesis::mips::TimerController::base_address;
    constexpr std::uint16_t timer0_dot_irq =
        nemesis::mips::TimerController::mode_irq_target |
        nemesis::mips::TimerController::mode_irq_repeat | (1U << 8U);
    if (master_tick_bus.write16(timer0 + 8U, 3U) !=
            nemesis::mips::MemoryAccess::success ||
        master_tick_bus.write16(timer0 + 4U, timer0_dot_irq) !=
            nemesis::mips::MemoryAccess::success)
        return fail(__LINE__);

    PsxMasterTimebase timer_master{PsxVideoRegion::ntsc, 4U};
    if (!timer_master.advance_cpu_cycles(10U, slice) ||
        slice.dot_edge_count != 3U)
        return fail(__LINE__);
    std::uint64_t delivered_edges = 0U;
    std::uint64_t previous_edge_tick = 0U;
    if (!timer_master.for_each_dot_edge(slice,
            [&](std::uint64_t edge_tick) noexcept {
                if (edge_tick <= previous_edge_tick ||
                    !master_tick_bus.advance_video_timing_event_at_master_tick(
                        edge_tick,
                        nemesis::mips::VideoTimingEventKind::dot_clock_pulse))
                    return false;
                previous_edge_tick = edge_tick;
                ++delivered_edges;
                return true;
            }) ||
        delivered_edges != 3U ||
        previous_edge_tick != slice.last_dot_edge_tick)
        return fail(__LINE__);

    std::uint16_t timer_count = 0U;
    std::uint32_t interrupt_status = 0U;
    if (master_tick_bus.read16(timer0, timer_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer_count != 3U ||
        master_tick_bus.read32(0x1F801070U, interrupt_status) !=
            nemesis::mips::MemoryAccess::success ||
        (interrupt_status & (1U << 4U)) == 0U)
        return fail(__LINE__);
    if (master_tick_bus.advance_video_timing_event_at_master_tick(
            previous_edge_tick - 1U,
            nemesis::mips::VideoTimingEventKind::dot_clock_pulse) ||
        master_tick_bus.read16(timer0, timer_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer_count != 3U)
        return fail(__LINE__);
    // Equal timestamps are legal and preserve the caller's explicit order.
    if (!master_tick_bus.advance_video_timing_event_at_master_tick(
            previous_edge_tick,
            nemesis::mips::VideoTimingEventKind::dot_clock_pulse) ||
        master_tick_bus.read16(timer0, timer_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer_count != 4U)
        return fail(__LINE__);

    // A forged slice that skips its first edge is rejected before callbacks.
    auto malformed_slice = slice;
    malformed_slice.first_dot_edge_tick += malformed_slice.dot_period_ticks;
    std::uint64_t malformed_callbacks = 0U;
    if (timer_master.for_each_dot_edge(malformed_slice,
            [&](std::uint64_t) noexcept {
                ++malformed_callbacks;
                return true;
            }) || malformed_callbacks != 0U)
        return fail(__LINE__);

    // A forged slice cannot erase real edges by claiming an empty edge list.
    auto omitted_edges_slice = slice;
    omitted_edges_slice.dot_edge_count = 0U;
    omitted_edges_slice.first_dot_edge_tick = 0U;
    omitted_edges_slice.last_dot_edge_tick = 0U;
    malformed_callbacks = 0U;
    if (timer_master.for_each_dot_edge(omitted_edges_slice,
            [&](std::uint64_t) noexcept {
                ++malformed_callbacks;
                return true;
            }) || malformed_callbacks != 0U)
        return fail(__LINE__);
    std::uint64_t malformed_master_callbacks = 0U;
    if (merged_master.for_each_master_event(omitted_edges_slice,
            [&](const nemesis::mips::PsxMasterTimeEvent&) noexcept {
                ++malformed_master_callbacks;
                return true;
            }) || malformed_master_callbacks != 0U)
        return fail(__LINE__);

    // A controller cannot silently mix legacy master-cycle timestamps with
    // the exact master-tick domain after the latter has been selected.
    if (master_tick_bus.advance_video_timing_event({
            10U, nemesis::mips::VideoTimingEventKind::dot_clock_pulse}) ||
        master_tick_bus.read16(timer0, timer_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer_count != 4U)
        return fail(__LINE__);

    // Device reset clears the selected timestamp domain and permits a fresh
    // legacy event stream after the master-tick stream has been discarded.
    master_tick_bus.reset_devices();
    if (!master_tick_bus.advance_video_timing_event({
            1U, nemesis::mips::VideoTimingEventKind::dot_clock_pulse}))
        return fail(__LINE__);

    // End-to-end merged dispatch: every CPU boundary advances the system
    // timer domain once, while each independently timestamped GPU edge
    // advances Timer 0. Both domains share the same ordered event stream.
    nemesis::mips::PsxBus merged_bus{};
    constexpr std::uint32_t timer2 = timer0 + 2U *
        nemesis::mips::TimerController::timer_stride;
    if (merged_bus.write16(timer0 + 4U, 0x0100U) !=
            nemesis::mips::MemoryAccess::success ||
        merged_bus.write16(timer2 + 4U, 0x0000U) !=
            nemesis::mips::MemoryAccess::success)
        return fail(__LINE__);
    PsxMasterTimebase merged_timebase{PsxVideoRegion::ntsc, 4U};
    if (!merged_timebase.advance_cpu_cycles(10U, slice))
        return fail(__LINE__);
    std::uint64_t merged_cpu_events = 0U;
    std::uint64_t merged_dot_events = 0U;
    std::uint64_t merged_groups = 0U;
    if (!merged_timebase.for_each_master_event(slice,
            [&](const nemesis::mips::PsxMasterTimeEvent& event) noexcept {
                if (!merged_bus.advance_timer_master_time_event(event))
                    return false;
                if (event.cpu_cycle_boundary) ++merged_cpu_events;
                if (event.dot_clock_edge) ++merged_dot_events;
                ++merged_groups;
                return true;
            }) ||
        merged_cpu_events != 10U ||
        merged_dot_events != 3U ||
        merged_groups != 13U)
        return fail(__LINE__);
    std::uint16_t timer2_count = 0U;
    if (merged_bus.read16(timer0, timer_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer_count != 3U ||
        merged_bus.read16(timer2, timer2_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer2_count != 10U)
        return fail(__LINE__);

    // A CPU boundary and GPU dot edge at the same timestamp are dispatched
    // as one group. Both independently selected timer domains advance once.
    PsxMasterTimebase tie_dispatch_timebase{PsxVideoRegion::ntsc, 4U};
    if (!tie_dispatch_timebase.advance_cpu_cycles(1'806'335U, slice) ||
        !tie_dispatch_timebase.advance_cpu_cycles(1U, slice) ||
        slice.dot_edge_count != 1U ||
        slice.first_dot_edge_tick != slice.end_tick)
        return fail(__LINE__);
    nemesis::mips::PsxBus tie_dispatch_bus{};
    if (tie_dispatch_bus.write16(timer0 + 4U, 0x0100U) !=
            nemesis::mips::MemoryAccess::success ||
        tie_dispatch_bus.write16(timer2 + 4U, 0x0000U) !=
            nemesis::mips::MemoryAccess::success)
        return fail(__LINE__);
    std::uint64_t tie_dispatch_groups = 0U;
    if (!tie_dispatch_timebase.for_each_master_event(slice,
            [&](const nemesis::mips::PsxMasterTimeEvent& event) noexcept {
                ++tie_dispatch_groups;
                return event.cpu_cycle_boundary && event.dot_clock_edge &&
                    tie_dispatch_bus.advance_timer_master_time_event(event);
            }) || tie_dispatch_groups != 1U ||
        tie_dispatch_bus.read16(timer0, timer_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer_count != 1U ||
        tie_dispatch_bus.read16(timer2, timer2_count) !=
            nemesis::mips::MemoryAccess::success ||
        timer2_count != 1U)
        return fail(__LINE__);

    return true;
}
