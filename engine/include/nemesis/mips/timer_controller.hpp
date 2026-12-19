#pragma once

#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interrupt_controller.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

enum class TimerClock : std::uint8_t {
    system,
    dot,
    hblank,
    system_div8,
};

// Register-level model of the three PS1 hardware timers.
// Clock pulses are supplied by the machine scheduler; this class does not
// pretend to derive dot-clock or blanking edges from a video signal.
class TimerController final {
public:
    static constexpr std::uint32_t base_address = 0x1F801100U;
    static constexpr std::uint32_t timer_stride = 0x10U;
    static constexpr std::uint32_t irq_line_base = 1U << 4U;

    static constexpr std::uint16_t mode_sync_enable = 1U << 0U;
    static constexpr std::uint16_t mode_reset_at_target = 1U << 3U;
    static constexpr std::uint16_t mode_irq_target = 1U << 4U;
    static constexpr std::uint16_t mode_irq_overflow = 1U << 5U;
    static constexpr std::uint16_t mode_irq_repeat = 1U << 6U;
    static constexpr std::uint16_t mode_irq_toggle = 1U << 7U;
    static constexpr std::uint16_t mode_reached_target = 1U << 11U;
    static constexpr std::uint16_t mode_reached_overflow = 1U << 12U;

    auto read16(std::uint32_t address, std::uint16_t& value) noexcept
        -> MemoryAccess {
        std::size_t timer = 0U;
        std::uint32_t reg = 0U;
        if (!decode_address(address, timer, reg)) return MemoryAccess::unmapped;

        auto& state = timers_[timer];
        if (reg == 0U) {
            value = state.counter;
            return MemoryAccess::success;
        }
        if (reg == 4U) {
            const bool irq_inactive =
                (state.mode & mode_irq_toggle) == 0U || state.irq_toggle_state;
            value = static_cast<std::uint16_t>(
                state.mode | (irq_inactive ? (1U << 10U) : 0U) |
                (state.reached_target ? mode_reached_target : 0U) |
                (state.reached_overflow ? mode_reached_overflow : 0U));
            state.reached_target = false;
            state.reached_overflow = false;
            return MemoryAccess::success;
        }
        if (reg == 8U) {
            value = state.target;
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    auto write16(std::uint32_t address, std::uint16_t value) noexcept
        -> MemoryAccess {
        std::size_t timer = 0U;
        std::uint32_t reg = 0U;
        if (!decode_address(address, timer, reg)) return MemoryAccess::unmapped;

        auto& state = timers_[timer];
        if (reg == 0U) {
            state.counter = value;
            state.irq_armed = true;
            return MemoryAccess::success;
        }
        if (reg == 4U) {
            state.mode = static_cast<std::uint16_t>(value & 0x03FFU);
            state.counter = 0U;
            state.reached_target = false;
            state.reached_overflow = false;
            state.irq_armed = true;
            state.irq_toggle_state = true;
            state.divider_phase = 0U;
            return MemoryAccess::success;
        }
        if (reg == 8U) {
            state.target = value;
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    auto advance(TimerClock clock, std::uint32_t pulses,
                 InterruptController& interrupts) noexcept -> void {
        for (std::size_t i = 0U; i < timers_.size(); ++i) {
            auto& state = timers_[i];
            if ((state.mode & mode_sync_enable) != 0U) {
                const auto sync_mode = static_cast<std::uint32_t>((state.mode >> 1U) & 3U);
                if (i < 2U || sync_mode == 0U || sync_mode == 3U) continue;
            }

            const auto source = static_cast<std::uint32_t>((state.mode >> 8U) & 3U);
            bool selected = false;
            if (i == 0U) {
                selected = ((source == 0U || source == 2U) &&
                            clock == TimerClock::system) ||
                    ((source == 1U || source == 3U) && clock == TimerClock::dot);
            } else if (i == 1U) {
                selected = ((source == 0U || source == 2U) &&
                            clock == TimerClock::system) ||
                    ((source == 1U || source == 3U) && clock == TimerClock::hblank);
            } else {
                selected = ((source == 0U || source == 1U) &&
                            clock == TimerClock::system) ||
                    ((source == 2U || source == 3U) &&
                     clock == TimerClock::system_div8);
            }
            if (!selected) continue;

            // The caller supplies pulses in the selected timer clock domain.
            tick(state, pulses, i, interrupts);
        }
    }

    auto advance_cpu_cycles(std::uint32_t cycles,
                            InterruptController& interrupts) noexcept -> void {
        advance(TimerClock::system, cycles, interrupts);
        const auto accumulated = static_cast<std::uint64_t>(
            timers_[2].divider_phase) + cycles;
        const auto divided = accumulated / 8U;
        timers_[2].divider_phase = static_cast<std::uint8_t>(accumulated & 7U);
        const auto timer2_source = static_cast<std::uint32_t>(
            (timers_[2].mode >> 8U) & 3U);
        if ((timer2_source == 2U || timer2_source == 3U) && divided != 0U)
            advance(TimerClock::system_div8, static_cast<std::uint32_t>(divided),
                    interrupts);
    }

    auto reset() noexcept -> void { timers_ = {}; }

private:
    struct TimerState {
        std::uint16_t counter{};
        std::uint16_t mode{};
        std::uint16_t target{};
        bool reached_target{};
        bool reached_overflow{};
        bool irq_armed{true};
        bool irq_toggle_state{};
        std::uint8_t divider_phase{};
    };

    [[nodiscard]] static auto decode_address(std::uint32_t address,
        std::size_t& timer, std::uint32_t& reg) noexcept -> bool {
        if (address < base_address || address >= base_address + 3U * timer_stride)
            return false;
        const auto offset = address - base_address;
        if ((offset & 1U) != 0U) return false;
        timer = static_cast<std::size_t>(offset / timer_stride);
        reg = offset & 0x0FU;
        return reg == 0U || reg == 4U || reg == 8U;
    }

    auto tick(TimerState& state, std::uint32_t pulses, std::size_t timer,
              InterruptController& interrupts) noexcept -> void {
        for (std::uint32_t n = 0U; n < pulses; ++n) {
            const auto next = static_cast<std::uint16_t>(state.counter + 1U);
            const bool overflow = next == 0xFFFFU;
            const bool target = next == state.target;
            state.counter = next;

            if (target) state.reached_target = true;
            if (overflow) state.reached_overflow = true;
            if (target && (state.mode & mode_reset_at_target) != 0U)
                state.counter = 0U;
            else if (overflow)
                state.counter = 0U;

            const bool irq_event =
                (target && (state.mode & mode_irq_target) != 0U) ||
                (overflow && (state.mode & mode_irq_overflow) != 0U);
            if (!irq_event || !state.irq_armed) continue;

            if ((state.mode & mode_irq_toggle) != 0U) {
                state.irq_toggle_state = !state.irq_toggle_state;
                if (!state.irq_toggle_state)
                    interrupts.request(static_cast<std::uint32_t>(irq_line_base << timer));
            } else {
                interrupts.request(irq_line_base << timer);
            }
            if ((state.mode & mode_irq_repeat) == 0U)
                state.irq_armed = false;
        }
    }

    std::array<TimerState, 3U> timers_{};
};

} // namespace nemesis::mips
