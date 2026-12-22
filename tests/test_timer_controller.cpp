#include <nemesis/mips/interrupt_controller.hpp>
#include <nemesis/mips/timer_controller.hpp>

#include <cstdint>
#include <cstdio>

auto test_timer_controller() -> bool {
    using nemesis::mips::InterruptController;
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::TimerController;

    const auto fail = [](int line) noexcept {
        std::fprintf(stderr, "[FAIL] timer controller assertion at line %d\\n", line);
        return false;
    };

    constexpr std::uint32_t timer0 = TimerController::base_address;
    constexpr std::uint32_t timer1 = timer0 + TimerController::timer_stride;
    constexpr std::uint32_t timer2 = timer1 + TimerController::timer_stride;

    TimerController timers{};
    InterruptController irq{};
    irq.write_mask(InterruptController::valid_lines);
    std::uint16_t value = 0U;

    if (timers.write16(timer0, 0xFFFFU) != MemoryAccess::success ||
        timers.read16(timer0, value) != MemoryAccess::success ||
        value != 0xFFFFU) return fail(__LINE__);

    // Target compare can reset the counter and latch its status flag/IRQ.
    if (timers.write16(timer0 + 8U, 3U) != MemoryAccess::success ||
        timers.write16(timer0 + 4U, TimerController::mode_reset_at_target |
            TimerController::mode_irq_target | TimerController::mode_irq_repeat) !=
            MemoryAccess::success)
        return fail(__LINE__);
    timers.advance(nemesis::mips::TimerClock::system, 3U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 0U ||
        !irq.pending() || irq.status() != (1U << 4U))
        return fail(__LINE__);

    if (timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & TimerController::mode_reached_target) == 0U)
        return fail(__LINE__);
    if (timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & (TimerController::mode_reached_target |
                  TimerController::mode_reached_overflow)) != 0U)
        return fail(__LINE__);

    // Timer 1 reports a 16-bit overflow on IRQ line 5.
    if (timers.write16(timer1 + 4U, TimerController::mode_irq_overflow |
            TimerController::mode_irq_repeat) != MemoryAccess::success ||
        timers.write16(timer1, 0xFFFEU) != MemoryAccess::success)
        return fail(__LINE__);
    timers.advance(nemesis::mips::TimerClock::system, 2U, irq);
    if ((irq.status() & (1U << 5U)) == 0U ||
        timers.read16(timer1 + 4U, value) != MemoryAccess::success ||
        (value & TimerController::mode_reached_overflow) == 0U)
        return fail(__LINE__);

    // Timer 2's system/8 source carries fractional phase across calls.
    if (timers.write16(timer2 + 4U, static_cast<std::uint16_t>(2U << 8U)) !=
        MemoryAccess::success)
        return fail(__LINE__);
    timers.advance_cpu_cycles(7U, irq);
    if (timers.read16(timer2, value) != MemoryAccess::success || value != 0U)
        return fail(__LINE__);
    timers.advance_cpu_cycles(1U, irq);
    if (timers.read16(timer2, value) != MemoryAccess::success || value != 1U)
        return fail(__LINE__);

    // Toggle mode asserts IRQ only on every second event and exposes bit 10.
    if (timers.write16(timer0 + 8U, 1U) != MemoryAccess::success ||
        timers.write16(timer0 + 4U, TimerController::mode_reset_at_target |
            TimerController::mode_irq_target | TimerController::mode_irq_repeat |
            TimerController::mode_irq_toggle) != MemoryAccess::success)
        return fail(__LINE__);
    irq.write_status(~(1U << 4U));
    timers.advance(nemesis::mips::TimerClock::system, 1U, irq);
    if ((irq.status() & (1U << 4U)) == 0U ||
        timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & (1U << 10U)) != 0U)
        return fail(__LINE__);
    irq.write_status(~(1U << 4U));
    timers.advance(nemesis::mips::TimerClock::system, 1U, irq);
    if ((irq.status() & (1U << 4U)) != 0U ||
        timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & (1U << 10U)) == 0U)
        return fail(__LINE__);

    // External dot-clock selection is independent from CPU-clock pulses.
    if (timers.write16(timer0 + 4U, static_cast<std::uint16_t>(1U << 8U)) !=
        MemoryAccess::success)
        return fail(__LINE__);
    timers.advance(nemesis::mips::TimerClock::system, 10U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 0U)
        return fail(__LINE__);
    timers.advance(nemesis::mips::TimerClock::dot, 4U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 4U)
        return fail(__LINE__);

    // Timer 0 sync mode 0 counts while HBlank is inactive. The initial
    // video phase is inactive until an explicit HBlank event is supplied.
    if (timers.write16(timer0 + 4U, static_cast<std::uint16_t>(
            TimerController::mode_sync_enable | (1U << 8U))) !=
        MemoryAccess::success)
        return fail(__LINE__);
    timers.advance(nemesis::mips::TimerClock::dot, 20U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 20U)
        return fail(__LINE__);

    if (timers.read16(timer0 + 2U, value) != MemoryAccess::unmapped ||
        timers.write16(timer0 + 2U, 0U) != MemoryAccess::unmapped ||
        timers.read16(timer0 + 12U, value) != MemoryAccess::unmapped)
        return fail(__LINE__);

    // Exercise all externally supplied clock domains independently.
    // Timer 0 source 3 selects dot clock, Timer 1 source 3 selects HBlank,
    // and Timer 2 source 3 selects system/8.
    TimerController clock_domains{};
    InterruptController domain_irq{};
    if (clock_domains.write16(timer0 + 4U,
            static_cast<std::uint16_t>(3U << 8U)) != MemoryAccess::success ||
        clock_domains.write16(timer1 + 4U,
            static_cast<std::uint16_t>(3U << 8U)) != MemoryAccess::success ||
        clock_domains.write16(timer2 + 4U,
            static_cast<std::uint16_t>(3U << 8U)) != MemoryAccess::success)
        return fail(__LINE__);
    clock_domains.advance(nemesis::mips::TimerClock::system, 16U, domain_irq);
    if (clock_domains.read16(timer0, value) != MemoryAccess::success || value != 0U ||
        clock_domains.read16(timer1, value) != MemoryAccess::success || value != 0U ||
        clock_domains.read16(timer2, value) != MemoryAccess::success || value != 0U)
        return fail(__LINE__);
    clock_domains.advance(nemesis::mips::TimerClock::dot, 5U, domain_irq);
    clock_domains.advance(nemesis::mips::TimerClock::hblank, 7U, domain_irq);
    clock_domains.advance_cpu_cycles(23U, domain_irq);
    if (clock_domains.read16(timer0, value) != MemoryAccess::success || value != 5U ||
        clock_domains.read16(timer1, value) != MemoryAccess::success || value != 7U ||
        clock_domains.read16(timer2, value) != MemoryAccess::success || value != 2U)
        return fail(__LINE__);

    // system/8 fractional phase must be invariant under caller chunking.
    TimerController batched_div8{};
    TimerController split_div8{};
    if (batched_div8.write16(timer2 + 4U,
            static_cast<std::uint16_t>(3U << 8U)) != MemoryAccess::success ||
        split_div8.write16(timer2 + 4U,
            static_cast<std::uint16_t>(3U << 8U)) != MemoryAccess::success)
        return fail(__LINE__);
    InterruptController batched_irq{};
    InterruptController split_irq{};
    batched_div8.advance_cpu_cycles(31U, batched_irq);
    split_div8.advance_cpu_cycles(3U, split_irq);
    split_div8.advance_cpu_cycles(5U, split_irq);
    split_div8.advance_cpu_cycles(7U, split_irq);
    split_div8.advance_cpu_cycles(16U, split_irq);
    std::uint16_t batched_counter = 0U;
    std::uint16_t split_counter = 0U;
    if (batched_div8.read16(timer2, batched_counter) != MemoryAccess::success ||
        split_div8.read16(timer2, split_counter) != MemoryAccess::success ||
        batched_counter != 3U || split_counter != batched_counter ||
        batched_irq.status() != split_irq.status())
        return fail(__LINE__);

    // Timer 2 synchronization modes are independent of video blanking:
    // modes 0/3 stop the counter; modes 1/2 free-run when sync is enabled.
    for (std::uint32_t sync_mode = 0U; sync_mode < 4U; ++sync_mode) {
        TimerController sync_timer{};
        InterruptController sync_irq{};
        const auto mode = static_cast<std::uint16_t>(
            TimerController::mode_sync_enable | (sync_mode << 1U));
        if (sync_timer.write16(timer2 + 4U, mode) != MemoryAccess::success)
            return fail(__LINE__);
        sync_timer.advance_cpu_cycles(16U, sync_irq);
        if (sync_timer.read16(timer2, value) != MemoryAccess::success)
            return fail(__LINE__);
        const auto expected = (sync_mode == 1U || sync_mode == 2U) ? 16U : 0U;
        if (value != expected) return fail(__LINE__);
    }

    // Explicit video events drive Timer 0 HBlank and Timer 1 VBlank
    // synchronization independently. No synthetic scanline timing is used.
    using nemesis::mips::VideoTimingEvent;
    using nemesis::mips::VideoTimingEventKind;
    for (std::uint32_t sync_mode = 0U; sync_mode < 4U; ++sync_mode) {
        TimerController timer0_sync{};
        InterruptController timer0_irq{};
        const auto mode = static_cast<std::uint16_t>(
            TimerController::mode_sync_enable | (sync_mode << 1U) |
            (1U << 8U)); // Timer 0 counts explicit dot-clock pulses.
        if (timer0_sync.write16(timer0 + 4U, mode) != MemoryAccess::success)
            return fail(__LINE__);
        const auto send0 = [&](std::uint64_t cycle, VideoTimingEventKind kind) {
            return timer0_sync.advance_video_event(VideoTimingEvent{cycle, kind}, timer0_irq);
        };
        if (!send0(1U, VideoTimingEventKind::dot_clock_pulse) ||
            !send0(2U, VideoTimingEventKind::dot_clock_pulse) ||
            !send0(3U, VideoTimingEventKind::hblank_enter) ||
            !send0(4U, VideoTimingEventKind::dot_clock_pulse) ||
            !send0(5U, VideoTimingEventKind::hblank_exit) ||
            !send0(6U, VideoTimingEventKind::dot_clock_pulse) ||
            timer0_sync.read16(timer0, value) != MemoryAccess::success)
            return fail(__LINE__);
        const std::uint16_t expected0[4]{3U, 2U, 1U, 2U};
        if (value != expected0[sync_mode]) return fail(__LINE__);
        // Duplicate blanking edges are rejected without consuming their
        // timestamp. An event at the last accepted timestamp remains valid.
        if (send0(7U, VideoTimingEventKind::hblank_exit) ||
            !send0(6U, VideoTimingEventKind::dot_clock_pulse) ||
            timer0_sync.read16(timer0, value) != MemoryAccess::success)
            return fail(__LINE__);
        const auto after_duplicate0 = static_cast<std::uint16_t>(
            expected0[sync_mode] + (sync_mode == 2U ? 0U : 1U));
        if (value != after_duplicate0 ||
            send0(5U, VideoTimingEventKind::dot_clock_pulse) ||
            timer0_sync.read16(timer0, value) != MemoryAccess::success ||
            value != after_duplicate0)
            return fail(__LINE__);
    }

    for (std::uint32_t sync_mode = 0U; sync_mode < 4U; ++sync_mode) {
        TimerController timer1_sync{};
        InterruptController timer1_irq{};
        const auto mode = static_cast<std::uint16_t>(
            TimerController::mode_sync_enable | (sync_mode << 1U) |
            (1U << 8U)); // Timer 1 counts HBlank pulses, syncs to VBlank.
        if (timer1_sync.write16(timer1 + 4U, mode) != MemoryAccess::success)
            return fail(__LINE__);
        const auto send1 = [&](std::uint64_t cycle, VideoTimingEventKind kind) {
            return timer1_sync.advance_video_event(VideoTimingEvent{cycle, kind}, timer1_irq);
        };
        if (!send1(1U, VideoTimingEventKind::hblank_clock_pulse) ||
            !send1(2U, VideoTimingEventKind::hblank_clock_pulse) ||
            !send1(3U, VideoTimingEventKind::vblank_enter) ||
            !send1(4U, VideoTimingEventKind::hblank_clock_pulse) ||
            !send1(5U, VideoTimingEventKind::vblank_exit) ||
            !send1(6U, VideoTimingEventKind::hblank_clock_pulse) ||
            timer1_sync.read16(timer1, value) != MemoryAccess::success)
            return fail(__LINE__);
        const std::uint16_t expected1[4]{3U, 2U, 1U, 2U};
        if (value != expected1[sync_mode] ||
            send1(7U, VideoTimingEventKind::vblank_exit) ||
            !send1(6U, VideoTimingEventKind::hblank_clock_pulse) ||
            timer1_sync.read16(timer1, value) != MemoryAccess::success)
            return fail(__LINE__);
        const auto after_duplicate1 = static_cast<std::uint16_t>(
            expected1[sync_mode] + (sync_mode == 2U ? 0U : 1U));
        if (value != after_duplicate1 ||
            send1(5U, VideoTimingEventKind::hblank_clock_pulse) ||
            timer1_sync.read16(timer1, value) != MemoryAccess::success ||
            value != after_duplicate1)
            return fail(__LINE__);
    }

    // Equal master-cycle timestamps are accepted; caller order disambiguates
    // multiple device events occurring at the same machine boundary.
    TimerController tied_events{};
    InterruptController tied_irq{};
    if (tied_events.write16(timer0 + 4U,
            static_cast<std::uint16_t>(1U << 8U)) != MemoryAccess::success ||
        !tied_events.advance_video_event(
            VideoTimingEvent{9U, VideoTimingEventKind::dot_clock_pulse}, tied_irq) ||
        !tied_events.advance_video_event(
            VideoTimingEvent{9U, VideoTimingEventKind::dot_clock_pulse}, tied_irq) ||
        tied_events.read16(timer0, value) != MemoryAccess::success || value != 2U)
        return fail(__LINE__);

    timers.reset();
    return timers.read16(timer0, value) == MemoryAccess::success &&
        value == 0U;
}
