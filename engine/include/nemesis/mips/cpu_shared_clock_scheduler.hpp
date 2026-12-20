#pragma once

#include <cstdint>
#include <limits>

namespace nemesis::mips {

// Phase-A clock owner. It is intentionally not wired into the interpreter:
// callers must first classify which cycles have already been consumed and
// preserve HI/LO operation-start semantics before migrating live timing.
struct CpuSharedClockLedger final {
    std::uint64_t total_cycles{};
    std::uint64_t bus_cycles{};
    std::uint64_t hilo_cycles{};
    std::uint64_t irq_sync_points{};
};

class CpuSharedClockScheduler final {
public:
    [[nodiscard]] constexpr auto ledger() const noexcept
        -> const CpuSharedClockLedger& { return ledger_; }

    constexpr auto reset_ledger() noexcept -> void { ledger_ = {}; }

    template <typename Bus, typename Cpu, typename InterruptSync>
    [[nodiscard]] auto advance_cycles(
        Bus& bus, Cpu& cpu, std::uint32_t cycles,
        InterruptSync&& synchronize_interrupts) noexcept -> bool {
        // This operation is noexcept: endpoint and IRQ callbacks must be too.
        static_assert(noexcept(bus.advance_cpu_cycles(1U)),
            "bus clock advancement must be noexcept");
        static_assert(noexcept(cpu.advance_hilo_cycles(1U)),
            "HI/LO clock advancement must be noexcept");
        static_assert(noexcept(synchronize_interrupts()),
            "interrupt synchronization must be noexcept");
        if (cycles == 0U) return true;
        constexpr auto max = std::numeric_limits<std::uint64_t>::max();
        const auto count = static_cast<std::uint64_t>(cycles);
        if (ledger_.total_cycles > max - count ||
            ledger_.bus_cycles > max - count ||
            ledger_.hilo_cycles > max - count ||
            ledger_.irq_sync_points > max - count)
            return false;

        for (std::uint32_t index = 0U; index < cycles; ++index) {
            // Preserve a single observable ordering point per cycle:
            // peripherals/DMA first, CPU HI/LO second, IRQ line last.
            bus.advance_cpu_cycles(1U);
            cpu.advance_hilo_cycles(1U);
            synchronize_interrupts();
        }
        ledger_.total_cycles += count;
        ledger_.bus_cycles += count;
        ledger_.hilo_cycles += count;
        ledger_.irq_sync_points += count;
        return true;
    }

    // Advance a CPU cycle without aging a newly-started HI/LO operation.
    // MULT/DIV consume bus/peripheral time while their result latency begins
    // after the instruction's start boundary.
    template <typename Bus, typename InterruptSync>
    [[nodiscard]] auto advance_bus_cycles(
        Bus& bus, std::uint32_t cycles,
        InterruptSync&& synchronize_interrupts) noexcept -> bool {
        static_assert(noexcept(bus.advance_cpu_cycles(1U)),
            "bus clock advancement must be noexcept");
        static_assert(noexcept(synchronize_interrupts()),
            "interrupt synchronization must be noexcept");
        if (cycles == 0U) return true;
        constexpr auto max = std::numeric_limits<std::uint64_t>::max();
        const auto count = static_cast<std::uint64_t>(cycles);
        if (ledger_.total_cycles > max - count ||
            ledger_.bus_cycles > max - count ||
            ledger_.irq_sync_points > max - count)
            return false;

        for (std::uint32_t index = 0U; index < cycles; ++index) {
            bus.advance_cpu_cycles(1U);
            synchronize_interrupts();
        }
        ledger_.total_cycles += count;
        ledger_.bus_cycles += count;
        ledger_.irq_sync_points += count;
        return true;
    }

private:
    CpuSharedClockLedger ledger_{};
};

} // namespace nemesis::mips
