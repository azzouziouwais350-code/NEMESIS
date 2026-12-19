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

    timers.reset();
    return timers.read16(timer0, value) == MemoryAccess::success &&
        value == 0U;
}
