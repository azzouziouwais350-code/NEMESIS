#include <nemesis/mips/interrupt_controller.hpp>
#include <nemesis/mips/timer_controller.hpp>

#include <cstdint>

auto test_timer_controller() -> bool {
    using nemesis::mips::InterruptController;
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::TimerController;

    constexpr std::uint32_t timer0 = TimerController::base_address;
    constexpr std::uint32_t timer1 = timer0 + TimerController::timer_stride;
    constexpr std::uint32_t timer2 = timer1 + TimerController::timer_stride;

    TimerController timers{};
    InterruptController irq{};
    irq.write_mask(InterruptController::valid_lines);
    std::uint16_t value = 0U;

    if (timers.write16(timer0, 0xFFFFU) != MemoryAccess::success ||
        timers.read16(timer0, value) != MemoryAccess::success ||
        value != 0xFFFFU) return false;

    // Target compare can reset the counter and latch its status flag/IRQ.
    if (timers.write16(timer0 + 8U, 3U) != MemoryAccess::success ||
        timers.write16(timer0 + 4U, TimerController::mode_reset_at_target |
            TimerController::mode_irq_target | TimerController::mode_irq_repeat) !=
            MemoryAccess::success)
        return false;
    timers.advance(nemesis::mips::TimerClock::system, 3U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 0U ||
        !irq.pending() || irq.status() != (1U << 4U))
        return false;

    if (timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & TimerController::mode_reached_target) == 0U)
        return false;
    if (timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & (TimerController::mode_reached_target |
                  TimerController::mode_reached_overflow)) != 0U)
        return false;

    // Timer 1 reports a 16-bit overflow on IRQ line 5.
    if (timers.write16(timer1 + 4U, TimerController::mode_irq_overflow |
            TimerController::mode_irq_repeat) != MemoryAccess::success ||
        timers.write16(timer1, 0xFFFEU) != MemoryAccess::success)
        return false;
    timers.advance(nemesis::mips::TimerClock::system, 2U, irq);
    if ((irq.status() & (1U << 5U)) == 0U ||
        timers.read16(timer1 + 4U, value) != MemoryAccess::success ||
        (value & TimerController::mode_reached_overflow) == 0U)
        return false;

    // Timer 2's system/8 source carries fractional phase across calls.
    if (timers.write16(timer2 + 4U, static_cast<std::uint16_t>(2U << 8U)) !=
        MemoryAccess::success)
        return false;
    timers.advance_cpu_cycles(7U, irq);
    if (timers.read16(timer2, value) != MemoryAccess::success || value != 0U)
        return false;
    timers.advance_cpu_cycles(1U, irq);
    if (timers.read16(timer2, value) != MemoryAccess::success || value != 1U)
        return false;

    // Toggle mode asserts IRQ only on every second event and exposes bit 10.
    if (timers.write16(timer0 + 8U, 1U) != MemoryAccess::success ||
        timers.write16(timer0 + 4U, TimerController::mode_reset_at_target |
            TimerController::mode_irq_target | TimerController::mode_irq_repeat |
            TimerController::mode_irq_toggle) != MemoryAccess::success)
        return false;
    irq.write_status(~(1U << 4U));
    timers.advance(nemesis::mips::TimerClock::system, 1U, irq);
    if ((irq.status() & (1U << 4U)) == 0U ||
        timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & (1U << 10U)) != 0U)
        return false;
    irq.write_status(~(1U << 4U));
    timers.advance(nemesis::mips::TimerClock::system, 1U, irq);
    if ((irq.status() & (1U << 4U)) != 0U ||
        timers.read16(timer0 + 4U, value) != MemoryAccess::success ||
        (value & (1U << 10U)) == 0U)
        return false;

    // External dot-clock selection is independent from CPU-clock pulses.
    if (timers.write16(timer0 + 4U, static_cast<std::uint16_t>(1U << 8U)) !=
        MemoryAccess::success)
        return false;
    timers.advance(nemesis::mips::TimerClock::system, 10U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 0U)
        return false;
    timers.advance(nemesis::mips::TimerClock::dot, 4U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 4U)
        return false;

    // Synchronization-enabled timers remain paused until blanking sync modes
    // are implemented by the video timing source.
    if (timers.write16(timer0 + 4U, TimerController::mode_sync_enable) !=
        MemoryAccess::success)
        return false;
    timers.advance(nemesis::mips::TimerClock::dot, 20U, irq);
    if (timers.read16(timer0, value) != MemoryAccess::success || value != 0U)
        return false;

    if (timers.read16(timer0 + 2U, value) != MemoryAccess::unmapped ||
        timers.write16(timer0 + 2U, 0U) != MemoryAccess::unmapped ||
        timers.read16(timer0 + 12U, value) != MemoryAccess::unmapped)
        return false;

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
        return false;
    clock_domains.advance(nemesis::mips::TimerClock::system, 16U, domain_irq);
    if (clock_domains.read16(timer0, value) != MemoryAccess::success || value != 0U ||
        clock_domains.read16(timer1, value) != MemoryAccess::success || value != 0U ||
        clock_domains.read16(timer2, value) != MemoryAccess::success || value != 0U)
        return false;
    clock_domains.advance(nemesis::mips::TimerClock::dot, 5U, domain_irq);
    clock_domains.advance(nemesis::mips::TimerClock::hblank, 7U, domain_irq);
    clock_domains.advance_cpu_cycles(23U, domain_irq);
    if (clock_domains.read16(timer0, value) != MemoryAccess::success || value != 5U ||
        clock_domains.read16(timer1, value) != MemoryAccess::success || value != 7U ||
        clock_domains.read16(timer2, value) != MemoryAccess::success || value != 2U)
        return false;

    // system/8 fractional phase must be invariant under caller chunking.
    TimerController batched_div8{};
    TimerController split_div8{};
    if (batched_div8.write16(timer2 + 4U,
            static_cast<std::uint16_t>(3U << 8U)) != MemoryAccess::success ||
        split_div8.write16(timer2 + 4U,
            static_cast<std::uint16_t>(3U << 8U)) != MemoryAccess::success)
        return false;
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
        return false;

    // Timer 2 synchronization modes are independent of video blanking:
    // modes 0/3 stop the counter; modes 1/2 free-run when sync is enabled.
    for (std::uint32_t sync_mode = 0U; sync_mode < 4U; ++sync_mode) {
        TimerController sync_timer{};
        InterruptController sync_irq{};
        const auto mode = static_cast<std::uint16_t>(
            TimerController::mode_sync_enable | (sync_mode << 1U));
        if (sync_timer.write16(timer2 + 4U, mode) != MemoryAccess::success)
            return false;
        sync_timer.advance_cpu_cycles(16U, sync_irq);
        if (sync_timer.read16(timer2, value) != MemoryAccess::success)
            return false;
        const auto expected = (sync_mode == 1U || sync_mode == 2U) ? 16U : 0U;
        if (value != expected) return false;
    }

    timers.reset();
    return timers.read16(timer0, value) == MemoryAccess::success &&
        value == 0U;
}
